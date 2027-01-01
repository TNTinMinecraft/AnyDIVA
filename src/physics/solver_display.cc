#include "physics/hair_stage.h"
#include "physics/solver_internal.h"

namespace anydiva::rig {
using namespace solver;

// 动作可覆盖碰撞参数，单节头发先按结构登记。宽袖的横向距离同时登记正反向引用。
void Physics::Impl::LinkDisplayChains(const std::vector<int>& owner) {
  for (auto& c : chains) {
    if (c.head)
      has_display_chains = true;
    if (!c.external.starts_with("c_sleeve_"))
      continue;
    has_display_chains = true;
    for (int j = 0; j < int(c.nodes.size()); ++j) {
      const auto& n = c.nodes[j];
      if (n.sibling < 0)
        continue;
      auto& peer = chains[owner[n.sibling]];
      if (peer.depth != c.depth)
        continue;
      c.widths.push_back({j, n.sibling, n.spacing});
      peer.widths.push_back({n.sibling - peer.first, c.first + j, n.spacing});
    }
  }
}

// 在定长球面上限制两侧缝线宽度。若端点距邻点超过允许值，两个球面的交线
// 是一个圆。取圆上最近点后再按关节限角，整链提交前仍要核对所有邻距。
void Physics::Impl::FitSeam(const Chain& c, int j, const Mat& frame, Vec old,
                            Scratch& fit) const {
  const Vec origin = Pos(frame);
  for (int pass = 0; pass < 3; ++pass) {
    bool moved = false;
    for (auto [index, other, spacing] : c.widths) {
      if (index != j)
        continue;
      const auto& peer = scratch[other];
      Vec at = Pos(Shifted(peer.world, peer.span));
      float width = std::max(Length(old - at), spacing);
      Vec step = Axis(fit.world) * fit.span;
      if (Length2(origin + step - at) <= width * width)
        continue;
      Vec toward = at - origin;
      float radius = Length(step), distance = Length(toward);
      if (distance < Collider::kEps || radius < Collider::kEps)
        continue;
      float height = (radius * radius + distance * distance - width * width) *
                     .5f / distance;
      Vec next;
      if (!physics_detail::SlideEndpoint(step, toward / distance, height,
                                         radius, next))
        continue;
      fit.world = Aim(frame, next, c.nodes[j].limits, c.settings.order);
      moved = true;
    }
    if (!moved)
      break;
  }
}

// 头发主链的旋转会放大子链挂点偏移。显示补偿不得把原本离开身体的子链拉回体内。
// 快速排除一毫米内的平移，较大修正按本步端点试移。这里不改变粒子或缓存的速度。
bool Physics::Impl::KeepsAttachments(int chain_index) {
  const auto& chain = chains[chain_index];
  if (!chain.has_children)
    return true;
  // 动作覆盖会交换链参数。只复用装配时的索引，碰撞体和 OPD 标志取当前值。
  for (int index : child_chains[chain_index]) {
    auto& child = chains[index];
    const auto& source = scratch[child.parent];
    auto old = source.world, next = display_frames[child.parent - chain.first];
    if (child.end_parent) {
      const float span = child.ParentEndSpan(source.span);
      old = Shifted(old, span);
      next = Shifted(next, span);
    }
    if (RotationTrace(old, next) < 1 + 2 * std::cos(kRootTurn))
      return false;
    const Vec delta = TransformPoint(next, Pos(child.frame)) -
                      TransformPoint(old, Pos(child.frame));
    const float distance2 = Length2(delta);
    if (distance2 > .010f * .010f)
      return false;
    if (distance2 <= kDisplayGap2)
      continue;
    if (child.recorded)
      return false;
    child.settings.Update(body_joints);
    if (child.settings.shapes.empty())
      continue;
    for (int j = 0; j < int(child.nodes.size()); ++j) {
      const float radius = child.nodes[j].radius;
      const Vec start = current.particles[child.first + j].tip;
      const float after =
          Length2(DeepestContact(child.settings, start + delta, radius));
      if (after > kDisplayGap2 &&
          after > Length2(DeepestContact(child.settings, start, radius)))
        return false;
    }
  }
  return true;
}

// 显示帧按关节顺序恢复候选。前一段偏移时，下一段尽量指向原端点。
// 只接受减轻穿入且不破坏已有接触的姿态，所有速度和插值起点仍由固定步持有。
bool Physics::Impl::TryDisplayChain(int chain_index, Mat frame, bool stitch,
                                    bool round_contact) {
  const auto& c = chains[chain_index];
  bool changed = false;
  const auto& cfg = c.settings;
  float ground = stage ? stage->Floor(Pos(frame), cfg.radius) : -1000.f;
  if (Pos(frame).y < ground)
    ground = -1000;
  // 单节发束没有后续段会放大微调。袖摆仍按 1 毫米阈值过滤抖动。
  const bool pinned = PinnedStrand(c), tail = GuardedTail(c);
  const float tolerance = pinned ? kContactTolerance2 : kDisplayGap2;
  if (tail && !round_contact) {
    bool overlap = false;
    for (int j = 0; j < 4 && !overlap; ++j) {
      const auto& s = scratch[c.first + j];
      const Vec end = Pos(Shifted(s.world, s.span));
      overlap =
          Length2(DeepestContact(cfg, end, c.nodes[j].radius)) > kDisplayGap2;
    }
    if (!overlap && !(stage && TailOverlapsBox(*stage, c, scratch)))
      return false;
  }
  display_frames.resize(c.nodes.size());
  for (int j = 0; j < int(c.nodes.size()); ++j) {
    const auto& node = c.nodes[j];
    const auto& s = scratch[c.first + j];
    Vec old = Pos(Shifted(s.world, s.span)), origin = Pos(frame);
    Scratch fit = s;
    if (changed)
      fit.world = Aim(frame, old - origin, node.limits, cfg.order);
    Vec tested = changed ? Pos(Shifted(fit.world, s.span)) : old;
    Vec delta = DeepestContact(cfg, tested, node.radius);
    const float initial_depth2 = Length2(delta);
    if (initial_depth2 > tolerance) {
      Vec step = Axis(fit.world) * s.span;
      // 身体和舞台可能在同一段上形成多个接触面。显示层最多重投影三轮，
      // 每轮重新读取最深穿入，避免一次投影后袖口仍残留小幅重叠。
      for (int pass = 0; pass < 3; ++pass) {
        ProjectLinkContact(frame, cfg, node, fit, delta);
        tested = Pos(Shifted(fit.world, s.span));
        delta = DeepestContact(cfg, tested, node.radius);
        if (Length2(delta) <= kContactTolerance2)
          break;
      }
      Vec correction = Axis(fit.world) * s.span - step;
      // 缝线两侧只再各留一个显示阈值。更大的补偿容易在切场前一帧翻折袖摆。
      float bound = std::min(stitch ? 2 * physics_detail::kDisplayGap : .010f,
                             .25f * s.span);
      // 同挂点单节发束无后续段，允许较大转动。主链与袖摆保留更小的改动上限。
      if (pinned)
        bound = std::min(.022f, .32f * s.span);
      // 袖摆的局部接触允许稍大的显示回写，但仍受四分之一段长限制。
      if (c.external.starts_with("c_sleeve_"))
        bound = std::min(.011f, .25f * s.span);
      if (tail)
        bound = std::min(.015f, .25f * s.span);
      if (Length2(correction) > bound * bound)
        fit.world =
            Aim(frame, step + Limit(correction, bound), node.limits, cfg.order);
    }
    if (tail && j >= 4 && stage)
      FitDisplayTailBox(*stage, frame, cfg, node, s, fit);
    // 前四节主链约束由发根求解负责，避免显示修正再次改变根向。
    if (c.head && stage && (!tail || j >= 4))
      FitRoundStage(*stage, frame, cfg, node, fit);
    if (stitch)
      FitSeam(c, j, frame, old, fit);
    frame = Shifted(fit.world, s.span);
    const Vec end = Pos(frame);
    const float distance2 = Length2(end - old);
    if (distance2 > .025f * .025f)
      return false;
    if (distance2 > kContactTolerance2) {
      // 限幅、舞台和缝线都能移动候选点。仅在坐标完全相同时复用本节的接触结果。
      const bool same =
          end.x == tested.x && end.y == tested.y && end.z == tested.z;
      const float after = same ? Length2(delta)
                               : Length2(DeepestContact(cfg, end, node.radius));
      if (after > kDisplayGap2) {
        const float before = changed
                                 ? Length2(DeepestContact(cfg, old, node.radius))
                                 : initial_depth2;
        if (after > before)
          return false;
      }
      // 横向约束可能把袖摆推回另一侧。复用舞台间隙判定，逐个检查身体碰撞体。
      if (stitch && (distance2 > .010f * .010f ||
                     !ClearsStage(cfg.shapes, old, end, node.radius)))
        return false;
      if (!StageClear(stage, old, end, node.radius, ground + node.radius))
        return false;
      changed = true;
    }
    display_frames[j] = fit.world;
  }
  if (!changed || (c.head && !KeepsAttachments(chain_index)))
    return false;
  for (auto [index, other, spacing] : c.widths) {
    const auto& s = scratch[c.first + index];
    const auto& peer = scratch[other];
    Vec old = Pos(Shifted(s.world, s.span)),
        next = Pos(Shifted(display_frames[index], s.span));
    Vec at = Pos(Shifted(peer.world, peer.span));
    if (stitch) {
      // 第二次接触不再增加缝线拉伸。仅留 2 微米给矩阵往返舍入。
      float allowed = std::max(spacing, Length(old - at)) + .000002f;
      if (Length2(next - at) > allowed * allowed)
        return false;
    } else if (!PreservesWidth(old, next, at, spacing))
      return false;
  }
  return true;
}

// 先完成同层的插值，再对袖摆和同挂点单节发束做显示修正。预录轨迹始终直接播放。
void Physics::Impl::FitDisplayChains(std::span<const int> group,
                                     const Frame& input, PhysicsPose& skin,
                                     const Mat& local) {
  auto apply = [&](int index, bool stitch, bool round_contact) {
    const auto& c = chains[index];
    if (!TryDisplayChain(index, Mul(ParentFrame(c, input), c.frame), stitch,
                         round_contact))
      return;
    for (std::size_t i = 0; i < c.nodes.size(); ++i) {
      const auto& n = c.nodes[i];
      scratch[c.first + i].world = display_frames[i];
      if (!n.name.empty())
        skin[n.name] = Mul(local, Mul(display_frames[i], n.inv));
    }
  };
  seam_chains.clear();
  for (int index : group) {
    auto& c = chains[index];
    // 头发和挂在父链上的子链在换位步由父变换一次性接回。
    // 根衣物链仍要保留本帧的身体或舞台接触校正，避免下一显示帧才补这一项。
    const bool rebased_parent =
        ChainRebased(index) && (c.head || c.parent >= 0);
    if (c.skip_bound || (c.head && raw_osage) || rebased_parent ||
        !objects[c.source].clips.empty())
      continue;
    // 单节发束与胶囊共用同一挂点。合并槽已在限长后完成接触，
    // 显示时再次投影会让定位偏离实播，并使暂停前后的发梢跳动。
    const bool body_contact =
        !c.settings.bodies.empty() &&
        (c.external.starts_with("c_sleeve_") ||
         (PinnedStrand(c) && !c.settings.route.Combined()) || GuardedTail(c));
    const bool round_contact = OverlapsRoundStage(stage, c, scratch);
    if (!body_contact && !round_contact)
      continue;
    c.settings.Update(body_joints);
    apply(index, false, round_contact);
    if (!c.widths.empty())
      seam_chains.push_back(index);
  }
  // 以本层已经接受的整链姿态为基准，只在存在横向缝线时微调剩余接触。
  for (int index : seam_chains)
    apply(index, true, false);
}

// 原版实采主骨的 +X 轴直接指向本步粒子。实时入口即使替换整链快照，
// 也不能再叠加旧方向或把混合出来的中间姿态再次推离碰撞体。
// 固定步定位仍按采样分数衔接，预录轨迹由 ReplayChain 独立处理。
void Physics::Impl::DrawLayer(std::span<const int> group, const Frame& input,
                              PhysicsPose& skin, float fraction,
                              const Mat& local) {
  const auto& blend = current.hair_blend;
  const float progress = !runtime_step && !raw_osage && !blend.local.empty()
                             ? blend.Weight(current.tick - 1. + fraction)
                             : 1.f;
  const Mat head = progress < 1.f ? HeadFrame(input) : Identity();
  for (int i : group) {
    auto& c = chains[i];
    if (ReplayChain(i, input, &skin, local)) {
      ++recorded;
      continue;
    }
    Mat parent = ParentFrame(c, input);
    Mat frame = Mul(parent, c.frame);
    const bool blending = c.head && progress < 1.f;
    bool align = ChainRebased(i) && fraction < 1;
    // 显示端和固定步使用同一动画挂点，不能把父链的碰撞修正再次传给子链。
    Mat adjust = Identity();
    if (align) {
      const int root = c.head ? hair_roots[i] : i;
      adjust = Mul(root == i ? parent : ParentFrame(chains[root], input),
                   Inverse(current.parents[root]));
    }
    for (int j = 0; j < int(c.nodes.size()); ++j) {
      auto& n = c.nodes[j];
      auto& p = current.particles[c.first + j];
      auto& s = scratch[c.first + j];
      Vec direction =
          Unit(Lerp(s.previous, p.direction, fraction), p.direction);
      if (align)
        direction = Unit(TransformVector(adjust, direction), direction);
      // 只混合方向，保持各节长度及铰链限位，不能把显示过渡反算成下一步的速度。
      if (blending) {
        const auto from =
            Unit(TransformVector(head, blend.local[c.first + j]), direction);
        direction =
            physics_detail::HairTransition::Turn(from, direction, progress);
      }
      s.span = s.prior_span + (p.span - s.prior_span) * fraction;
      s.world = Aim(frame, direction, n.limits, c.settings.order);
      if (!n.name.empty())
        skin[n.name] = Mul(local, Mul(s.world, n.inv));
      frame = Shifted(s.world, s.span);
    }
  }
}

// 重绘或固定步插值时，显示骨架和动作层可能与积分输入不同。
// 在写蒙皮前统一刷新，发链的局部接触仍由 FitDisplayChains 按需计算。
void Physics::Impl::PrepareDisplay(const Frame& input) {
  Select(input.layers);
  UpdateJoints(input);
  // 右端整步可能已切场。用显示时刻和当前动作的 0x4F 重新选场，
  // 不改积分时钟和检查点。下一次 Tick 会按自身时钟重新选择。
  SelectStage(input, BaseStage(sample_seconds));
  for (auto& sheet : sheets)
    if (objects[sheet.source].clips.empty())
      sheet.settings.Update(body_joints);
}

// 先插值本层全部节点，校验接触与袖宽后再挂接子链。补偿只写显示姿态。
void Physics::Impl::Draw(const Frame& input, PhysicsPose& skin,
                         float fraction) {
  recorded = 0;
  Mat local = Inverse(input.model);
  for (auto& group : levels) {
    DrawLayer(group, input, skin, fraction, local);
    // 实机主骨直接跟随完成约束的粒子。仅固定步重建需要额外的显示接触保护。
    if (has_display_chains && !runtime_step)
      FitDisplayChains(group, input, skin, local);
  }
  for (const auto& tie : ties) {
    Mat root =
        Mul(input.model,
            Mul(Deformation(input.skin, "j_kao_wj", Identity()), tie.bind));
    Mat oriented = Aim(root, Axis(scratch[tie.source].world), tie.limits, 0);
    skin[tie.name] = Mul(local, Mul(oriented, tie.inv));
  }
  for (std::size_t i = 0; i < sheets.size(); ++i) {
    const auto& recording = objects[sheets[i].source];
    sheets[i].Draw(current.grids[i], input, skin, local, fraction, recording,
                   stage);
    if (!recording.clips.empty())
      ++recorded;
  }
}
}  // namespace anydiva::rig
