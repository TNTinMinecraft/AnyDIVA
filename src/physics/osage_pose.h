#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_POSE_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_POSE_H_

#include <algorithm>
#include <cstddef>
#include <span>

#include "physics/hair_constraints.h"
#include "physics/osage_contact.h"
#include "physics/osage_rotation.h"

namespace anydiva::rig::solver {

/// 47D6D0 / 47D7D8 仅在方向非零时归一化。初姿不沿用实时地面碰撞的短向量阈值。
inline Vec SeedOffset(Vec direction, float length) {
  const float distance = Length(direction);
  return distance > 0 ? (direction / distance) * length : Vec{};
}

/// 47D430 在预演循环前调用一次。parent 是当前挂点的上游关节，scale 仅对应该关节
/// 单独下发的局部缩放。数组按角色全局节点编号访问，不包含固定根。
/// 此处只摆放世界姿态并清世界速度。局部副本的点、速度和长度留给后续恢复或收尾。
inline void SeedHairPose(const Chain& chain, const Mat& parent,
                         const Stage* stage, std::span<Particle> particles,
                         std::span<Scratch> scratch, Vec scale = {1, 1, 1}) {
  if (chain.nodes.empty())
    return;
  const auto& cfg = chain.settings;
  Mat local = chain.local;
  local[12] *= scale.x;
  local[13] *= scale.y;
  local[14] *= scale.z;
  // 480370 先按分量合并常规角和初始角，不能把两组旋转矩阵分开相乘。
  Mat frame = Mul(Mul(parent, local), Rotation(cfg.angles + cfg.initial));
  Vec previous = Pos(frame);
  Vec direction = Axis(frame);
  const float floor = stage ? stage->Floor(previous, cfg.radius) : 1001.f;
  std::size_t k = chain.first;
  for (const auto& node : chain.nodes) {
    const float length = node.span * scale.x;
    Scratch candidate;
    candidate.predicted = previous + SeedOffset(direction, length);
    // 47D76B / 47D786 只测两批绑骨形状，按舞台、角色的顺序即时修正。
    // 初姿命中不进入摩擦反馈，不使用静态舞台点、段碰撞或同级限距。
    if (stage)
      osage::PushPoints(candidate, node.radius, stage->attached.shapes, false);
    osage::PushPoints(candidate, node.radius, cfg.shapes, false);
    auto& q = candidate.predicted;
    const float bottom = floor + node.radius;
    if (q.y < bottom && bottom < 1001.f) {
      q.y = bottom;
      q = previous + SeedOffset(q - previous, length);
    }
    const auto turn =
        RotateOsage(frame, q - Pos(frame), cfg.order, &node.limits);
    auto& s = scratch[k];
    s.world = turn.bone;
    s.local_angles.y = turn.y;
    s.local_angles.z = turn.z;
    // 47D99F 不压缩被推出的段。段首用于蒙皮，后继方向来自限角后的实际段末。
    s.span = std::max(length, Length(q - previous));
    frame = Shifted(s.world, s.span);
    s.predicted = Pos(frame);
    direction = s.predicted - previous;
    particles[k] = {s.predicted, {}, Unit(Axis(s.world)), s.span};
    previous = s.predicted;
    ++k;
  }
}
}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_POSE_H_
