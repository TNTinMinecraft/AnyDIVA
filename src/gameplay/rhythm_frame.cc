#include <algorithm>
#include <cmath>

#include "gameplay/rhythm.h"

namespace anydiva {

// 每组所有成员共享 T+18 和 T+20。派发时按活动列表的最大剩余时间限幅，
// 此后所有组同步减去同一非负步长，因此只查队尾即可得到最大值。
void RhythmGame::DispatchTargets(double time, int offset_ms) {
  const float correction = (std::clamp(offset_ms, -300, 300) - 16) * .001f;
  dispatched_ = std::max(dispatched_, next);
  while (dispatched_ < chart.groups.size()) {
    const auto& group = chart.groups[dispatched_];
    if (group.spawn > time)
      break;
    // 26E913–26E92A 满槽直接返回，10C7CD72 仍推进到下一成员。
    // 105216DE 返回原组人数。脚本不重试，未入队的目标没有判定或超时。
    const auto i = dispatched_++;
    const auto count =
        std::min(kTargetSlots - active_slots_, group.notes.size());
    dropped_targets_ += group.notes.size() - count;
    if (!count)
      continue;
    if (count < group.notes.size()) {
      auto& accepted = partial_groups_.emplace(i, group).first->second;
      accepted.notes.resize(count);
    }
    active_slots_ += count;
    const float late = static_cast<float>(time - group.spawn);
    const float flight = group.flight_seconds >= 0.f
                             ? group.flight_seconds
                             : static_cast<float>(group.hit - group.spawn);
    const float floor =
        targets_.empty() ? 0.f : std::max(0.f, targets_.back().remaining);
    const float initial = std::max(floor, flight - (late + correction));
    targets_.push_back({initial, initial, i});
  }
}

std::size_t RhythmGame::ActiveEnd() const {
  if (!hold_.live)
    return chart.groups.size();
  return targets_.empty() ? next : targets_.back().index + 1;
}

// 常规队列连续，直接定位。仅在一次卡顿造成索引空洞后才按脚本序号查找。
const RhythmGame::TargetTime* RhythmGame::FindTarget(std::size_t index) const {
  if (index < next || targets_.empty() || index > targets_.back().index)
    return nullptr;
  if (index - next < targets_.size() && targets_[index - next].index == index)
    return &targets_[index - next];
  const auto it =
      std::lower_bound(targets_.begin(), targets_.end(), index,
                       [](const TargetTime& target, std::size_t key) {
                         return target.index < key;
                       });
  return it != targets_.end() && it->index == index ? &*it : nullptr;
}

bool RhythmGame::Active(std::size_t group) const {
  return hold_.live ? FindTarget(group) != nullptr
                    : group < chart.groups.size();
}

const RhythmGroup& RhythmGame::Group(std::size_t index) const {
  const auto partial = partial_groups_.find(index);
  return partial == partial_groups_.end() ? chart.groups.at(index)
                                          : partial->second;
}

// 26D219 按实际成员数归还槽。离线回放和曲终尚未派发的组不消耗活动槽。
void RhythmGame::ReleaseHead(const RhythmGroup& group) {
  if (!hold_.live || targets_.empty()) {
    ++next;
    return;
  }
  active_slots_ -= group.notes.size();
  targets_.pop_front();
  next = targets_.empty() ? dispatched_ : targets_.front().index;
}

float RhythmGame::Remaining(std::size_t group, double time) const {
  if (const auto* target = FindTarget(group))
    return target->remaining;
  return static_cast<float>(chart.groups.at(group).hit - time);
}

float RhythmGame::FlightSeconds(std::size_t group) const {
  if (const auto* target = FindTarget(group))
    return target->initial;
  const auto& g = chart.groups.at(group);
  return static_cast<float>(g.hit - g.spawn);
}

// 26BAB0 至 26BF00。先读取未扣本轮步长的倒计时，再推进所有在途目标。
// 即使长帧使多组同时过期，本次输入也不能越过队首交给下一组。
void RhythmGame::AdvanceFrame(double time, float dt,
                              const RhythmInputFrame& input, int offset_ms) {
  cues_.clear();
  vocal_command_.reset();
  chain_input_ = false;
  floor_hit = false;
  if (finished || !std::isfinite(time) || !std::isfinite(dt) || dt < 0.f)
    return;
  last_time_ = time = std::max(last_time_, time);
  const std::size_t first = next;
  const int judged = border_combo_;
  const int pressed = input.pressed & 63;
  const int held = input.held & 63;
  hold_.live = true;
  step_ = dt;
  // 首段总是连接本轮推进前的位置。较旧的轨迹约每 1/30 秒保留一次，
  // 长帧只存真实样本，不生成中间姿态。此处近似原版不等间隔的抽样。
  if (dt > 0.f) {
    if (history_seconds_ >= 1.f / 30.f) {
      std::move_backward(frame_ages_.begin() + 1, frame_ages_.end() - 1,
                         frame_ages_.end());
      history_seconds_ = 0.f;
    }
    for (std::size_t i = 2; i < frame_ages_.size(); ++i)
      frame_ages_[i] += dt;
    frame_ages_[1] = dt;
    history_seconds_ += dt;
  }
  DispatchTargets(time, offset_ms);
  if (input.pv_end && !frozen_score_)
    hold_.QueueFinalStep(offset_ms);
  BeginHoldFrame(time, dt, pressed, held, input.fresh, input.down);
  JudgeGroups(time, pressed, held, &input);
  AdvanceTargets(held);
  RecordInput(time, pressed, held, input.pressed_keys, input.source_keys, first,
              judged);
}

}  // namespace anydiva
