#include "physics/hair_constraints.h"

#include "physics/contact_direction.h"

namespace anydiva::rig::solver {
void Chain::Prepare(const Mat& root_frame, const Parameters& params) {
  local = root_frame;
  head = object.find("_atam_") != std::string::npos;
  settings.Read(params, external, int(nodes.size()));
  frame = Mul(local, Rotation(settings.angles));
  // 内嵌参数先按根广播。声明点数不符时跳过整张逐点表，兼容省略计数的手写配置。
  const auto count = float(nodes.size());
  const bool rows = params.Number(external + ".node.length", count) == count;
  constexpr float limit = 179.f * (kPi / 180.f);
  const float hy = settings.hinge_y, hz = settings.hinge_z;
  int start = -1;
  for (int i = 0; i < int(nodes.size()); ++i) {
    auto& n = nodes[i];
    if (start < 0 && Usable(n.rest))
      start = i;
    if (!rows) {
      n.radius = settings.radius;
      n.mass = n.weight = 1.f;
      n.limits = {-hy, hy, -hz, hz};
      continue;
    }
    auto prefix = external + ".node." + std::to_string(i) + ".";
    n.radius = params.Number(prefix + "coli_r", settings.radius, 0, .3f);
    float cancel = params.Number(prefix + "inertial_cancel", 0, 0, 1);
    n.weight = params.Number(prefix + "weight", 1, .1f, 100);
    n.mass = n.weight - (n.weight - 1) * cancel;
    // 5A15A3 允许四项独立覆盖。47C690 先夹上界再夹下界，逆序区间恒取下界。
    const float ymin =
        std::max(-limit, params.Angle(prefix + "hinge_ymin", -hy));
    const float ymax = std::min(limit, params.Angle(prefix + "hinge_ymax", hy));
    const float zmin =
        std::max(-limit, params.Angle(prefix + "hinge_zmin", -hz));
    const float zmax = std::min(limit, params.Angle(prefix + "hinge_zmax", hz));
    n.limits = {ymin, std::max(ymin, ymax), zmin, std::max(zmin, zmax)};
  }
  // 蒙皮表可能省略没有顶点权重的中间骨。以首个有效绑定为基准向两端补齐。
  if (start < 0) {
    nodes.clear();
    return;
  }
  for (int i = start - 1; i >= 0; --i)
    nodes[i].rest = Shifted(
        Mul(nodes[i + 1].rest, Inverse(nodes[i + 1].rotation)), -nodes[i].span);
  for (int i = start + 1; i < int(nodes.size()); ++i)
    if (!Usable(nodes[i].rest))
      nodes[i].rest =
          Mul(Shifted(nodes[i - 1].rest, nodes[i - 1].span), nodes[i].rotation);
  for (auto& n : nodes) {
    n.inv = Inverse(n.rest);
    n.step = Axis(n.rotation) * n.span;
  }
  const Node& root = nodes.front();
  if (!Usable(reference))
    reference = Mul(root.rest, Inverse(Mul(local, root.rotation)));
  float y = Pos(root.rest).y;
  // 部分衣料的虚拟驱动骨不在 201 节人体骨架中。以下按名称和绑定高度估选
  // 可用的父关节，以继承动作根的移动，无法保证所有自定义模型的挂点都精确。
  if (head)
    fallback = "j_kao_wj";
  else if (anchor.find("skirt") != std::string::npos ||
           name.find("skirt") != std::string::npos)
    fallback = "kl_kosi_etc_wj";
  else if (name.find("cape") != std::string::npos ||
           name.find("collar") != std::string::npos ||
           name.find("necktie") != std::string::npos)
    fallback = "kl_mune_b_wj";
  else if (y > 1.31f)
    fallback = "j_kao_wj";
  else
    fallback = y < 1.08f ? "kl_kosi_etc_wj" : "kl_mune_b_wj";
}

// 47C580 对近零段先修正 Y，再计算与方向有关的重力分量，竖直向下时为两倍。
Vec GravityDirection(Vec d) {
  if (Length2(d) <= kGravity * kGravity)
    d.y = kGravity;
  return -kUp - d * (d.y / Length2(d));
}

// 比较候选方向时使用同一套原始半径。返回最大穿入的世界空间修正向量。
Vec DeepestContact(const Settings& cfg, Vec end, float radius,
                   const Collider** hit) {
  if (hit)
    *hit = nullptr;
  Vec best{}, delta{};
  for (const auto& shape : cfg.shapes)
    if (shape.Correction(end, radius, delta) &&
        Length2(delta) > Length2(best)) {
      best = delta;
      if (hit)
        *hit = &shape;
    }
  return best;
}

// 保持段长，在以父节点为球心的球面上滑动。最多尝试三轮，仅接受最深穿入量下降
// 的方向。多个接触不一定有可行交点，返回实际剩余的穿入量平方。
float ProjectLinkContact(const Mat& parent, const Settings& cfg,
                         const Node& node, Scratch& s, Vec delta) {
  const Vec origin = Pos(parent);
  Vec offset = Axis(s.world) * s.span;
  if (Length2(delta) <= kContactTolerance2)
    return Length2(delta);
  const float radius = Length(offset);

  struct Fit {
    Mat world;
    Vec offset, residual;
  };

  auto evaluate = [&](Vec direction) {
    Mat frame = Aim(parent, direction, node.limits, cfg.order);
    Vec step = Axis(frame) * s.span;
    return Fit{frame, step, DeepestContact(cfg, origin + step, node.radius)};
  };
  for (int pass = 0; pass < 3; ++pass) {
    // 球面与接触切平面相交成圆。取最近的方向后仍需遵守原始关节限位。
    Vec normal = delta / Length(delta);
    float height = std::clamp(Dot(offset + delta, normal), -radius, radius);
    Vec slide;
    if (!physics_detail::SlideEndpoint(offset, normal, height, radius, slide))
      break;
    Fit best = evaluate(slide);
    // 若第二个接触方向相反，用两切平面的交线与球面求交。
    // 把球心投影到交线得到弦中点，再取靠近旧端点的一端。
    if (Length2(best.residual) > kContactTolerance2 &&
        Dot(normal, best.residual) < 0) {
      Vec second = best.residual / Length(best.residual);
      Vec center, half;
      float h = Dot(best.offset + best.residual, second);
      if (ContactChord(normal, height, second, h, radius, center, half)) {
        Fit pair =
            evaluate(Dot(offset, half) < 0 ? center - half : center + half);
        if (Length2(pair.residual) < Length2(best.residual))
          best = pair;
      }
    }
    if (Length2(best.residual) >= Length2(delta))
      break;
    s.world = best.world;
    s.hit = true;
    delta = best.residual;
    if (Length2(delta) <= kContactTolerance2)
      break;
    offset = best.offset;
  }
  return Length2(delta);
}

// 47FA2A 的常规解继续按最后一次命中推离。这里的最深接触只用于换位时
// 筛选替代姿态，不会在内循环中移动上游粒子。
float TailTarget::DepthSquared(Vec tip, float radius, Collider* hit) const {
  float peak = 0;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    Vec correction;
    if (!Collider::Sphere(tip - particles[i].tip, radius + nodes[i].radius,
                          correction))
      continue;
    const float depth = Length2(correction);
    if (depth <= peak)
      continue;
    peak = depth;
    if (hit) {
      hit->type = 1;
      hit->a = particles[i].tip;
      hit->radius = nodes[i].radius;
    }
  }
  return peak;
}

