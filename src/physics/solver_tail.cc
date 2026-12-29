#include <algorithm>
#include <cstddef>
#include <span>

#include "physics/solver_internal.h"

namespace anydiva::rig {
using namespace solver;

namespace {
// 新挂点可能把原先自由的几节一起搬进腰腿。只在深度超过粒子半径时调整，
// 不干预普通跟随、轻微接触及需要横向缝合的链。
bool NeedsContactFit(std::span<const Node> nodes,
                     std::span<const Particle> particles,
                     const Settings& settings) {
  bool buried = false;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const auto& node = nodes[i];
    if (node.sibling >= 0)
      return false;
    const float r = node.radius;
    if (r > 0 && Length2(DeepestContact(settings, particles[i].tip, r)) > r * r)
      buried = true;
  }
  return buried;
}
}  // namespace

// 视图从第一节可调关节开始，主链不含发根保护区。particles 为换位后的积分
// 起点，solved 在完整候选通过后才改变。临时点和候选矩阵不进入回跳检查点。
struct Physics::Impl::TailFit {
  const Settings& settings;
  std::span<const Node> nodes;
  std::span<const Particle> particles;
  std::span<Scratch> solved;
  std::span<TailGuide> guides;
  TailTarget target;
  Mat anchor;
  float floor;

  // 从已经满足挂点和角度限制的姿态出发，以整链位移平方和作为接受上限。
  float Initialize() {
    float cost = 0;
    for (std::size_t j = 0; j < nodes.size(); ++j) {
      guides[j].point = Pos(Shifted(solved[j].world, solved[j].span));
      cost += Length2(guides[j].point - particles[j].tip);
    }
    return cost;
  }

  // 发梢朝搬移后的原位置回收。反向约束只生成目标，不能直接用作蒙皮矩阵。
  void Backward() {
    guides.back().point = particles.back().tip;
    for (std::size_t j = nodes.size() - 1; j > 0; --j) {
      Vec& prev = guides[j - 1].point;
      const Vec point = guides[j].point;
      const float span = Length(Axis(solved[j].world)) * solved[j].span;
      prev = point + Unit(prev - point, -particles[j].direction) * span;
      prev += DeepestContact(settings, prev, nodes[j - 1].radius);
    }
  }

  // 先用原近邻解。后续迭代把目标主链的节点球也加入方向约束，避免先投影
  // 到身体表面又被主链推回。无解的中间姿态只用于形成下一轮引导点。
  bool Forward(bool refine, float max_cost, float& best_jump) {
    Mat base = anchor;
    bool feasible = true;
    float cost = 0;
    for (std::size_t j = 0; j < nodes.size(); ++j) {
      auto& [point, trial] = guides[j];
      const auto& node = nodes[j];
      const auto& link = solved[j];
      if (!NearestTailLink(base, settings, node, particles[j], link, trial,
                           refine ? &point : nullptr,
                           refine ? target : TailTarget{})) {
        feasible = false;
        trial = Aim(base, point - Pos(base), node.limits, settings.order);
      }
      base = Shifted(trial, link.span);
      point = Pos(base);
      if (point.y < floor + node.radius)
        feasible = false;
      if (!refine && !target.nodes.empty()) {
        const Vec old = Pos(Shifted(link.world, link.span));
        const float bound =
            std::max(kContactTolerance2, target.DepthSquared(old, node.radius));
        if (target.DepthSquared(point, node.radius) > bound)
          feasible = false;
      }
      cost += Length2(point - particles[j].tip);
    }
    const float jump = Length2(guides.back().point - particles.back().tip);
    if (!feasible || !(jump < best_jump && cost < max_cost))
      return false;
    for (std::size_t j = 0; j < nodes.size(); ++j)
      solved[j].world = guides[j].trial;
    best_jump = jump;
    return true;
  }

