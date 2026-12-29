#include "scene/stage_clock.h"

#include <algorithm>
#include <cmath>

#include "resources/dsc.h"

namespace anydiva {
namespace {
/// DSC 时间以 10 微秒为单位。先恢复整数时间，避免半帧在浮点减法后向下舍入。
float LastFrame(double absolute_seconds) {
  const auto ticks = std::llround(absolute_seconds * 100000.);
  return static_cast<float>((ticks * 3 + 2500) / 5000 - 1);
}
}  // namespace

// 场次时间以十万分之一秒保存。调度和采样都要把量化误差内的请求对齐到同一帧。
double StageFrameAt(double seconds, double origin) {
  const double frame = (seconds - origin) * 60;
  const double nearest = std::round(frame);
  return std::abs(frame - nearest) < .001 ? nearest : frame;
}

void StageClock::Seek() noexcept {
  previous_.reset();
  error_ = 0.;
  starts_.clear();
  ++revision_;
}

void StageClock::Remember() {
  // 同一区间只保留最近一次连续播放。只有首拍时还没有实际推进，不污染历史。
  constexpr std::size_t kMaxHistory = 256 * 1024;
  if (ticks_.size() > 1 && ticks_.size() <= kMaxHistory) {
    auto after = [&](double time) {
      return std::upper_bound(
          history_.begin(), history_.end(), time,
          [](double t, const Tick& tick) { return t < tick.time; });
    };
    auto begin = after(ticks_.front().time);
    auto end = after(ticks_.back().time);
    if (history_.empty() ||
        history_.size() - (end - begin) + ticks_.size() > kMaxHistory) {
      history_.swap(ticks_);
    } else {
      // 新区间的首拍与原记录重合时保留原增量。末拍落在旧记录之间时，
      // 其后一拍的增量已失去原来的起点，只能按未观测区间补演。
      const bool joined =
          begin != history_.begin() && (begin - 1)->time == ticks_.front().time;
      if (end != history_.begin() && end != history_.end() &&
          (end - 1)->time != ticks_.back().time)
        end->step = 0;
      auto pos = history_.erase(begin, end);
      history_.insert(pos, ticks_.begin() + joined, ticks_.end());
    }
  }
  ticks_.clear();
}

void StageClock::Advance(const ChartTimeline& timeline, double seconds,
                         float measured_step) {
  if (!std::isfinite(seconds))
    return;
  if (previous_ && seconds < *previous_)
    Reset();
  if (!previous_ && !ticks_.empty())
    Remember();
  if (previous_ && seconds > *previous_) {
    if (measured_step > 0 && std::isfinite(measured_step))
      error_ += measured_step / 60. - (seconds - *previous_);
    const auto& fields = timeline.fields;
    auto first = std::upper_bound(
        fields.begin(), fields.end(), *previous_,
        [](double t, const FieldCue& cue) { return t < cue.time; });
    for (; first != fields.end() && first->time <= seconds; ++first)
      starts_.try_emplace(first->time, Origin{seconds, error_});
  }
  // 舞台可能从缓存淘汰后才重新取样。用主视口的派发历史补算，不以绘制次数计时。
  if (!previous_ || seconds > *previous_) {
    const float step =
        measured_step > 0 && std::isfinite(measured_step)
            ? measured_step
            : static_cast<float>((seconds - previous_.value_or(seconds)) * 60.);
    ticks_.push_back({seconds, previous_ ? step : 0.f});
  }
  previous_ = seconds;
}

void StageLoop::Bind(const ChartTimeline& timeline,
                     const std::map<int, int>& modes,
                     std::string_view upper_uid, double frames) {
  cursor_.reset();
  cues_.clear();
  length_ = static_cast<float>(frames);
  music_start_ = timeline.music_start;
  if (StagePlaybackMode(-1, upper_uid, frames) != -2)
    return;

  // 追到下一次引用同一 UID 的场次。只有最后一场能以 PV_END 作为末端。
  // 中途永久离场时原句柄上限为 -1。这里保留所有模式供前一场查找。
  float limit = -1;
  for (auto it = timeline.fields.rbegin(); it != timeline.fields.rend(); ++it) {
    const auto slot = modes.find(it->index);
    if (slot == modes.end())
      continue;
    if (it == timeline.fields.rbegin() && timeline.end_time > it->time)
      limit = LastFrame(timeline.end_time + timeline.music_start);
    cues_.push_back({it->time, limit, slot->second == -1});
    limit = LastFrame(it->time + timeline.music_start);
  }
  std::reverse(cues_.begin(), cues_.end());
}

bool StageLoop::Step(Cursor& c, double time, float step) const {
  while (c.cue + 1 < cues_.size() && cues_[c.cue + 1].time <= time)
    ++c.cue;
  const auto& cue = cues_[c.cue];
  if (!cue.inherited_loop)
    return false;
  c.frame += step;
  if (cue.limit >= 0)
    c.frame = std::min(c.frame, cue.limit);
  if (c.frame >= length_)
    c.frame = std::fmod(c.frame, length_);
  return true;
}

bool StageLoop::Fill(Cursor& c, std::optional<double> from, double to) const {
  // 鉴赏模式从 MUSIC_PLAY 的零秒开始，演奏前导则从脚本首帧起算。
  // 无预热记录时保留曲首已有的解析相位，避免凭空移动音乐前的场次。
  const double zero = to < 0 ? -music_start_ : 0.;
  double t;
  if (from) {
    t = *from;
  } else if (c.origin < zero) {
    t = zero;
    c.frame =
        static_cast<float>(std::fmod(StageFrameAt(zero, c.origin), length_));
  } else {
    const auto ticks = std::llround((c.origin - zero) * 100000.);
    const auto first = (ticks * 3 + 4999) / 5000;
    t = zero + first / 60.;
    // 本拍首次跨过指令，刚建立的实例尚未消耗时间。
    if (t >= to)
      return Step(c, to, 0.f);
  }
  // 固定格点只补齐缺口。末段用真实小数帧，避免定位时整帧量化。
  auto n = std::floor((t - zero) * 60.) + 1;
  for (; zero + n / 60. < to; ++n) {
    const double at = zero + n / 60.;
    if (at > t && !Step(c, at, static_cast<float>((at - t) * 60.)))
      return false;
    t = at;
  }
  return Step(c, to, static_cast<float>((to - t) * 60.));
}

bool StageLoop::Restore(Cursor& c, double to) const {
  const auto& history = c.clock->history_;
  auto it = std::lower_bound(
      history.begin(), history.end(), c.origin,
      [](const auto& tick, double t) { return tick.time < t; });
  std::optional<double> previous;
  for (; it != history.end() && it->time <= to; ++it) {
    if (it->step == 0.f) {
      if (!Fill(c, previous, it->time))
        return false;
    } else if (!Step(c, it->time, previous ? it->step : 0.f)) {
      return false;
    }
    previous = it->time;
  }
  return previous == to || Fill(c, previous, to);
}

std::optional<double> StageLoop::Frame(const StageClock& clock, double origin,
                                       double seconds) const {
  if (cues_.empty() || seconds != clock.previous_ || clock.ticks_.empty() ||
      origin > seconds)
    return {};
  const auto& ticks = clock.ticks_;
  if (!cursor_ || cursor_->clock != &clock ||
      cursor_->revision != clock.revision_ || cursor_->origin != origin) {
    const auto first = std::lower_bound(
        ticks.begin(), ticks.end(), origin,
        [](const auto& tick, double time) { return tick.time < time; });
    auto cue = std::lower_bound(
        cues_.begin(), cues_.end(), origin,
        [](const Cue& c, double time) { return c.time < time; });
    if (cue == cues_.end() || cue->time != origin || !cue->inherited_loop)
      return {};
    Cursor start{&clock,
                 clock.revision_,
                 origin,
                 static_cast<std::size_t>(first - ticks.begin()),
                 static_cast<std::size_t>(cue - cues_.begin()),
                 0.f};
    if (origin < ticks.front().time && !Restore(start, ticks.front().time))
      return {};
    cursor_ = start;
  }
  auto& c = *cursor_;
  for (; c.next < ticks.size(); ++c.next) {
    const auto& tick = ticks[c.next];
    const bool first = !c.next || ticks[c.next - 1].time < origin;
    if (!Step(c, tick.time, first ? 0.f : tick.step))
      return {};
  }
  return c.frame;
}
}  // namespace anydiva
