#include <algorithm>
#include <array>
#include <bit>

#include "gameplay/rhythm.h"

namespace anydiva {
namespace {

// 26B1CE 与 26B5E0。键盘按方向生成本轮移动量，多路同向不会使速度翻倍。
constexpr float kStepDistance = 1.8753750324249268f * 2.5f;
constexpr float kPointDistance = 3.0006000995635986f;

}  // namespace

// 26E225 在判定后才推进倒计时。进入外窗的点开启本轮分配，剩余量可提前
// 填充已派发的续点。跨帧保留每个目标已吸收的距离，丢弃未分配的余额。
void RhythmGame::AdvanceTargets(int held) {
  std::array<float, 2> budget{};
  if (step_ > .000001f) {
    for (int i = 0; i < 2; ++i)
      if (held & (16 << i))
        budget[i] = kStepDistance;
  }
  bool open = false;
  for (auto& target : targets_) {
    target.remaining -= step_;
    const auto& group = Group(target.index);
    if (group.notes.size() != 1 || !group.notes[0].Chain()) {
      budget = {};
      continue;
    }
    if (!open && target.remaining > .130f)
      continue;
    open = true;
    if (target.slide_distance < kPointDistance) {
      const int direction = group.notes[0].lane - 4;
      budget[1 - direction] = 0.f;
      const float used =
          std::min(budget[direction], kPointDistance - target.slide_distance);
      target.slide_distance += used;
      budget[direction] -= used;
    }
    if (group.chain_end)
      budget = {};
  }
}

// 26D415 与 26D4C8。连滑在最内早界后检查新按或已蓄满的距离，单滑只看新按。
// 外窗内先尝试正向改判。+68 暂存的反向档仅在越过 70 ms 迟界后自动兑现。
void RhythmGame::JudgeSingleSlide(const RhythmGroup& group, double time,
                                  double error, int window,
                                  const RhythmInputFrame& input) {
  const bool chain = group.notes.front().Chain();
  const bool fresh = (input.pressed & group.Mask()) != 0;
  chain_input_ = chain && fresh;
  if (chain && static_cast<float>(error) < -.030f)
    return;
  if (fresh || (chain && targets_.front().slide_distance >= kPointDistance)) {
    RecordHoldMember(time, true);
    Resolve(group, chain ? 0 : window / 2, time, error, input.held);
    return;
  }
  if ((input.pressed & 48) && slide_fallback_ == 8) {
    slide_fallback_ = 4 + window / 2;
    fallback_error_ = error;
  }
  if (slide_fallback_ != 8 && static_cast<float>(error) > .070f) {
    RecordHoldMember(time, true);
    Resolve(group, slide_fallback_, time, fallback_error_, input.held);
  }
}

bool RhythmGame::MemberHit(std::size_t group, std::size_t member) const {
  if (group != next || group >= chart.groups.size())
    return false;
  const auto& notes = Group(group).notes;
  if (member >= notes.size())
    return false;
  if (slide_hits_)
    return (slide_hits_ & (1u << member)) != 0;
  return (hit_mask & (1 << notes[member].lane)) != 0;
}

// 255389 以 X 的最小值和最大值决定左右端点。目标在 DSC 中的顺序不一定从左到右。
// 两个成员独立锁存判定，组分数只在两端完成或上层判超时时结算一次。
void RhythmGame::JudgeSlidePair(const RhythmGroup& group, double time,
                                double error, int window,
                                const RhythmInputFrame& input) {
  const auto& a = group.notes[0];
  const auto& b = group.notes[1];
  const int code = window / 2;
  auto accept = [&](unsigned index) {
    const unsigned member = 1u << index;
    if (slide_hits_ & member)
      return;
    slide_hits_ |= member;
    hit_mask |= 1 << group.notes[index].lane;
    RecordMember(index, code, error);
  };

  if (a.lane != b.lane) {
    // 内收与外开都允许跨帧补齐。只有一边时另一边等待，不能把它记作反向 WRONG。
    for (unsigned i = 0; i < 2; ++i)
      if (input.pressed & (1 << group.notes[i].lane))
        accept(i);
  } else {
    // 同向时先处理该方向的自然端点。274A30/40 统计当前不同的输入槽，
    // 同一个槽的键盘和手柄不能重复占位。第二个来源不一定再产生逻辑边沿。
    const int lane = a.lane;
    const unsigned left = a.x <= b.x ? 0u : 1u;
    const unsigned first = lane == 4 ? left : 1u - left;
    // 26C533 只读取已经判定的同伴。次端若排在谱面前面，必须等下一轮再检查。
    for (unsigned i = 0; i < 2; ++i) {
      if (i == first) {
        if (input.pressed & (1 << lane))
          accept(i);
      } else if ((slide_hits_ & (1u << first)) &&
                 std::popcount(input.slide_down[lane - 4]) >= 2) {
        accept(i);
      }
    }
  }
  if (slide_hits_ == 3)
    Resolve(group, worst_, time, worst_error_, input.held);
}

}  // namespace anydiva
