#ifndef ANYDIVA_SRC_PHYSICS_PHYSICS_CARRIER_H_
#define ANYDIVA_SRC_PHYSICS_PHYSICS_CARRIER_H_

#include <algorithm>
#include <cmath>

#include "animation/rig_math.h"

namespace anydiva::rig::physics_detail {

/// 固定步的参考系变化。只在挂点离散换位时使用完整父变换，镜头和舞台编号不参与判断。
struct CarrierChange {
  Vec offset{};
  bool replaced{}, head_cut{};

  /// 头部单独跳转不应带动腰间的衣料链。
  bool Rebase(bool hair) const { return replaced || (hair && head_cut); }
};

/// 保存在物理检查点中。所有位置均为世界米，速度为每个 60 Hz 固定步的位移。
struct CarrierMotion {
  Mat head = Identity(), turn = Identity();
  Vec center{}, travel{};

  /// 跟随持续快速移动的舞台载体。起步、刹车或瞬移时不把位移直接注入节点速度。
  static Vec ContinuousOffset(Vec movement, Vec prior) {
    const float speed = Length(movement);
    if (speed <= .06f ||
        Length2(movement - prior) > std::max(.0225f, speed * speed * .36f))
      return {};
    const float t = std::clamp((speed - .06f) / .08f, 0.f, 1.f);
    return movement * (t * t * (3 - 2 * t));
  }

  /// 只检查实际关节。除原有的大幅换位外，单步转角及其相对上一步的变化同时超过
  /// 发根弯折范围时，视作头部的离散姿态切换。这个边界判据是实时解算近似。
  CarrierChange Advance(const Mat& next_head, Vec next_center, bool first,
                        bool resumed, float turn_limit, bool motion_boundary,
                        bool head_jump = false) {
    CarrierChange change;
    Vec movement = first || resumed ? Vec{} : next_center - center;
    Mat next_turn = Identity();
    if (!first) {
      change.offset = ContinuousOffset(movement, travel);
      const float trace = RotationTrace(head, next_head);
      change.replaced =
          resumed ||
          Length2(Pos(head) + change.offset - Pos(next_head)) > .16f * .16f ||
          trace < 2.f;
      if (change.replaced) {
        // 这一步已经整体搬移，不能再叠加平移。但仍需保存测得的速度，
        // 否则高速载体下一步总与零比较，每一帧都会被误当成首次换位。
        change.offset = {};
      } else {
        next_turn = Mul(next_head, Inverse(head));
        // 无过渡动作的边界允许较小的跳变，但仍须同时满足角度和角速度突变，
        // 不能因为收到了 SET_MOTION 就搬移正在连续摆动的头发。
        const float limit =
            1 + 2 * std::cos(motion_boundary ? turn_limit * .5f : turn_limit);
        change.head_cut = head_jump || (trace < limit &&
                                        RotationTrace(turn, next_turn) < limit);
      }
    }
    center = next_center;
    travel = movement;
    head = next_head;
    turn = next_turn;
    return change;
  }
};

}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_PHYSICS_CARRIER_H_
