#include <algorithm>
#include <cmath>

#include "physics/solver_internal.h"

namespace anydiva::rig {
using namespace solver;

namespace {

// 录制时刻通常只保留 6 位小数。把本应落在整数固定步上的值
//（例如 51.833333 秒对应的 3110 步）向上舍入，避免浮点尾差把
// 它误判成 3109，进而将正常相邻帧当成一次恢复。真正的子帧仍按
// floor 处理，容差仅覆盖录制小数的乘法误差。
int RuntimeTick(double frame) {
  constexpr double kRecordedTickEpsilon = 1.e-4;
  return static_cast<int>(std::floor(frame + kRecordedTickEpsilon));
}

}  // namespace

// 仅当本次没有可用的动作姿态时标记。透明度和场景显隐不阻止已有动作积分。
void Physics::HideRuntime() {
  if (impl_)
    impl_->runtime_hidden = true;
}

bool Physics::CanAdvanceRuntime(double seconds) const {
  return !impl_ || impl_->current.tick < 0 || seconds >= impl_->sample_seconds;
}

// 脚本和场次使用歌曲时钟。合并槽的计时倍率不能用于推进脚本游标。
double Physics::Impl::ClockSeconds() const {
  return runtime_step ? runtime_seconds
                      : current.tick / double(kStepsPerSecond);
}

// 两次呈现之间可以跨过多个脚本整帧，也可以落在同一整帧内。
bool Physics::Impl::Resumed() const {
  return runtime_step ? runtime_hidden
                      : current.last_visible + 1 != current.tick;
}

// 离散姿态变化只在首次跨过边界时生效，和纯镜头切换无关。
bool Physics::Impl::AtBoundary() const {
  const auto it = std::upper_bound(motion_boundaries.begin(),
                                   motion_boundaries.end(), current.tick);
  if (it == motion_boundaries.begin())
    return false;
  const int tick = *std::prev(it);
  return runtime_step ? tick > previous_runtime_seconds * kStepsPerSecond
                      : tick == current.tick;
}

// 590560 每次实际更新只派发一轮。合并与分阶段的 h 由 Frame::HairStep 分开求，
// 不按跳过的 60 Hz 整步数补算。没有跨过入口时不得重复消费上一份局部快照。
void Physics::Impl::AdvanceRuntime(double seconds, const Frame& input) {
  previous_runtime_seconds = sample_seconds;
  runtime_seconds = seconds;
  runtime_step = true;
  const double frame = std::max(0., seconds * kStepsPerSecond);
  current.tick = RuntimeTick(frame);
  entry_tick = -1;
  // 资源索引向上取整，仍须用指令原始时间排除右边界尚未生效的键。
  auto it = hair_entries.upper_bound(static_cast<int>(std::ceil(frame)));
  while (it != hair_entries.begin()) {
    --it;
    if (it->second.time <= seconds) {
      if (it->second.time > previous_runtime_seconds)
        entry_tick = it->first;
      break;
    }
  }
  carrier_change = {};
  RememberSpanStart();
  Tick(input);
  runtime_hidden = false;
}
}  // namespace anydiva::rig
