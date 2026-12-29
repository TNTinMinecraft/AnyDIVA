#include "physics/hair_stage.h"

#include "physics/contact_direction.h"

namespace anydiva::rig::solver {
namespace {
// 静态球和胶囊的半径分开保存。每次沿胶囊轴重新寻找最近点，忽略一毫米内的微小误差。
const Collider* RoundObstacle(const Stage& stage, Vec point, float radius) {
  const Collider* obstacle = nullptr;
  float deepest = kDisplayGap2;
  for (const auto& shape : stage.solids) {
    if (shape.type != 1 && shape.type != 2)
      continue;
    Vec delta;
    if (!shape.Correction(point, radius, delta) || Length2(delta) <= deepest)
      continue;
    obstacle = &shape;
    deepest = Length2(delta);
  }
  return obstacle;
}
}  // namespace

bool OverlapsRoundStage(const Stage* stage, const Chain& chain,
                        std::span<const Scratch> scratch) {
  if (!stage || !chain.head || stage->solids.empty())
    return false;
  for (std::size_t j = 0; j < chain.nodes.size(); ++j) {
    const auto& s = scratch[chain.first + j];
    if (RoundObstacle(*stage, Pos(Shifted(s.world, s.span)),
                      chain.nodes[j].radius))
      return true;
  }
  return false;
}

bool FitRoundStage(const Stage& stage, const Mat& base, const Settings& cfg,
                   const Node& node, Scratch& fit) {
  const Vec old = Pos(Shifted(fit.world, fit.span));
  const Collider* obstacle = RoundObstacle(stage, old, node.radius);
  if (!obstacle)
    return false;
  const Vec origin = Pos(base), offset = old - origin;
  const float span = Length(offset);
  if (span <= Collider::kEps)
    return false;
  const float bound = std::min(.025f, .5f * span);
  const Vec preferred = Unit(offset);
  const float tolerance =
      std::max(kDisplayGap2, Length2(DeepestContact(cfg, old, node.radius)));
  // 限长后的末端在以父端为球心的球面上。每次把新碰到的身体或舞台形状加入同一组
  // 方向约束，避免两个胶囊分别推出时反复把同一节头发推入对方。
  std::array<DirectionLimit, 12> planes{};
  Vec end = old;
  for (std::size_t i = 0; i < planes.size() && obstacle; ++i) {
    if (!planes[i].Contact(*obstacle, origin, end, span, node.radius))
      return false;
    Vec direction;
    if (!NearestDirection(std::span(planes).first(i + 1), preferred, direction))
      return false;
    auto world = Aim(base, direction, node.limits, cfg.order);
    end = Pos(Shifted(world, fit.span));
    if (Length2(DeepestContact(cfg, end, node.radius, &obstacle)) > tolerance)
      continue;
    obstacle = RoundObstacle(stage, end, node.radius);
    if (obstacle)
      continue;

    // 过远的可行解分步接近。截短后还要验证其它接触，任何一处恶化都保留旧方向。
    if (Length2(end - old) > bound * bound) {
      world =
          Aim(base, offset + Limit(end - old, bound), node.limits, cfg.order);
      end = Pos(Shifted(world, fit.span));
    }
    if (!physics_detail::ClearsStage(cfg.shapes, old, end, node.radius) ||
        !physics_detail::ClearsStage(stage.solids, old, end, node.radius) ||
        !physics_detail::ClearsStage(stage.attached.shapes, old, end,
                                     node.radius))
      return false;
    fit.world = world;
    fit.hit = true;
    return true;
  }
  return false;
}
}  // namespace anydiva::rig::solver
