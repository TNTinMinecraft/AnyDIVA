#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <utility>

#include "gameplay/hold_state.h"
#include "gameplay/rhythm.h"

namespace anydiva {

// 272EE0 → 272F30。新来源在求交前加入，允许同方向无空隙换手。
// 所有轨道都要更新，不能因为第一路断开就跳过其他路的边沿。
bool HoldState::BeginFrame(int active, int held, const Sources& fresh,
                           const Sources& down) {
  live = true;
  fresh_ = fresh;
  bool valid = (active & held) == active;
  for (std::size_t i = 0; i < saved_.size(); ++i) {
    if (!(active & (1 << i)))
      continue;
    saved_[i] |= fresh_[i];
    if (!(saved_[i] & down[i]))
      valid = false;
  }
  // 27324D 在计时前收尾。曲终这一轮松手时不能把补偿转交给后续新开的 HOLD。
  if (!valid || !active)
    final_extra_ = 0.f;
  return valid;
}

// 26C602–26C6EB 检查整轮新增来源，错键也算已决。滑动和未判成员不触发重按收尾。
bool HoldState::RecordMember(int active, bool slide) {
  int fresh_mask = 0;
  for (std::size_t i = 0; i < fresh_.size(); ++i) {
    group_[i] |= fresh_[i];
    if (fresh_[i])
      fresh_mask |= 1 << i;
  }
  return !slide && (fresh_mask & active);
}

// 10E380A0 / 272FC0 分别开始与追加，10E985A0 在两条路径之后只填空槽。
void HoldState::Register(int active, int add) {
  if (!active) {
    saved_ = {};
    elapsed_ = segment_start_ = 0.f;
    crossed_threshold_ = false;
    pending_max_ = 0;
  } else if (!(active & add)) {
    segment_start_ = elapsed_;
  }
  const int accepted = (active & add) ? (active & add) : add;
  for (std::size_t i = 0; i < saved_.size(); ++i)
    if ((accepted & (1 << i)) && !saved_[i])
      saved_[i] = group_[i];
}

// 242ADF 通过 272FB0 检查 H+3D。普通分支 242C1D–242C33 直接相加两项毫秒数，
// 242C3C–242C62 换算至 0..0.6 秒。引擎的备用全局设置分支不在普通配置内。
void HoldState::QueueFinalStep(int offset_ms) {
  if (final_requested_)
    return;
  final_requested_ = true;
  if (crossed_threshold_)
    final_extra_ = std::clamp(.3f - offset_ms * .001f, 0.f, .6f);
}

// 273268 先将补偿合入本步，再以单精度累加。2732E4 仅在严格越过本段门槛时
// 写 H+3D。追加保留该位，新开通过 10F1FAA5 清空，不能以 HUD 是否已经出现判断。
bool HoldState::Advance(float dt, bool added) {
  const float extra = std::exchange(final_extra_, 0.f);
  if (!(dt >= 0.f) || !std::isfinite(dt))
    return false;
  elapsed_ += dt + extra;
  if (SegmentSeconds() > (added ? 0.f : kInitialDelay))
    crossed_threshold_ = true;
  return extra > 0.f;
}

float HoldState::SegmentSeconds() const {
  return std::clamp(elapsed_ - segment_start_, 0.f, kDuration);
}

// 27329D–273320 只在严格越过门槛后按整段时间补算。先截断，再加半档及量化。
int HoldState::Points(int keys, float seconds, bool added) {
  if (keys <= 0 || !(seconds > (added ? 0.f : kInitialDelay)))
    return 0;
  const int quantum = std::clamp(keys * 10, 10, 40);
  const int raw =
      static_cast<int>(quantum * std::min(seconds, kDuration) / (1.f / 60.f)) +
      quantum / 2;
  return raw - raw % quantum;
}

int HoldState::TakeMax() {
  return std::exchange(pending_max_, 0);
}

// 273020 即使尚未显示也要收尾。最后的组合保留给 HUD 退场动画。
void RhythmGame::EndHold(double now, bool full) {
  hold_display_.end = now;
  hold_display_.full = full;
  hold_mask = 0;
}

// 实时更新在本次目标判定之前续计旧段。逻辑按下边沿用于判定，HOLD 单独读取来源。
void RhythmGame::BeginHoldFrame(double time, float dt, int /*pressed*/,
                                int held, const HoldState::Sources& fresh,
                                const HoldState::Sources& down) {
  const bool valid = hold_.BeginFrame(hold_mask, held, fresh, down);
  if (const int award = hold_.TakeMax()) {
    max_award = award;
    max_award_time = time;
    hold_score += award;
    score += award;
  }
  if (!hold_mask)
    return;
  if (!valid) {
    EndHold(time, false);
    return;
  }
  const bool compensated = hold_.Advance(dt, hold_display_.added);
  UpdateHold(time, held);
  if (compensated) {
    // 27333A–273352 正补偿使满奖并入本轮持续分，清空 H+40，不另发下一轮奖。
    const int award = hold_.TakeMax();
    hold_score += award;
    score += award;
  }
}

// 仅在单个成员刚得到结果时调用。整组有可能尚未完成，也可能在同帧重开 HOLD。
void RhythmGame::RecordHoldMember(double time, bool slide) {
  if (hold_.RecordMember(hold_mask, slide))
    EndHold(time, false);
}

// 实时和稀疏事件回放共用量化公式。后者按事件时间结算上一个持续区间，
// 缺少下一帧的采样时刻，沿用原离线回放在区间上界直接入账的契约。
void RhythmGame::UpdateHold(double now, int held) {
  if (!hold_mask)
    return;
  const int keys = std::popcount(static_cast<unsigned>(hold_mask));
  const float elapsed = hold_.live
                            ? hold_.SegmentSeconds()
                            : std::clamp(static_cast<float>(now - hold_start_),
                                         0.f, HoldState::kDuration);
  const int subtotal = HoldState::Points(keys, elapsed, hold_display_.added);
  if (!hold_display_.mask && elapsed > HoldState::kInitialDelay) {
    hold_display_.mask = hold_mask;
    hold_display_.start =
        hold_.live ? now : hold_start_ + HoldState::kInitialDelay;
  }
  const int delta = std::max(0, subtotal - hold_points_);
  hold_score += delta;
  score += delta;
  hold_points_ = subtotal;
  if (elapsed >= HoldState::kDuration) {
    const int award = 1500 * keys;
    if (hold_.live) {
      hold_.QueueMax(award);
      EndHold(now, true);
    } else {
      max_award_time = hold_start_ + HoldState::kDuration;
      max_award = award;
      score += award;
      hold_score += award;
      EndHold(max_award_time, true);
    }
  } else if ((held & hold_mask) != hold_mask) {
    EndHold(now, false);
  }
}

// 26D12A–26D1DB 整组完成才开始计时。早按成员即使已松开，也先登记本组边沿，
// 下一次持续检查再按实际按住的来源决定是否结束。重叠请求不做部分追加。
void RhythmGame::AppendHold(const RhythmGroup& group, double now, int held) {
  const int add = group.Mask(true);
  if (!add)
    return;
  if (hold_.live)
    hold_.Register(hold_mask, add);
  else if ((held & add) != add)
    return;
  if (hold_mask & add)
    return;
  const bool added = hold_mask != 0;
  if (!added)
    hold_origin = hold_score;
  hold_mask |= add;
  hold_display_ = {.mask = added ? hold_mask : 0, .added = added, .start = now};
  hold_start_ = now;
  hold_points_ = 0;
}

}  // namespace anydiva
