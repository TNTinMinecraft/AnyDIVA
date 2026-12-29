#include <algorithm>
#include <cstddef>

#include "physics/osage_contact.h"
#include "physics/osage_pose.h"
#include "physics/osage_scale.h"
#include "physics/solver_force.h"
#include "physics/solver_internal.h"

namespace anydiva::rig {
using namespace solver;

// 父节点先完成搬移或静止初始化。预测和形状恢复结束后，从梢向根限长，锚点保持不动。
void Physics::Impl::PredictChain(int index, const Frame& input, bool initial,
                                 float step) {
  const auto& c = chains[index];
  const auto& cfg = c.settings;
  Mat parent = ParentFrame(c, input);
  Mat base = Mul(parent, c.frame);
  const int start = c.first, end = start + int(c.nodes.size());
  auto& particles = current.particles;
  if (initial)
    SeedHairPose(c, parent, stage, particles, scratch);
  else
    Transport(index, parent);
  // 47EE50 → 47E590 直接从搬移后的端点预测。挂点使用当前姿态，步长由
  // 求解路径决定。不可因呈现间隔改变而给自由点再叠一次身体位移。
  current.parents[index] = parent;
  if (c.head && !initial && !raw_osage && !runtime_step && step > 0 &&
      HairRebased() && !restore_anchors.empty())
    ProjectRestoredHair(index);
  // 47EE50 必须先搬移自由点，再从本步挂点限角。反过来会在角色运动时
  // 重复施加一次位移，子链会把它当成父骨真实运动。
  if (c.has_children && !cfg.route.Combined())
    WriteEarlyPose(index, EarlyPose::kTransported);
  for (int i = start; i < end; ++i) {
    scratch[i].input_tip = particles[i].tip;
    scratch[i].input_velocity = particles[i].velocity;
  }
  PredictForces(c, base, input.wind);
  if (cfg.stiffness > 0)
    RestoreShape(c, base);
  for (int i = end - 2; i >= start; --i) {
    // 当前模型没有单独的 +34 数据。与原始三段算例一致，以子段模型长度作为反向上界。
    const float back = c.nodes[i + 1 - start].span;
    auto& point = scratch[i].predicted;
    const Vec child = scratch[i + 1].predicted;
    point = LimitHairDistance(point, child, back);
  }
}

// 47E693 的分阶段路径在所有点碰撞前从根到梢处理地面。整条链只按根选择一次高度。
void Physics::Impl::ConstrainChain(int index, float scale) {
  const auto& c = chains[index];
  Vec root = TransformPoint(current.parents[index], Pos(c.frame)), prev = root;
  // 没有碰撞描述时世界原点并非地面，镜头下方的演员越过零点时尤其不能强推整链。
  const float ground = stage ? stage->Floor(root, c.settings.radius) : -1000.f;
  for (int j = 0; j < int(c.nodes.size()); ++j) {
    const auto& n = c.nodes[j];
    auto& s = scratch[c.first + j];
    auto& tip = s.predicted;
    auto& particle = current.particles[c.first + j];
    osage::Project(s, particle, prev, n, scale, scratch);
    if (stage)
      osage::FixFloor(s, particle, prev, n, ground);
    prev = tip;
  }
}

// 47FB16 合并路径只测当前点。目标链已由调用方处理，地面必须晚于静态点与绑骨点。
void Physics::Impl::ProjectMerged(int index, int j, Vec parent, float scale) {
  const auto& c = chains[index];
  const auto& node = c.nodes[j];
  const int k = c.first + j;
  auto& point = scratch[k];
  auto& particle = current.particles[k];
  osage::Project(point, particle, parent, node, scale, scratch);
  if (stage)
    osage::PushPoints(point, node.radius, stage->solids, true);
  if (!c.skip_bound)
    CollideLink(index, ContactPass::kPoints, k, k, node.radius);
  if (stage) {
    const Vec root = TransformPoint(current.parents[index], Pos(c.frame));
    osage::FixFloor(point, particle, parent, node,
                    stage->Floor(root, c.settings.radius));
  }
}

// 47F3D7 / 47F5D5 对 BOC 关联点借用源点半径。随动舞台先于角色碰撞，
// 两批共用同一组可变端点。分阶段的静态点已由 ChainContacts 处理。
void Physics::Impl::CollideLink(int index, ContactPass pass, int start, int end,
                                float radius) {
  const auto& c = chains[index];
  if (pass == ContactPass::kPoints) {
    if (stage)
      osage::PushPoints(scratch[end], radius, stage->attached.shapes, false);
    osage::PushPoints(scratch[end], radius, c.settings.shapes, false);
    return;
  }
  // 相邻段的顺序是当前节点、父点。只有首段会读写根；根的临时修正保留到两批
  // 形状全部处理完毕，再丢弃它，等效于 47F55B 的备份和 47F745 的恢复。
  Scratch root;
  if (end < 0)
    root.predicted = TransformPoint(current.parents[index], Pos(c.frame));
  auto& other = end < 0 ? root : scratch[end];
  if (stage)
    osage::PushSegments(scratch[start], other, radius, stage->attached.shapes);
  osage::PushSegments(scratch[start], other, radius, c.settings.shapes);
}

// 47F300 和 47F4F0 逐节点先处理 BOC 邻接，再处理自身。静态舞台只参与逐点检测。
void Physics::Impl::ChainContacts(int index, ContactPass pass) {
  const auto& c = chains[index];
  const bool segments = pass == ContactPass::kSegments;
  const bool attached =
      !c.skip_bound && (!c.settings.shapes.empty() ||
                        (stage && !stage->attached.shapes.empty()));
  const bool solids = !segments && stage && !stage->solids.empty();
  if (!attached && !solids)
    return;
  // coli_type=0 跳过自身线段，1 跳过根段，2 检测全部线段。
  const int mode = c.settings.collision;
  if (segments && !mode && c.links.empty())
    return;
  auto next = c.links.begin();
  for (int j = 0; j < int(c.nodes.size()); ++j) {
    const int k = c.first + j;
    const float r = c.nodes[j].radius;
    auto& s = scratch[k];
    if (solids)
      osage::PushPoints(s, r, stage->solids, true);
    if (!attached)
      continue;
    while (next != c.links.end() && next->first == k) {
      CollideLink(index, pass, k, next->second, r);
      ++next;
    }
    if (!segments)
      CollideLink(index, pass, k, k, r);
    else if (osage::Adjacent(mode, j))
      CollideLink(index, pass, k, j ? k - 1 : -1, r);
  }
}

// 47FA2A 在整个目标链上复用同一修正向量，只在循环结束后加回最后一次命中。
Vec Physics::Impl::AvoidTarget(Vec tip, float radius, const Chain& target,
                               const Chain& source) const {
  // 同层链已经预测并完成阶段 3/4。跨层时使用已完成的上一层或尚未预测的旧粒子，
  // 避免回跳后把上次显示帧遗留的预测缓冲当作当前姿态。
  const auto count = target.nodes.size();
  const auto positions =
      std::span(current.particles).subspan(target.first, count);
  std::span<const Scratch> active;
  if (target.depth == source.depth)
    active = std::span(scratch).subspan(target.first, count);
  return osage::AvoidTargets(tip, radius, target.nodes, active, positions);
}

// 单节且碰撞体跟随同一挂点时，二次投影会把定长修正连续写回速度。
// 只保留原始固定步的碰撞。合并槽已处理同挂点胶囊，显示帧不再重复推出。
bool Physics::Impl::PinnedStrand(const Chain& c) {
  if (!c.head || c.parent >= 0 || c.nodes.size() != 1 || c.target >= 0 ||
      !c.links.empty() || c.nodes.front().sibling >= 0 ||
      c.settings.bodies.size() != 1)
    return false;
  const auto& body = c.settings.bodies.front();
  return body.a == c.anchor &&
         (body.type == 1 || (body.type == 2 && body.b == c.anchor));
}

// OPD 记录的是上游关节空间里的端点。每层独立推进游标，按段混合长度和铰链角。
// 固定步更新粒子和父矩阵，显示子帧只写蒙皮和临时矩阵，防止暂停时重复推进。
bool Physics::Impl::ReplayChain(int index, const Frame& input,
                                PhysicsPose* output, const Mat& local) {
  const auto& c = chains[index];
  auto& object = objects[c.source];
  if (object.clips.empty())
    return false;
  Mat parent = ParentFrame(c, input), frame = Mul(parent, c.frame);
  if (!output)
    current.parents[index] = parent;
  auto& cursors = object.cursors;
  cursors.clear();
  for (std::size_t i = 0; i < object.clips.size(); ++i)
    cursors.push_back(object.clips[i]->begin(c.track_offset,
                                             input.layers[i].frame, parent,
                                             frame, c.settings.order));
  int k = c.first;
  for (auto& node : c.nodes) {
    auto span = cursors.back().Next();
    for (int i = int(cursors.size()) - 2; i >= 0; --i)
      span.Blend(cursors[i].Next(), input.layers[i].weight);
    frame = span.Apply(frame);
    auto& s = scratch[k];
    s.world = frame;
    // OPD 曲线求得的是世界段长，带角色身高缩放的 X 轴只能应用一次。
    s.span = c.head ? span.LocalSpan(frame) : span.length;
    if (output && !node.name.empty())
      (*output)[node.name] = Mul(local, Mul(frame, node.inv));
    frame = Shifted(frame, s.span);
    if (!output) {
      // 480D60…95 只写回放姿态和端点。保留头发已有的世界速度，初次加载时为零。
      // 不用相邻 OPD 样本反算速度，否则切回实时会把回放内的位移再次积分。
      auto& point = current.particles[k];
      const Vec velocity = c.head ? point.velocity : Vec{};
      point = {Pos(frame), velocity, Axis(frame), s.span};
      s.predicted = Pos(frame);
    }
    ++k;
  }
  return true;
}

// 慢速替代重力的片段在载体更新前保存显示方向。普通片段的快照查找
// 由 PrepareHairEntry 处理，镜头和渲染帧率均不改变解算器时钟。
bool Physics::Impl::BeginHairSegment(const Frame& input, float scale) {
  auto& blend = current.hair_blend;
  // 实时入口直接呈现写骨结果。只有离线固定步重建使用旧方向缓冲。
  if (runtime_step) {
    blend = {};
    return false;
  }
  if (!blend.local.empty() && blend.Weight(current.tick - 1) >= 1.f)
    blend.local.clear();
  if (!(scale > 0.f && scale < 1.f) ||
      !current.external.gravity_override.current.active ||
      input.layers.size() != 1 || hair_levels.empty())
    return false;
  const auto& layer = input.layers.front();
  if (layer.rate <= 0.f || layer.skin_frame < 0 ||
      std::abs(layer.frame - layer.skin_frame) > .001)
    return false;
  const auto next = std::upper_bound(motion_starts.begin(), motion_starts.end(),
                                     current.tick);
  if (next == motion_starts.begin() || *std::prev(next) != current.tick)
    return false;
  // 入段快照替换了旧场景的姿态。若头和腰都跨越整个躯干，叠回旧方向
  // 会把前一舞台的受力延长到新场景。仅跳过显示缓冲，仍须准备并积分。
  const auto entry = hair_entries.find(current.tick);
  if (entry != hair_entries.end() && entry->second.stage_changed) {
    const auto old_head = Pos(current.carrier.head);
    const auto old_waist = current.carrier.center;
    const auto waist =
        Pos(input.Joint("n_hara_cp", Identity(), "kl_kosi_etc_wj"));
    const auto head = Pos(HeadFrame(input));
    const auto torso2 =
        std::max(Length2(old_head - old_waist), Length2(head - waist));
    if (torso2 > 0 && std::min(Length2(head - old_head),
                               Length2(waist - old_waist)) > 4 * torso2) {
      blend = {};
      return true;
    }
  }
  HoldHairDirections(current.carrier.head);
  return true;
}

// 只缓存显示方向。连续的小片段可能在上次过渡结束前再次重申，
// 从上一次采样的显示方向接续，不能把混合结果写回粒子速度。
void Physics::Impl::HoldHairDirections(const Mat& previous_head) {
  auto& blend = current.hair_blend;
  const auto local = Inverse(previous_head);
  const float progress =
      blend.local.empty() ? 1.f : blend.Weight(current.tick - 1.);
  blend.local.resize(current.particles.size());
  for (const auto& level : hair_levels)
    for (int index : level) {
      const auto& c = chains[index];
      for (int k = c.first; k < c.first + int(c.nodes.size()); ++k) {
        const auto next =
            Unit(TransformVector(local, current.particles[k].direction));
        blend.local[k] = physics_detail::HairTransition::Turn(blend.local[k],
                                                              next, progress);
      }
    }
}

// 首次可见时优先恢复装配阶段的状态。没有对应快照时，固定和连续模式分别
// 回退到姿态预演或摆姿。仅无动作的静态姿态保留 60 次整步松弛。
void Physics::Impl::IntegrateChains(const Frame& input, bool initial,
                                    float scale) {
  if (!initial) {
    SolveChains(input, {.scale = scale});
    return;
  }
  // 没有动作目标时是调用方提供的静态姿态。沿用风场及普通角色约束，
  // 不伪造 MOTHEAD 事件或固定帧快照。
  const bool fixed =
      !input.layers.empty() && input.layers.front().motion_id >= 0;
  if (fixed && !levels.empty()) {
    // 首次可见可能在隐藏片段之后。只在实际动作入口恢复对应快照，避免
    // 把隐藏期间已经过期的局部姿态误当作当前帧。连续模式绝不补做静止松弛。
    const auto& layer = input.layers.front();
    const float frame = static_cast<float>(layer.frame);
    bool restored = false;
    if (precomputed && layer.skin_frame >= 0 &&
        (runtime_step || std::abs(layer.frame - layer.skin_frame) <= .001)) {
      const auto key = physics_detail::MakeOsageKey(layer.motion_id,
                                                    float(layer.skin_frame));
      if (key && HasPreparedHair(*key)) {
        RequestHair(*key);
        restored = ConsumeHair();
        carrier_change.head_cut = restored;
      }
    }
    if (restored || (active && active->motion.Sequential())) {
      if (!restored)
        SeedHair(input, -1);
      SolveChains(input, {.scale = scale});
      CaptureHair(input.HairStep(scale));
    } else {
      // 与 DuePreparations 的单精度事件游标对齐。
      int count = -1;
      for (const auto& event : hair_events)
        if (frame == event.frame)
          count = event.iterations;
      const int iterations =
          active ? active->motion.PreparationIterations() : -1;
      WarmHair(input, frame,
               physics_detail::WarmupIterations(iterations, count));
    }
    return;
  }
  for (int i = 0; i < 60; ++i)
    SolveChains(input, {.scale = scale, .initial = i == 0});
  CaptureHair(input.HairStep(scale));
}

// 5946E0 的阶段在挂接层级之外。子链求力读父链的预测姿态，阶段 5
// 再读父链碰撞后的最终骨矩阵。两处使用同一个挂点会把碰撞提前一拍。
void Physics::Impl::SolveChains(const Frame& input, ChainStep pass) {
  const auto [scale, initial, sequence, warm_round, source] = pass;
  const bool warm = warm_round >= 0;
  // 连续预演使用普通步长，但与固定预演一样不添加显示用的接触保护。
  const bool preparing = warm || sequence;
  // 预演和播放都按本次采样的模型取倍率。旧挂点在 Transport 中仍使用
  // 上一步的身高，所有链完成后再一起更新，不能把时间步长当作模型缩放。
  hair_height = physics_detail::UniformHeight(input.model);
  // 衣料根的换位判定独立于头部载体。只有原始动作交界登记为衣料入口
  // 时才建立本步标记。匹配了准备快照的链优先使用自身的恢复结果。
  if (!preparing) {
    garment_moved.clear();
    if (!initial && input.layers.size() <= 1 &&
        garment_entries.contains(runtime_step ? entry_tick : current.tick))
      garment_moved.resize(chains.size());
  }
  const float hair_scale = input.HairStep(scale);
  const float merged_scale = input.HairStep(scale, true);
  // 所有 OSG 的计时入口均由装备档决定，头发、衣料和身体共用同一组阶段。
  if (!preparing && current.snapshot)
    RestoreSnapshots(input);
  prior_roots.clear();
  if (levels.size() > 1 && (runtime_step || preparing)) {
    prior_roots.resize(chains.size());
    for (int root : levels.front())
      prior_roots[root] = current.parents[root];
  }
  staged_chains.clear();
  merged_chains.clear();
  for (const auto& group : levels) {
    for (int i : group) {
      auto& c = chains[i];
      if (preparing && !objects[c.source].clips.empty())
        continue;
      if (source >= 0 && c.source != static_cast<std::size_t>(source))
        continue;
      c.recorded = ReplayChain(i, input);
      if (c.recorded)
        continue;
      const bool combined = c.settings.route.Combined();
      const float step = warm ? c.settings.route.Step(warm_round, hair_scale)
                         : combined ? merged_scale
                                    : hair_scale;
      if (!initial && step <= 0 && !ChainRebased(i)) {
        HoldHair(i, input);
        continue;
      }
      if (combined) {
        // 槽 4 延后处理。关联链读取的是尚未更新的点，不能读到上一显示帧。
        for (int k = c.first; k < c.first + int(c.nodes.size()); ++k)
          scratch[k].predicted = current.particles[k].tip;
        merged_chains.push_back(i);
        continue;
      }
      PredictChain(i, input, initial, step);
      // 47E693 的父段与同级限距属于本链预测。后续块读取已限长的邻点，
      // 不能等整件服装都求力后才统一修正。
      ConstrainChain(i, hair_scale);
      if (c.has_children)
        WriteEarlyPose(i, EarlyPose::kPredicted);
      if (c.head && HairRebased() && !restore_anchors.empty())
        std::fill_n(restore_ready.begin() + c.first, c.nodes.size(), 1);
      staged_chains.push_back(i);
    }
  }
  if (hair_scale > 0)
    for (auto contact : {ContactPass::kPoints, ContactPass::kSegments})
      for (int i : staged_chains)
        ChainContacts(i, contact);
  for (int i : staged_chains) {
    if (chains[i].parent >= 0)
      current.parents[i] = ParentFrame(chains[i], input);
    FinishHair(i, hair_scale, preparing);
  }
  // 5948E0 已经结束阶段 5 的块不再积分。合并入口在写骨时按实际父端投影。
  for (int i : merged_chains) {
    // 槽 10 的放大步长只作用于本轮未经过阶段 5 的发链。
    const float h = warm ? chains[i].settings.route.Step(warm_round, hair_scale)
                         : merged_scale;
    PredictChain(i, input, initial, h);
    FinishHair(i, h, preparing);
  }
  current.parent_height = hair_height;
}
}  // namespace anydiva::rig