// 每轮只增加一个接触平面。重新应用 ROM 铰链限角后，还要按真实端点验算。
bool NearestTailLink(const Mat& base, const Settings& cfg, const Node& node,
                     const Particle& particle, const Scratch& solved,
                     Mat& result, const Vec* guide, TailTarget target) {
  const Vec origin = Pos(base), parent = Unit(Axis(base)),
            previous = Unit(particle.direction);
  const float span = Length(Axis(solved.world)) * solved.span;
  if (span <= Collider::kEps)
    return false;
  const Vec preferred =
      guide ? Unit(*guide - origin, previous)
            : Unit(particle.tip - origin + previous * span, previous);
  const Vec end = Pos(Shifted(solved.world, solved.span));
  const float tolerance = std::max(
      kContactTolerance2, Length2(DeepestContact(cfg, end, node.radius)));
  const float target_tolerance =
      std::max(kContactTolerance2, target.DepthSquared(end, node.radius));
  std::array<DirectionLimit, 10> limits{{{-previous, 0}, {-parent, 0}}};
  auto allowed = [&](Vec d) {
    return Dot(previous, d) >= -.0001f && Dot(parent, d) >= -.0001f;
  };
  Vec direction = preferred;
  for (size_t i = 2; i <= limits.size(); ++i) {
    if ((i > 2 || !allowed(preferred)) &&
        !NearestDirection(std::span(limits).first(i), preferred, direction))
      return false;
    result = Aim(base, direction, node.limits, cfg.order);
    if (!allowed(Unit(Axis(result))))
      return false;
    const Vec endpoint = Pos(Shifted(result, solved.span));
    const Collider* body = nullptr;
    Collider sphere;
    if (Length2(DeepestContact(cfg, endpoint, node.radius, &body)) <=
        tolerance) {
      if (target.DepthSquared(endpoint, node.radius, &sphere) <=
          target_tolerance)
        return true;
      body = &sphere;
    }
    if (i == limits.size() || !body ||
        !limits[i].Contact(*body, origin, endpoint, span, node.radius))
      return false;
  }
  return false;
}

