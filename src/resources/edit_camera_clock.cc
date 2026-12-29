#include "resources/edit_camera_clock.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

#include "resources/dsc.h"

namespace anydiva {
namespace {
constexpr float kFullStep = .005f;
constexpr float kFineStep = .0005f;

/// 2567A0 对转折点两侧使用不同相位。末端转折有一次整数截断。
float Speed(const EditCamera& cue, float u) {
  constexpr float kPi = std::numbers::pi_v<float>;
  const float a = cue.pivot;
  const float b = cue.speed;
  if (b == 1.f)
    return 1.f;
  if (a == 0.f)
    return 1.f + (b - 1.f) * std::cos(u * kPi);
  if (a == 1.f)
    return 1.f + std::abs(std::trunc(1.f - b)) * std::cos((u + 1.f) * kPi);
  if (u < a)
    return 1.f - (b - 1.f) * std::cos((u / a) * kPi);
  return 1.f + (1.f - b) * std::cos(((u - a) / (1.f - a) + 1.f) * kPi);
}
}  // namespace

// 255F97、256242 每拍先累加脚本间隔。2566FC 只在距目标严格大于
// 5 ms 时走大步，其余用 0.5 ms 小步积分到不早于当前时刻。多走的
// 余量留在积分游标中，不能向下截断，下一拍也不能重复消费。
void EditCameraClock::Integrate(const EditCamera& cue, float delta) {
  elapsed_ += delta;
  const float duration = static_cast<float>(cue.duration);
  if (elapsed_ >= duration) {
    progress_ = 1.f;
    return;
  }
  const float inverse = 1.f / duration;
  while (integrated_ < elapsed_) {
    const float step =
        integrated_ + kFullStep < elapsed_ ? kFullStep : kFineStep;
    const float next = integrated_ + step;
    // 超长异常镜头可能已经无法用单精度表示下一格，避免循环停在同一时刻。
    if (next == integrated_) {
      progress_ = cue.Weight(cue.time + elapsed_);
      integrated_ = elapsed_;
      return;
    }
    progress_ += Speed(cue, integrated_ * inverse) * (step * inverse);
    integrated_ = next;
  }
}

std::optional<float> EditCameraClock::MoveAge(int slot, double cue,
                                              double seconds) const {
  if (static_cast<unsigned>(slot) >= moves_.size() || previous_ != seconds ||
      moves_[slot].start != cue)
    return std::nullopt;
  return moves_[slot].age;
}

void EditCameraClock::Position(const ChartTimeline& timeline, double seconds) {
  Reset();
  Advance(timeline, seconds);
  if (dispatch_time_)
    return;
  const auto& track = timeline.edit_cameras;
  const auto next = std::upper_bound(
      track.begin(), track.end(), seconds,
      [](double t, const EditCamera& c) { return t < c.time; });
  if (next == track.begin())
    return;
  // 24F3CC 初始化轨道时仍以零步长提交。没有历史拍长时以完整的
  // 定位间隔推进一次，不虚构历史呈现频率，也不覆盖真实的逐拍派发。
  const auto& cue = *std::prev(next);
  dispatch_time_ = cue.time;
  Integrate(cue, static_cast<float>(seconds) - static_cast<float>(cue.time));
}

void EditCameraClock::Advance(const ChartTimeline& timeline, double seconds,
                              float step_seconds) {
  if (previous_ && seconds < *previous_)
    Reset();
  // 256B80 只推进上一拍已有的移动控制器。新指令随后以零时长入场；
  // 曲中定位没有上拍可用，按脚本的时间差恢复已累计的部分。
  if (previous_ && seconds > *previous_) {
    const float delta =
        std::isfinite(step_seconds) && step_seconds > 0.f
            ? step_seconds
            : static_cast<float>(seconds) - static_cast<float>(*previous_);
    for (auto& move : moves_)
      if (move.start)
        move.age += delta;
  }
  while (next_move_ < timeline.moves_.size() &&
         timeline.moves_[next_move_].time <= seconds) {
    const auto& key = timeline.moves_[next_move_++];
    if (static_cast<unsigned>(key.slot) < moves_.size())
      moves_[key.slot] = {
          key.time, previous_ ? 0.f : static_cast<float>(seconds - key.time)};
  }
  const auto& track = timeline.edit_cameras;
  auto it = std::upper_bound(
      track.begin(), track.end(), seconds,
      [](double t, const EditCamera& c) { return t < c.time; });
  if (it != track.begin()) {
    const auto& cue = *std::prev(it);
    const bool first =
        !previous_ || offset_ != cue.offset || *previous_ < cue.time;
    if (first) {
      // 只有跨过派发边界时才能确定首帧。直接跳入镜头中间时没有足够的历史。
      dispatch_time_.reset();
      if ((previous_ && *previous_ < cue.time) || seconds == cue.time)
        dispatch_time_ = seconds;
      offset_ = cue.offset;
      elapsed_ = integrated_ = 0.f;
      progress_ = 0.f;
    }
    if (dispatch_time_) {
      // 266516 和 61F78D 分别读取累计钟与步长钟。指令由累计秒数派发，
      // 256660 的积分则只用本轮步长，不能用演员的帧倍率替代。
      if (cue.duration <= 0.) {
        progress_ = 1.f;
      } else if (!first && seconds > *previous_) {
        if (std::isfinite(step_seconds) && step_seconds > 0.f) {
          Integrate(cue, step_seconds);
        } else if (seconds >= *dispatch_time_ + cue.duration) {
          progress_ = 1.f;
        } else {
          // 无独立记录时按 24272B 的修正路径分别取单精度再相减。
          // 半毫秒边界处，先减再转换可能多走一格。
          Integrate(cue, static_cast<float>(seconds) -
                             static_cast<float>(*previous_));
        }
      }
    }
  }
  previous_ = seconds;
}

std::optional<float> EditCameraClock::Weight(const EditCamera& cue,
                                             double seconds) const {
  if (!dispatch_time_ || previous_ != seconds || cue.offset != offset_)
    return std::nullopt;
  return std::min(1.f, progress_);
}
}  // namespace anydiva
