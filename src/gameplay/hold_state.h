#ifndef ANYDIVA_SRC_GAMEPLAY_HOLD_STATE_H_
#define ANYDIVA_SRC_GAMEPLAY_HOLD_STATE_H_

#include <array>
#include <cstdint>

namespace anydiva {

/// 一局普通演奏的 HOLD 时钟与来源。下标对应 △、○、×、□，每个集合的位号
/// 对应输入映射槽，组合键同一个来源可同时出现在多条轨道上。
class HoldState {
 public:
  using Sources = std::array<std::uint64_t, 4>;
  static constexpr float kInitialDelay = 1.f / 6.f;
  static constexpr float kDuration = 5.f;

  bool live{};  ///< 实时更新使用单精度累计秒，离线稀疏事件使用音轨时间差。

  /// 先合并同方向的新来源，再检验所有活动轨道是否仍有已登记的按键。
  /// 失去任意一路即整组收尾，不能给本次松手补时。
  bool BeginFrame(int active, int held, const Sources& fresh,
                  const Sources& down);

  /// 收集已经给出判定的成员的新增来源。返回是否应在本组完成前结束旧段。
  bool RecordMember(int active, bool slide);

  /// 只有整组结束才清空累计边沿，分次补齐的同押保留先前的来源。
  void ClearGroup() { group_ = {}; }

  /// 新开或追加时登记本组来源。重叠的请求只能补齐空槽，不能改动计时起点。
  void Register(int active, int add);

  /// 仅在允许刷新分数的 PV_END 派发帧调用。offset_ms 是全曲和单曲校准之和，
  /// 不包含普通目标构造的固定修正。每局最多请求一次，资格按上一轮判断。
  void QueueFinalStep(int offset_ms);

  /// 来源仍有效时累加实际更新秒数。返回是否使用了正补偿，决定 MAX 当步能否入账。
  bool Advance(float dt, bool added);

  /// 从最后一次成功追加起算，保留原版累计后再减段起点的单精度舍入。
  float SegmentSeconds() const;

  /// H+3D 在有效 HOLD 的某段首次越过计分门槛后置位。已收尾时由调用方屏蔽。
  bool CrossedThreshold() const { return crossed_threshold_; }

  /// 计算本段的绝对持续分。初次门槛和追加门槛不同，不含满奖和之前的段。
  static int Points(int keys, float seconds, bool added);

  /// 普通路径到满时仅留下一笔待发值。同次判定重新开始会撤销未发放的奖励。
  void QueueMax(int points) { pending_max_ = points; }

  /// 下一次允许更新时领取一次，和显示动画是否还在播放无关。
  int TakeMax();

 private:
  Sources fresh_{}, group_{}, saved_{};
  float elapsed_{}, segment_start_{};
  float final_extra_{};
  bool final_requested_{}, crossed_threshold_{};
  int pending_max_{};
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_GAMEPLAY_HOLD_STATE_H_