namespace {
// 483F10 的静态 5 号形状保存最小角和尺寸。复用原碰撞器，只用发节半径扩张盒面。
Vec DeepestBox(const Stage& stage, Vec point, float radius,
               const Collider** hit = nullptr) {
  Vec best{}, delta;
  if (hit)
    *hit = nullptr;
  for (const auto& shape : stage.solids)
    if (shape.type == 5 && shape.Correction(point, radius, delta) &&
        Length2(delta) > Length2(best)) {
      best = delta;
      if (hit)
        *hit = &shape;
    }
  return best;
}

// 薄盒的最近面可能在父点的另一侧，整节长度都不够越过它。此时才尝试其它可达面。
// 把半径计入各个平面的间隙，保留此前的方向限制，选择偏离预测方向最小的可行解。
bool ReachableFace(const Collider& box, Vec origin, float span, float radius,
                   Vec preferred, std::span<DirectionLimit> limits,
                   Vec& result) {
  constexpr Vec normals[] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                             {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
  const Vec midpoint = box.a + box.b * .5f;
  float best = -2.f;
  DirectionLimit chosen{};
  for (Vec normal : normals) {
    const float half = std::abs(Dot(normal, box.b)) * .5f;
    const float h = (Dot(normal, origin - midpoint) - half - radius) / span;
    if (h < -1.f || h > 1.f)
      continue;
    limits.back() = {-normal, h};
    Vec direction;
    if (!NearestDirection(limits, preferred, direction))
      continue;
    const float score = Dot(direction, preferred);
    if (score <= best)
      continue;
    best = score;
    chosen = limits.back();
    result = direction;
  }
  if (best < -1.f)
    return false;
  limits.back() = chosen;
  return true;
}
}  // namespace

bool TailOverlapsBox(const Stage& stage, const Chain& chain,
                     std::span<const Scratch> scratch) {
  if (stage.solids.empty())
    return false;
  for (std::size_t j = 4; j < chain.nodes.size(); ++j) {
    const auto& s = scratch[chain.first + j];
    const Vec end = Pos(Shifted(s.world, s.span));
    if (Length2(DeepestBox(stage, end, chain.nodes[j].radius)) > kDisplayGap2)
      return true;
  }
  return false;
}

// 定长和铰链可能把已推出的末端拉回台面。用支撑面约束方向，逐次复核真实碰撞形状。
// 这是换位后的补充修正。原版分阶段的 59487E 将 47F770 的重复碰撞标志置零。
bool FitTailBox(const Stage& stage, const Mat& base, const Settings& cfg,
                const Node& node, Vec previous, Scratch& solved) {
  if (stage.solids.empty())
    return false;
  const Vec old = Pos(Shifted(solved.world, solved.span));
  const Collider* box{};
  Vec end = old, delta = DeepestBox(stage, end, node.radius, &box);
  if (Length2(delta) <= kContactTolerance2)
    return false;
  const float span = Length(Axis(solved.world)) * solved.span;
  if (span <= Collider::kEps)
    return false;
  const Vec origin = Pos(base), parent = Unit(Axis(base)),
            preferred = Unit(Axis(solved.world));
  const float tolerance = std::max(
      kContactTolerance2, Length2(DeepestContact(cfg, old, node.radius)));
  std::array<DirectionLimit, 10> limits{{{-parent, 0}, {-previous, 0}}};
  for (std::size_t i = 2; i < limits.size(); ++i) {
    Vec direction;
    auto constraints = std::span(limits).first(i + 1);
    if (Length2(delta) > kContactTolerance2) {
      // 世界空间端点为 origin + span * d。将支撑面转成单位方向 d 的半空间。
      const Vec normal = Unit(delta);
      const float h = Dot(normal, origin - end - delta) / span;
      limits[i] = {-normal, h};
      const bool nearest = h >= -1 && h <= 1 &&
                           NearestDirection(constraints, preferred, direction);
      if (!nearest &&
          (!box || !ReachableFace(*box, origin, span, node.radius, preferred,
                                  constraints, direction)))
        return false;
    } else {
      const Collider* hit = nullptr;
      DeepestContact(cfg, end, node.radius, &hit);
      if (!hit || !limits[i].Contact(*hit, origin, end, span, node.radius))
        return false;
      if (!NearestDirection(constraints, preferred, direction))
        return false;
    }
    const Mat trial = Aim(base, direction, node.limits, cfg.order);
    if (Dot(Axis(trial), parent) < -.0001f ||
        Dot(Axis(trial), previous) < -.0001f)
      return false;
    end = Pos(Shifted(trial, solved.span));
    delta = DeepestBox(stage, end, node.radius, &box);
    if (Length2(delta) > kContactTolerance2 ||
        Length2(DeepestContact(cfg, end, node.radius)) > tolerance)
      continue;
    if (!physics_detail::ClearsStage(stage.solids, old, end, node.radius) ||
        !physics_detail::ClearsStage(stage.attached.shapes, old, end,
                                     node.radius))
      return false;
    solved.world = trial;
    solved.hit = true;
    return true;
  }
  return false;
}

void FitDisplayTailBox(const Stage& stage, const Mat& base, const Settings& cfg,
                       const Node& node, const Scratch& source,
                       Scratch& display) {
  if (stage.solids.empty())
    return;
  const Vec before = Axis(display.world) * display.span;
  if (!FitTailBox(stage, base, cfg, node, Unit(Axis(source.world)), display))
    return;
  // 与身体接触共用 15 毫米、四分之一节长的显示修正上限。
  const Vec delta = Axis(display.world) * display.span - before;
  const float bound = std::min(.015f, .25f * display.span);
  if (Length2(delta) > bound * bound)
    display.world =
        Aim(base, before + Limit(delta, bound), node.limits, cfg.order);
}

// 只有带轴向恢复力的长主链使用发根保护。动作覆盖可能改变 force，按当前配置判断。
bool GuardedTail(const Chain& c) {
  return c.head && c.parent < 0 && c.nodes.size() >= 8 && c.settings.force > 0;
}

// 发根保护会使端点重新进入上臂。非根段在多个接触之间也可能折回上一节。
// 这是补充的几何约束。保留原铰链和段长，仅接受通过角度及实际碰撞复核的候选。
void FitHairBend(const Mat& base, const Settings& cfg, const Node& node, int j,
                 Vec previous, bool guarded, Scratch& s) {
  const Vec parent = Unit(Axis(base)), preferred = Unit(Axis(s.world));
  if (!guarded && (j == 0 || Dot(parent, preferred) >= 0))
    return;
  const Vec origin = Pos(base);
  const float span = Length(Axis(s.world)) * s.span;
  if (span <= Collider::kEps)
    return;
  Vec end = origin + Axis(s.world) * s.span;
  const Collider* body{};
  const Vec push = DeepestContact(cfg, end, node.radius, &body);
  const float depth = Length2(push);
  if (guarded &&
      depth <= std::max(kContactTolerance2, .25f * node.radius * node.radius))
    return;

  // 每条限制均在单位方向球面上取一个半空间。受保护发根不再增加已有的过弯，
  // 普通段尝试返回上一段的前半球，且不得在一个固定步内反向翻转。
  const float turn = std::cos(kRootTurn);
  std::array<DirectionLimit, 10> limits{};
  if (guarded) {
    const float bend = j == 0 ? kRootTurn : .39f + .095f * j;
    limits[0] = {-previous, -std::min(turn, Dot(previous, preferred))};
    limits[1] = {-parent, -std::min(std::cos(bend), Dot(parent, preferred))};
    limits[2] = {-preferred, -turn};
  } else {
    limits[0] = {-parent, 0};
    limits[1] = {-previous, -turn};
  }
  const int count = guarded ? 3 : 2;
  const auto angular = std::span(limits).first(count);
  auto permitted = [&](Vec d) {
    for (const auto& l : angular)
      if (Dot(d, l.n) > l.h + .0001f)
        return false;
    return true;
  };
  // 胶囊只在当前最近点处建立接触圆。求得方向后再核对全部碰撞体，
  // 最多补充七个碰撞平面。多重接触无解时保留原来的普通段姿态。
  for (int i = count; i < count + 7; ++i) {
    if (guarded &&
        (!body || !limits[i].Contact(*body, origin, end, span, node.radius)))
      break;
    Vec direction;
    if (!NearestDirection(std::span(limits).first(i + int(guarded)), preferred,
                          direction))
      break;
    Mat trial = Aim(base, direction, node.limits, cfg.order);
    if (!permitted(Unit(Axis(trial))))
      break;
    end = origin + Axis(trial) * s.span;
    auto residual = DeepestContact(cfg, end, node.radius, &body);
    if (Length2(residual) <=
        (guarded ? kContactTolerance2 : std::max(kContactTolerance2, depth))) {
      s.world = trial;
      if (guarded)
        s.hit = true;
      return;
    }
    if (!guarded &&
        (!body || !limits[i].Contact(*body, origin, end, span, node.radius)))
      break;
  }
  if (!guarded)
    return;

  // 深接触无精确交点时，沿法向求角度范围内最靠外的候选，不能恶化其他接触。
  const Vec normal = Unit(push, {});
  Vec direction = normal;
  if (!permitted(normal) && !NearestDirection(angular, normal, direction))
    return;
  const Mat trial = Aim(base, direction, node.limits, cfg.order);
  if (!permitted(Unit(Axis(trial))))
    return;
  if (Length2(DeepestContact(cfg, origin + Axis(trial) * s.span,
                             node.radius)) >= depth)
    return;
  s.world = trial;
  s.hit = true;
}

// 短发束在两个反向挤压的胶囊间可能找不到切平面解。沿用发根的单步转角上限，
// 保持朝向父段的正半球，不改变段长或父关节。此处是数值回退，非原版公式。
static void FitTrappedStrand(const Mat& parent, const Settings& cfg,
                             const Node& node, Vec previous, Scratch& s) {
  const Vec origin = Pos(parent), preferred = Unit(Axis(s.world));
  const float span = Length(Axis(s.world)) * s.span;
  if (span <= Collider::kEps)
    return;
  const float turn = std::cos(kRootTurn);
  // 每步最多补八个接触面，避免不可行或接近平行的约束反复迭代。
  std::array<DirectionLimit, 10> limits{
      {{-Unit(Axis(parent)), 0}, {-previous, -turn}}};
  Vec end = origin + Axis(s.world) * s.span;
  const Collider* hit = nullptr;
  if (Length2(DeepestContact(cfg, end, node.radius, &hit)) <=
      kContactTolerance2)
    return;
  for (size_t i = 2; i < limits.size(); ++i) {
    Vec direction;
    if (!hit || !limits[i].Contact(*hit, origin, end, span, node.radius))
      return;
    if (!NearestDirection(std::span(limits).first(i + 1), preferred, direction))
      return;

    // 铰链限位可能重新引入穿透，因此只提交在真实碰撞体上复核通过的整步结果。
    Mat trial = Aim(parent, direction, node.limits, cfg.order);
    Vec actual = Unit(Axis(trial));
    if (Dot(actual, previous) < turn || Dot(actual, preferred) < turn ||
        Dot(actual, Axis(parent)) < 0)
      return;
    end = origin + Axis(trial) * s.span;
    Vec delta = DeepestContact(cfg, end, node.radius, &hit);
    if (Length2(delta) <= kContactTolerance2) {
      s.world = trial;
      s.hit = true;
      return;
    }
  }
}

// 限长会把已离开胶囊的端点拉回体内。短链先沿预测方向修正，再试上一物理步的
// 方向与链根恢复力方向。长主链只试上一步方向，避免抬臂时逐节沿手臂绕到身前。
void FitHairContact(const Mat& parent, const Settings& cfg, const Node& node,
                    Vec desired, Vec previous_direction, Vec root_axis,
                    bool long_tail, Scratch& s) {
  Vec offset = Axis(s.world) * s.span;
  if (!s.hit && Length2(offset - desired) <= kContactTolerance2)
    return;
  Vec delta = DeepestContact(cfg, Pos(parent) + offset, node.radius);
  float residual = Length2(delta);
  if (residual <= kContactTolerance2)
    return;
  if (!long_tail)
    residual = ProjectLinkContact(parent, cfg, node, s, delta);

  // 使用上一步的方向而非位置，让父节点平移不影响接触面的选边。
  // 候选须与上一方向同向且减少穿入，避免不可行的多重接触强行翻转发束。
  auto try_direction = [&](Vec direction) {
    Scratch candidate = s;
    candidate.world = Aim(parent, direction, node.limits, cfg.order);
    candidate.hit = true;
    Vec end = Pos(parent) + Axis(candidate.world) * candidate.span;
    float depth = ProjectLinkContact(parent, cfg, node, candidate,
                                     DeepestContact(cfg, end, node.radius));
    if (depth < residual &&
        Dot(previous_direction, Axis(candidate.world)) > 0) {
      s = candidate;
      residual = depth;
    }
  };
  if (residual > kContactTolerance2)
    try_direction(previous_direction);
  if (!long_tail && residual > kContactTolerance2)
    try_direction(root_axis);
  // 微小残差不值得改变后续惯性，仅在剩余穿入达到节点半径一成时再尝试。
  const float threshold = node.radius * .1f;
  if (!long_tail && residual > kContactTolerance2 &&
      residual >= threshold * threshold)
    FitTrappedStrand(parent, cfg, node, previous_direction, s);
}

}  // namespace anydiva::rig::solver
