#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_CONTACT_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_CONTACT_H_

#include <algorithm>
#include <cmath>
#include <span>

#include "physics/hair_constraints.h"
#include "physics/solver_force.h"

namespace anydiva::rig::solver::osage {

/// 47E770 / 47FB16 先缩放预测位移，再依次限父段和单个同级约束。
/// h 为步长倍率。模型段长与同级间距均以米计，不把步长当作骨骼缩放。
inline void Project(Scratch& link, const Particle& prior, Vec parent,
                    const Node& node, float h, std::span<const Scratch> all) {
  const Vec moved = ScaleHairDisplacement(prior.tip, link.predicted, h);
  link.predicted = LimitHairDistance(moved, parent, node.span);
  if (node.sibling >= 0)
    link.predicted = LimitHairDistance(
        link.predicted, all[node.sibling].predicted, node.spacing);
}

/// 47E87E / 47FCFC 的地面高度已包含根半径。抬高后绕父点重建原长，
/// 即使根在地面以下也要执行。最终速度由姿态阶段依据旧位置重新计算。
inline void FixFloor(Scratch& link, Particle& particle, Vec parent,
                     const Node& node, float ground) {
  const float y = ground + node.radius;
  if (!(link.predicted.y < y))
    return;
  link.predicted.y = y;
  Vec d = link.predicted - parent;
  const float squared = Length2(d);
  if (squared > Collider::kEps)
    d /= std::sqrt(squared);
  link.predicted = parent + d * node.span;
  particle.velocity = {};
  link.hit = true;
}

/// 4832A0 / 4832F0 的零类型终止项在加载时已截去。每次命中立即修正位置，
/// 只有静态形状可收紧速度保留上限。hit 记录是否命中，速度阶段只衰减一次。
inline void PushPoints(Scratch& point, float radius,
                       std::span<const Collider> shapes, bool fixed) {
  for (const auto& shape : shapes) {
    Vec delta;
    if (!shape.ContactDelta(point.predicted, radius, delta))
      continue;
    point.predicted += delta;
    point.hit = true;
    if (fixed)
      point.friction = std::min(point.friction, shape.friction);
  }
}

/// 483530 只处理球、胶囊和椭球。采样点按当前两端位置重算，每次命中让两端
/// 各自平移完整的修正量。不得将上一形状的修正延迟到整批结束后才应用。
inline void PushSegments(Scratch& first, Scratch& second, float radius,
                         std::span<const Collider> shapes) {
  for (const auto& shape : shapes) {
    if (shape.type != 1 && shape.type != 2 && shape.type != 4)
      continue;
    const Vec a = first.predicted, b = second.predicted;
    const Vec point =
        shape.type == 1 ? Collider::Closest(a, b, shape.a) : shape.Probe(a, b);
    Vec delta;
    if (!shape.ContactDelta(point, radius, delta))
      continue;
    first.predicted = a + delta;
    second.predicted = b + delta;
    first.hit = second.hit = true;
  }
}

/// 47F684 的 coli_type 仅控制自身相邻段。自由节点编号从零开始，0 是连根首段。
inline bool Adjacent(int mode, int j) {
  return mode != 0 && (mode != 1 || j != 0);
}

/// 47F983–47FA78 对固定的己方端点检测整条目标链，后一次未命中不清除上一次
/// 修正。只移动己方，不增加碰撞计数或修改摩擦。两个表均已跳过固定根。
inline Vec AvoidTargets(Vec point, float radius, std::span<const Node> nodes,
                        std::span<const Scratch> active,
                        std::span<const Particle> particles) {
  Vec last{};
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const Vec center = active.empty() ? particles[i].tip : active[i].predicted;
    const Vec d = point - center;
    const float d2 = Length2(d), total = radius + nodes[i].radius;
    if (d2 > Collider::kEps && d2 < total * total)
      last = d * (total / std::sqrt(d2) - 1.f);
  }
  return point + last;
}
}  // namespace anydiva::rig::solver::osage

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_CONTACT_H_
