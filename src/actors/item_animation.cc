#include "actors/item_animation.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace anydiva {
namespace {
// 24DD00 先把两个纳秒时间戳的差转为单精度，再换算为 60 Hz 帧。
// 先作差后转换能避免长曲后半段丢失低位。音轨前的负秒数也是合法的起点。
float LocalFrames(double seconds, double origin) {
  return static_cast<float>(std::round((seconds - origin) * 1e9)) * 6e-8f;
}

// 2E0214 请求帧当拍不再累计。若派发已越过上限，取消上限而非把动画往回拉。
void RequestFrame(ItemAnimationState& state, float frame) {
  state.frame = frame;
  if (frame >= state.limit)
    state.limit = -1.f;
}

// 2E0295 普通播放时，下一次追帧之前最多只能播放到它的前一帧。
void Play(ItemAnimationState& state, float ratio) {
  state.frame += ratio;
  if (state.limit >= 0)
    state.frame = std::min(state.frame, state.limit);
}

// 76 读取指令派发时的当前动作帧，不能借用该时刻结束后的最终动作。
double CurrentFrame(const ChartTimeline& timeline, const InstrumentCue& cue,
                    const std::function<int(int)>& frames) {
  for (auto i = std::min(cue.motion_count, timeline.motions.size()); i > 0;
       --i) {
    const MotionCue& motion = timeline.motions[i - 1];
    if (motion.performer != cue.performer || motion.time > cue.time)
      continue;
    const int count = frames(motion.index);
    if (count < 1)
      return 0;
    return std::clamp(motion.FrameAt(cue.time, count), 0., double(count - 1));
  }
  return 0;
}
}  // namespace

ItemAnimationClock::ItemAnimationClock(std::span<const ItemAnimation> cues,
                                       int slot, int key, int uid)
    : slot_(slot), key_(key), uid_(uid) {
  if (slot < 0 || slot >= 6 || key < 0 ||
      std::none_of(
          cues.begin(), cues.end(),
          [&](const ItemAnimation& cue) {
            return cue.performer == slot && cue.animation == key;
          }))
    return;
  Event event{};
  for (const auto& cue : cues) {
    // 仅接收已经绑定过的键。4 的全槽广播不创建不存在的句柄。
    if (cue.performer != slot || (cue.animation != key && cue.animation != -1))
      continue;
    auto& state = event.state;
    event.time = cue.time;
    if (cue.state >= 0)
      state.visible = cue.state != 0;
    if (cue.mode == 0) {
      if (state.enabled)
        Play(state, LocalFrames(cue.time, event.requested_at));
      state.enabled = false;
      state.limit = -1.f;
    } else if (cue.mode > 0 && (cue.mode != 2 || state.enabled)) {
      // 252927 非零非 2 每次重启，单独的显示开关不受影响。
      event.sync = cue.mode == 2;
      event.requested_at = cue.time;
      if (!event.sync) {
        state.enabled = true;
        state.origin = cue.time;
      }
      // 256E70 找严格晚于本条 TIME 的同键命令。跳转时使用零延迟基准。
      state.limit =
          !cue.next_sync
              ? -1.f
              : std::round(LocalFrames(*cue.next_sync, state.origin)) - 1.f;
      const float frame = LocalFrames(cue.time, state.origin);
      RequestFrame(state, std::max(frame, std::round(frame)));
    }
    events_.push_back(event);
  }
}

// 道具时钟不能提前消费下一拍的请求，尤其不能把同刻最后一条纯显隐当成重启。
const ItemAnimationClock::Event* ItemAnimationClock::Last(
    double seconds) const {
  const auto it = std::upper_bound(
      events_.begin(), events_.end(), seconds,
      [](double time, const Event& event) { return time < event.time; });
  return it == events_.begin() ? nullptr : &*std::prev(it);
}

ItemAnimationState ItemAnimationClock::At(double seconds) const {
  if (!std::isfinite(seconds))
    return {};
  if (previous_ == seconds)
    return current_;
  const auto* event = Last(seconds);
  if (!event || !event->state.enabled)
    return event ? event->state : ItemAnimationState{};
  auto state = event->state;
  Play(state, LocalFrames(seconds, event->requested_at));
  return state;
}

void ItemAnimationClock::Advance(double seconds, float ratio) {
  if (!std::isfinite(seconds) || previous_ == seconds)
    return;
  const auto* event = Last(seconds);
  if (!previous_ || seconds < *previous_ || ratio <= 0 ||
      !std::isfinite(ratio) || !event) {
    current_ = At(seconds);
  } else if (!event->state.enabled) {
    // 249470 停用后不再进入 2E0214，句柄仍保留最后完成的局部帧。
    current_.enabled = false;
    current_.visible = event->state.visible;
    current_.limit = -1.f;
  } else if (event->requested_at > *previous_) {
    current_ = event->state;
    // 252843 以本次实际派发时刻追帧，脚本 TIME 四舍五入后的帧是下限。
    if (event->sync)
      RequestFrame(current_, std::max(current_.frame,
                                      LocalFrames(seconds, current_.origin)));
  } else {
    current_.visible = event->state.visible;
    Play(current_, ratio);
  }
  previous_ = seconds;
}

ItemBinding::ItemBinding(std::span<const ItemAttachment> cues, int slot,
                         int key) {
  if (slot < 0 || slot >= 6 || key < 0)
    return;
  for (const auto& cue : cues)
    if (cue.performer == slot && cue.animation == key)
      changes_.push_back(cue);
}

bool ItemBinding::FollowsActor(double time) const {
  const auto it = std::upper_bound(
      changes_.begin(), changes_.end(), time + 1e-7,
      [](double t, const ItemAttachment& cue) { return t < cue.time; });
  return it == changes_.begin() || (it - 1)->state == 1;
}

double InstrumentState::FrameAt(double time, const InstrumentClip& clip) const {
  double current = frame + std::max(0., time - start) * 60. * rate;
  const double end = clip.size - 1;
  if (end > clip.begin && current >= end)
    current = clip.begin + std::fmod(current - end, end - clip.begin);
  return current;
}

InstrumentTrack::InstrumentTrack(const ChartTimeline& timeline, int slot,
                                 bool actor_ready,
                                 std::span<const InstrumentClip> clips,
                                 const std::function<int(int)>& motion_frames) {
  if (!actor_ready || slot < 0 || slot >= 6)
    return;
  InstrumentState state;
  for (const auto& cue : timeline.instruments) {
    if (cue.performer != slot)
      continue;
    if (cue.display_only) {
      if (!state.enabled)
        continue;
      state.visible = cue.visible;
    } else {
      state.requested = cue.index;
      state.rate = cue.rate;
      // 248FE0 先停旧句柄，再检查新下标。越界不改 selected，失效则存下标。
      if (slot < 3) {
        state.enabled = state.visible = false;
        if (cue.index < 0) {
          state.selected = cue.index;
        } else if (static_cast<std::size_t>(cue.index) < clips.size()) {
          state.selected = cue.index;
          if (clips[cue.index].valid) {
            state.enabled = true;
            state.visible = cue.visible;
            state.start = cue.time;
            state.frame = CurrentFrame(timeline, cue, motion_frames);
          }
        }
      }
    }
    events_.push_back({cue.time, state});
  }
}

InstrumentState InstrumentTrack::At(double time) const {
  auto it = std::upper_bound(
      events_.begin(), events_.end(), time + 1e-7,
      [](double t, const Event& event) { return t < event.time; });
  return it == events_.begin() ? InstrumentState{} : (it - 1)->state;
}
}  // namespace anydiva