  // 旧发梢通常位于身体之外，但从新挂点到旧发梢的直线可能穿过腰部。
  // 按固定的方向权重寻找绕过身体的近邻解，先试身体接触，再核对主发束。
  // 只有整链通过才替换骨矩阵。最终接受的姿态参与速度反馈，放弃的候选不改变起点。
  bool PullTowardTip(float weight, float max_cost, float& best_jump) {
    Mat base = anchor;
    float cost = 0.f;
    for (std::size_t j = 0; j < nodes.size(); ++j) {
      const auto& node = nodes[j];
      const auto& link = solved[j];
      const Vec aim = Unit(particles.back().tip - Pos(base));
      Scratch fit = link;
      fit.world = Aim(base, Lerp(Unit(Axis(link.world)), aim, weight),
                      node.limits, settings.order);
      Vec point = Pos(Shifted(fit.world, fit.span));
      const Vec push = DeepestContact(settings, point, node.radius);
      if (Length2(push) > kDisplayGap2) {
        ProjectLinkContact(base, settings, node, fit, push);
        point = Pos(Shifted(fit.world, fit.span));
      }
      // 主链也可能占据刚让出的空间。不能只检测或修正最后一节。
      const auto clear = [&](Vec tip) {
        return Length2(DeepestContact(settings, tip, node.radius)) <=
                   kDisplayGap2 &&
               target.DepthSquared(tip, node.radius) <= kDisplayGap2;
      };
      if (!clear(point)) {
        if (!NearestTailLink(base, settings, node, particles[j], link,
                             fit.world, &point, target))
          return false;
        point = Pos(Shifted(fit.world, fit.span));
        if (!clear(point))
          return false;
      }
      if (point.y < floor + node.radius ||
          Dot(Axis(base), Axis(fit.world)) < 0.f)
        return false;
      cost += Length2(point - particles[j].tip);
      guides[j].trial = fit.world;
      base = Shifted(fit.world, fit.span);
    }
    const float jump = Length2(Pos(base) - particles.back().tip);
    if (!(jump < best_jump && cost < max_cost))
      return false;
    for (std::size_t j = 0; j < nodes.size(); ++j)
      solved[j].world = guides[j].trial;
    best_jump = jump;
    return true;
  }
};

// 47EC20 的挂点恢复在各层预测前执行。以下为离散换位深接触的数值补偿，
// 不更改普通物理步、重力或段长。仅允许读取已经完成本步积分的上游主链。
bool Physics::Impl::FitTransportedTail(int index) {
  const auto& c = chains[index];
  const bool child = c.parent >= 0;
  TailTarget target;
  if (child) {
    if (c.target < 0 || c.target != hair_roots[index] ||
        !GuardedTail(chains[c.target]))
      return false;
    const auto& root = chains[c.target];
    target.nodes = root.nodes;
    target.particles =
        std::span(current.particles).subspan(root.first, root.nodes.size());
  } else if (c.target >= 0 || !GuardedTail(c)) {
    return false;
  }
  const std::size_t skip = child ? 0 : 4;
  const auto& cfg = c.settings;
  if (c.nodes.size() <= skip || !c.links.empty() || !c.widths.empty() ||
      cfg.collision || cfg.shapes.empty())
    return false;
  if (stage && (!stage->attached.shapes.empty() || !stage->solids.empty()))
    return false;

  const auto nodes = std::span(c.nodes).subspan(skip);
  // 发梢回收始终以换位后、接触预处理之前的几何为目标，避免两次约束累计漂移。
  const auto points =
      std::span(restore_anchors.empty() ? current.particles : restore_points)
          .subspan(c.first + skip, nodes.size());
  auto links = std::span(scratch).subspan(c.first + skip, nodes.size());
  const auto& end = links.back();
  float jump = Length2(Pos(Shifted(end.world, end.span)) - points.back().tip);
  // 末节可能远长于碰撞球，按半径与段长中较小者判断是否需要尝试回收。
  // 仍然要求整链发生深穿入，而且候选能同时降低位移总量及发梢偏移。
  const auto& tip = nodes.back();
  const float tolerance =
      tip.radius > 0 ? std::min(tip.span, tip.radius) : tip.span;
  const float threshold = tolerance * tolerance;
  if (jump < threshold || !NeedsContactFit(nodes, points, cfg))
    return false;

  const Vec root = Pos(scratch[c.first].world);
  float floor = stage ? stage->Floor(root, cfg.radius) : -1000.f;
  if (root.y < floor)
    floor = -1000.f;
  Mat base = Mul(current.parents[index], c.frame);
  if (skip) {
    const auto& fixed = scratch[c.first + skip - 1];
    base = Shifted(fixed.world, fixed.span);
  }
  tail_guides.resize(nodes.size());
  TailFit fit{cfg, nodes, points, links, tail_guides, target, base, floor};
  const float max_cost = fit.Initialize();
  bool changed = fit.Forward(false, max_cost, jump);
  // 固定迭代上限。主链一旦回到原阈值内就交给子链独立处理，避免改变其挂点。
  constexpr int kMaxPasses = 16;
  for (int pass = 0; pass < kMaxPasses && (child || jump > threshold); ++pass) {
    fit.Backward();
    changed |= fit.Forward(true, max_cost, jump);
  }
  // 只在附属束的深接触换位中追加有限次搜索。常规动作和替代重力场
  // 不使用这项本地补偿，亦不在渲染阶段将旧方向混回已离开身体的姿态。
  if (changed && child && jump > threshold &&
      !current.external.gravity_override.current.active) {
    constexpr int kDirections = 8;
    for (int i = 1; i <= kDirections; ++i)
      fit.PullTowardTip(float(i) / kDirections, max_cost, jump);
  }
  return changed;
}
}  // namespace anydiva::rig
