#include <cmath>

#include "physics/osage_scale.h"
#include "physics/solver_internal.h"
#include "resources/dsc.h"

namespace anydiva::rig {
using namespace solver;

namespace {

// 黑幕及不可见演员没有可沿用的上一画面。显隐只影响显示方向，不暂停真实物理。
bool VisibleAt(const ChartTimeline& timeline, int performer, double seconds) {
  const auto placement = timeline.Place(performer, seconds);
  const auto fade = timeline.VisualAt(seconds).fade;
  return (!placement || placement->visible) &&
         timeline.ActorAlpha(performer, seconds) > 0 &&
         (!fade || fade->mode != 0 || fade->Sample(seconds)[3] < 1.f);
}

// 屈身或甩头时头部可以移动很远。头、腰同时跨过两倍躯干长度才视为整人搬移。
bool NearbyPose(const physics_detail::CarrierMotion& carrier,
                const Mat& previous_head) {
  const float torso2 = Length2(Pos(carrier.head) - carrier.center);
  const float travel2 = std::min(
      Length2(carrier.travel), Length2(Pos(carrier.head) - Pos(previous_head)));
  return torso2 > 0.f && travel2 < 4.f * torso2;
}

}  // namespace

// 4800BC 逐条保存本轮完成的自由点。停步且没有恢复请求时收尾被跳过，
// 预录曲线没有更新这块局部缓存。两种情况都保留上次有效的实时副本。
void Physics::Impl::CaptureHair(float scale) {
  if (scale <= 0 && !HairRebased())
    return;
  for (const auto& layer : levels) {
    for (int index : layer) {
      const auto& c = chains[index];
      if (c.recorded)
        continue;
      const Mat parent = physics_detail::HairReference(current.parents[index],
                                                       current.parent_height);
      for (int k = c.first; k < c.first + int(c.nodes.size()); ++k) {
        const auto& p = current.particles[k];
        current.local[k] = physics_detail::OsageLocal::Capture(
            parent, p.tip, p.velocity, scratch[k].local_angles, p.span);
      }
      current.has_local[index] = 1;
    }
  }
}

// 没有预制快照时，先用动画挂点的刚体变化将各子链参考送入新场景。
// 上游父链随后发生的碰撞只移动子链根，不能作为子链坐标变换再旋转整条发尾。
void Physics::Impl::GatherAnchors(const Frame& input) {
  restore_anchors.clear();
  // 47EE50 在实际物理步中使用本轮输入挂点。这里的父链搬移与额外投影
  // 只为固定步回放缺少准备快照时的显示连续性服务。
  if (runtime_step || !HairRebased())
    return;
  restore_anchors.resize(chains.size());
  restore_points.resize(current.particles.size());
  restore_ready.assign(current.particles.size(), 0);
  for (const auto& layer : hair_levels) {
    for (int index : layer) {
      const auto& c = chains[index];
      if (c.parent < 0)
        continue;
      const int root = hair_roots[index];
      const Mat delta =
          Mul(ParentFrame(chains[root], input), Inverse(current.parents[root]));
      restore_anchors[index] = Mul(delta, current.parents[index]);
    }
  }
}

// 角度只用来恢复插值方向，不从段末反推速度。
void Physics::Impl::RestoreHair(int index, const Mat& parent) {
  const auto& c = chains[index];
  if (!current.has_local[index]) {
    // 仅有 OPD 历史时没有本链实时快照，沿用上一步可用的世界姿态换坐标。
    MoveChain(c, Mul(parent, Inverse(current.parents[index])), 1.f, true);
    return;
  }
  const Mat reference = physics_detail::HairReference(parent, hair_height);
  Mat bone = Mul(parent, c.frame);
  for (int k = c.first; k < c.first + int(c.nodes.size()); ++k) {
    const auto& local = current.local[k];
    auto& p = current.particles[k];
    auto& s = scratch[k];
    local.Restore(reference, p.tip, p.velocity);
    s.local_angles = local.angles;
    p.span = s.prior_span = local.span;
    const auto ry = RotY(local.angles.y), rz = RotZ(local.angles.z);
    bone =
        c.settings.order == 1 ? Mul(Mul(bone, ry), rz) : Mul(Mul(bone, rz), ry);
    s.world = bone;
    s.span = p.span;
    p.direction = s.previous = Unit(Axis(bone), p.direction);
    bone = Shifted(bone, p.span);
  }
}

// 分阶段求解在预测前按深度冻结快照参考。合并求解逐链写骨，子链
// 必须等到父骨完成本拍碰撞后再解码局部位置与速度，不能先恢复再搬移。
void Physics::Impl::RestoreSnapshots(const Frame& input) {
  for (const auto& group : levels)
    for (int i : group)
      if (restored_chains[i] &&
          (chains[i].parent < 0 || !chains[i].settings.route.Combined()))
        RestoreHair(i, ParentFrame(chains[i], input));
}

// 缺少原始姿态快照时，旧节点可能已经在新姿态的胶囊内部。仅对独立分阶段链
// 做一次无时间增量的几何投影。起点在这之后记录，避免把身体换位造成的穿入计入速度。
// 这是本地重建策略。零步长、跨链缝合和替代重力场仍走各自的原始约束。
void Physics::Impl::ProjectRestoredHair(int index) {
  const auto& c = chains[index];
  std::copy_n(current.particles.begin() + c.first, c.nodes.size(),
              restore_points.begin() + c.first);
  // 同层目标尚未完成预测，不能把上一显示帧的临时端点当作这一步的接触面。
  if ((c.target >= 0 && chains[c.target].depth == c.depth) || c.skip_bound ||
      c.settings.route.Combined() || c.settings.shapes.empty() ||
      !c.links.empty() || !c.widths.empty() ||
      current.external.gravity_override.current.active)
    return;
  bool deep = false;
  for (int j = 0; j < int(c.nodes.size()); ++j) {
    const auto& node = c.nodes[j];
    // 同层横向约束可能引用排在后面的链。只有已经预测的邻点属于当前固定步。
    if (node.sibling >= 0 && !restore_ready[node.sibling])
      return;
    const Vec tip = current.particles[c.first + j].tip;
    if (node.radius > 0 &&
        Length2(DeepestContact(c.settings, tip, node.radius)) >
            node.radius * node.radius)
      deep = true;
  }
  if (!deep)
    return;
  const int end = c.first + int(c.nodes.size());
  for (int k = c.first; k < end; ++k) {
    scratch[k].predicted = current.particles[k].tip;
    scratch[k].hit = false;
    scratch[k].friction = 1.f;
  }
  ConstrainChain(index, 1.f);
  ChainContacts(index, ContactPass::kPoints);
  ChainContacts(index, ContactPass::kSegments);
  FitHairPose(index, 1.f);
  for (int k = c.first; k < end; ++k) {
    current.particles[k].tip = scratch[k].predicted;
    // FixFloor 会清空速度。这里只借用其几何约束，保留挂点恢复的入射速度。
    current.particles[k].velocity = restore_points[k].velocity;
  }
}

// 衣料沿用既有仿射变换。普通跟随只改点，整套坐标搬移才同时旋转速度和方向。
void Physics::Impl::MoveChain(const Chain& c, const Mat& delta, float follow,
                              bool transported) {
  for (int i = c.first; i < c.first + int(c.nodes.size()); ++i) {
    auto& p = current.particles[i];
    p.tip = Lerp(p.tip, TransformPoint(delta, p.tip), follow);
    if (transported) {
      p.direction = Unit(TransformVector(delta, p.direction), p.direction);
      p.velocity = TransformVector(delta, p.velocity);
      scratch[i].previous = p.direction;
    }
  }
}

// 同一根下的衣料链共享换位判定，各自使用实际父关节变换。头发仍按头部参考系处理。
bool Physics::Impl::ChainRebased(int index) const {
  const auto& c = chains[index];
  if (c.head)
    return HairRebased();
  // 头部/腰部载体只服务于发链。衣料必须依据自身根挂点的位移判断，
  // 否则镜头或头部切换会让未换位的袖口、裙摆被整套搬移一帧。
  return restored_chains[index] ||
         (!garment_moved.empty() && garment_moved[hair_roots[index]]);
}

// 47ED88 同步跟随参考。恢复后直接返回，PredictChain 和 HoldHair 都会把参考更新为 parent。
// 实时衣料和发束共用同一局部跟随公式。固定步缺少实测时钟时才估算衣料的整链搬移。
void Physics::Impl::Transport(int index, const Mat& parent) {
  const auto& c = chains[index];
  if (restored_chains[index]) {
    // 合并槽 4 的父链已经写回。分阶段链和根链已在 RestoreSnapshots 恢复。
    if (c.parent >= 0 && c.settings.route.Combined())
      RestoreHair(index, parent);
    return;
  }
  const auto& old_parent = current.parents[index];
  if (c.head || runtime_step || !prior_roots.empty()) {
    if (c.head && HairRebased()) {
      RestoreHair(index, c.parent >= 0 && !restore_anchors.empty()
                             ? restore_anchors[index]
                             : parent);
      return;
    }
    const float follow =
        current.follow.Resolve(c.follow_group, c.settings.cancel);
    if (follow > 0) {
      // 子链跟随动画根的刚体运动。父裙链当前的末段仍是段长约束的起点，
      // 但把它的摆动也加进跟随量会把同一次旋转施加两次。
      const bool child = c.parent >= 0 && !prior_roots.empty();
      const int root = child ? hair_roots[index] : index;
      const Mat prior = physics_detail::HairReference(
          child ? prior_roots[root] : old_parent, current.parent_height);
      const Mat next = physics_detail::HairReference(
          child ? current.parents[root] : parent, hair_height);
      for (int k = c.first; k < c.first + int(c.nodes.size()); ++k) {
        auto& p = current.particles[k];
        p.tip = physics_detail::FollowOsagePoint(p.tip, prior, next, follow);
      }
    }
    return;
  }
  if (c.parent < 0 && !garment_moved.empty()) {
    // 使用本链根的实际挂点，而不是头部/腰部全局载体。这样只有自身
    // 发生离散换位的衣料才会清速并刚体搬移，连续动作仍保留惯性。
    const Vec anchor = Pos(c.local);
    const Vec travel =
        TransformPoint(parent, anchor) - TransformPoint(old_parent, anchor);
    garment_moved[index] = Length2(travel) > .16f * .16f ||
                           RotationTrace(old_parent, parent) < 2.f;
  }
  const bool moved = ChainRebased(index);
  const float follow =
      moved ? 1 : current.follow.Resolve(c.follow_group, c.settings.cancel);
  if (follow > 0)
    MoveChain(c, Mul(parent, Inverse(old_parent)), follow, moved);
}

// 按槽位分别收集衣料挂点换位候选和头发准备时刻。二者不共用触发条件。
// osage_init 只列显式初值。SET_MOTION 自身也能生成快照候选，不得用
// 初值表判定快照是否存在，也不能因单独的摄影机或场次指令重置发束。
void Physics::Impl::CollectTransitionEntries(const Song& song,
                                             const ChartTimeline& timeline,
                                             int performer) {
  hair_entries.clear();
  garment_entries.clear();
  edit_loop_edges.clear();
  const Chart* chart = song.Choose();
  for (const auto& candidate : song.charts)
    if (candidate.path.filename() == timeline.script.name)
      chart = &candidate;

  for (const auto& cue : timeline.motions) {
    if (cue.performer != performer || cue.time <= 0 || cue.time > 36000 ||
        !std::isfinite(cue.time))
      continue;
    // 77 和 91 没有 SET_PLAYDATA 的装备帧键。重复选中同一动作仍是新实例。
    if (cue.loop ||
        (cue.previous >= 0 && timeline.motions.at(cue.previous).loop))
      edit_loop_edges.push_back(cue.time);
    const int tick = int(std::ceil(cue.time * kStepsPerSecond - 1.e-6));
    // 同一步多次写入时以最终启用的片段为准。
    hair_entries.erase(tick);
    // 同一动作从中段继续也可能出现独立的手臂换位。此处只收集候选，
    // 不从 SET_MOTION 本身推断收到了原版的 47EF15 恢复请求。
    if (cue.previous >= 0 && cue.blend_seconds <= 0 && cue.rate > 0)
      garment_entries.insert(tick);
    else
      garment_entries.erase(tick);
    const int frame = cue.SkinFrame();
    if (cue.previous < 0 || frame < 0 || cue.blend_seconds > 0 || cue.rate <= 0)
      continue;
    const auto& prior = timeline.motions.at(cue.previous);
    auto& entry = hair_entries[tick];
    entry.time = cue.time;
    entry.frame = frame;
    // 同动作、同播放起点才是连续推进候选。片段重启或同名动作跳帧另行准备。
    entry.continuing = prior.index == cue.index && !prior.start_permille &&
                       std::abs(prior.FrameAt(cue.time, 0) - cue.frame) <= .001;
    // 原版只在独立动作从零帧开始且全屏遮挡时把右端快照延后，避免
    // 黑幕切换前提前显示新发束。普通同动作续播不触发该保持。
    if (frame == 0 && prior.index != cue.index) {
      const auto fade = timeline.VisualAt(cue.time).fade;
      entry.covered =
          fade && fade->mode == 0 && fade->Sample(cue.time)[3] >= 1.f;
    }
    const auto name = song.Motion(performer, cue.index, chart);
    if (name.empty())
      continue;
    const auto field = std::upper_bound(
        timeline.fields.begin(), timeline.fields.end(), cue.time,
        [](double t, const FieldCue& change) { return t < change.time; });
    const auto stage_name = song.fields.find(
        field == timeline.fields.begin() ? 1 : std::prev(field)->index);
    const bool listed = std::any_of(
        song.osage_init.begin(), song.osage_init.end(), [&](const auto& item) {
          const auto& entry = item.second;
          return entry.motion == name && entry.frame == frame &&
                 (entry.stage.empty() || stage_name == song.fields.end() ||
                  stage_name->second == entry.stage);
        });
    entry.listed = listed;
    if (stage_name != song.fields.end()) {
      // CHANGE_FIELD 的整数序号会频繁变化。同名舞台上的普通切镜不算新环境。
      auto prior_field = field;
      while (prior_field != timeline.fields.begin() &&
             std::prev(prior_field)->time >= cue.time)
        --prior_field;
      const auto prior_stage =
          song.fields.find(prior_field == timeline.fields.begin()
                               ? 1
                               : std::prev(prior_field)->index);
      if (prior_stage != song.fields.end() && !prior_stage->second.empty() &&
          !stage_name->second.empty()) {
        entry.stage_changed = prior_stage->second != stage_name->second;
        // 此处只判断显示能否连续。实际衔接还需要后续 ConsumeHair 命中。
        entry.same_view =
            !entry.stage_changed && entry.continuing &&
            VisibleAt(timeline, performer, cue.time) &&
            VisibleAt(timeline, performer, cue.time - 1. / kStepsPerSecond);
      }
    }
  }
}

bool Physics::Impl::HasRealtimeHair() const {
  return std::any_of(chains.begin(), chains.end(), [&](const Chain& c) {
    return objects[c.source].clips.empty();
  });
}

// 4C6927 已为本演员的每条实时链生成快照时，避免同键重复预演。
// 表中没有舞台、演员槽号或歌曲绝对时刻。OPD 物件不依赖这些实时数据。
bool Physics::Impl::HasPreparedHair(physics_detail::OsageKey key) const {
  for (const auto& layer : levels)
    for (int i : layer) {
      const auto& c = chains[i];
      if (objects[c.source].clips.empty() && !prepared_hair[i].Contains(key))
        return false;
    }
  return true;
}

// 480EF0 只保存自由点。预演和播放共用链拓扑，换装时由 Reset 清除整棵树。
void Physics::Impl::SavePreparedHair(physics_detail::OsageKey key) {
  for (const auto& layer : levels)
    for (int i : layer) {
      const auto& c = chains[i];
      if (c.recorded || !current.has_local[i])
        continue;
      prepared_hair[i].Save(
          key, std::span(current.local).subspan(c.first, c.nodes.size()));
    }
}

// 509EB0 带键查询与 509DE0 无键换位独立分派。未命中不撤销同一轮的旧请求。
void Physics::Impl::RequestHair(std::optional<physics_detail::OsageKey> key) {
  for (const auto& group : levels)
    for (int i : group) {
      const auto& c = chains[i];
      if (!objects[c.source].clips.empty())
        continue;
      if (key)
        prepared_hair[i].Request(*key, c.nodes.size());
      else
        prepared_hair[i].Request();
    }
}

// 每轮只覆盖命中链的局部副本。未命中链仍用原副本。世界坐标由 Transport
// 在上游挂点准备好后恢复，避免把父骨的旧世界变换写进子链。
bool Physics::Impl::ConsumeHair() {
  using Result = physics_detail::OsageSnapshots::Result;
  bool any = false;
  for (const auto& group : levels)
    for (int i : group) {
      const auto& c = chains[i];
      auto& snapshots = prepared_hair[i];
      const auto result = snapshots.Consume(
          std::span(current.local).subspan(c.first, c.nodes.size()));
      snapshots.Finish();
      if (result == Result::kSnapshot) {
        any = true;
        current.snapshot = true;
        current.has_local[i] = 1;
        restored_chains[i] = 1;
      }
    }
  return any;
}

// 250B3E 查询 SET_PLAYDATA 算出的起帧，18961096 则使用事件自身的整数帧。
// 同一物理步先处理动作入口，再处理到期的回调，全部请求结束后仅消费一次。
void Physics::Impl::PrepareHairEntry(const Frame& input, float scale, bool slow,
                                     const Mat& previous_head) {
  if (input.layers.empty() || levels.empty())
    return;
  const auto& layer = input.layers.front();
  // 呈现间隔可能跨过一个或多个脚本整帧。时间轴传入最后一次实际经过的
  // SET_MOTION，未经过时 entry_tick 为 -1，不能每次以当前动作名重新恢复。
  const int tick = runtime_step ? entry_tick : current.tick;
  const auto entry = hair_entries.find(tick);
  const bool script = input.layers.size() == 1 && entry != hair_entries.end() &&
                      entry->second.frame == layer.skin_frame;
  // SET_MOTION 同名重申仍然查询。只有缺少装配期采样器时才在此补做固定帧。
  // 这类独立姿态没有候选舞台，未经 osage_init 确认时不以舞台变化强制静止松弛。
  const bool continued =
      script && entry->second.continuing &&
      (!entry->second.stage_changed || (!precomputed && !entry->second.listed));
  const bool moved = HairRebased();
  if (!script && !slow && !moved && hair_events.empty())
    return;
  if (!HasRealtimeHair())
    return;

  if (moved)
    RequestHair(std::nullopt);
  bool requested = moved;
  auto prepare = [&](int frame, int iterations, bool generate) {
    if (layer.motion_id < 0 || frame < 0)
      return;
    const auto key =
        physics_detail::MakeOsageKey(layer.motion_id, float(frame));
    if (!key)
      return;
    if (!precomputed && generate && (!active || !active->motion.Sequential()) &&
        !HasPreparedHair(*key)) {
      const int count = active ? active->motion.PreparationIterations() : -1;
      WarmHair(input, frame,
               physics_detail::WarmupIterations(count, iterations));
      SavePreparedHair(*key);
    }
    RequestHair(*key);
    requested = true;
  };
  if (script || slow) {
    const bool allow_zero = !active || !active->motion.SuppressDefaultZero();
    const bool ready =
        slow || (scale == 1 && script && !continued &&
                 !current.external.gravity_override.current.active);
    prepare(layer.skin_frame, -1,
            ready && (layer.skin_frame != 0 || allow_zero ||
                      (script && entry->second.listed)));
  }
  for (const auto& event : hair_events) {
    if (event.frame < layer.skin_frame)
      continue;
    // 独立 0x41 使用事件自身的整数帧，查不到时仍保留前一次已挂起的快照。
    prepare(event.frame, event.iterations,
            !(continued && event.frame == layer.skin_frame));
  }
  // 持续高速移动的载体已在 UpdateCarrier 抵消平移，不能再次当作瞬移。
  const bool nearby = Length2(carrier_change.offset) > 0.f ||
                      NearbyPose(current.carrier, previous_head);
  if (requested)
    current.relocated_hair = false;
  if (!ConsumeHair()) {
    // 无键命中仍要从本链局部副本重建。此时保留换位前冻结的子链参考。
    if (requested) {
      carrier_change.head_cut = true;
      if (runtime_step || !nearby)
        current.hair_blend = {};
    }
    return;
  }
  // 快照完整进入求解器。显示方向只用于绘制，不改预演值和速度。
  // 场次可以复用舞台名称和动作编号。整步入口中头、腰都已离开原位置时，
  // 动作编号相同也不允许把上一镜头的方向叠到新快照上。
  const bool same_view = script && entry->second.same_view && nearby;
  if (runtime_step) {
    // 实测写骨紧跟恢复后的粒子。额外方向插值会把旧姿态带入下一次碰撞。
    current.hair_blend = {};
  } else {
    const bool bridge =
        scale > 0 && script && entry->second.continuing &&
        (same_view ||
         std::abs(entry->second.time * kStepsPerSecond - tick) > .001 ||
         (nearby && continued &&
          (moved || entry->second.listed ||
           Length2(carrier_change.offset) > 0)));
    if (!slow && bridge)
      HoldHairDirections(previous_head);
    if (slow || bridge) {
      const auto next =
          std::upper_bound(motion_starts.begin(), motion_starts.end(), tick);
      const int end =
          (slow && moved) || next == motion_starts.end() ? -1 : *next;
      current.hair_blend.Begin(tick, end);
    } else {
      current.hair_blend = {};
    }
  }
  // 同场只重申播放位置时，过长的显示衔接会把旧方向拖进下一段舞步。
  // 这里用 DSC 默认动作过渡时长作为显示上限。它不参与物理步或快照积分。
  if (!runtime_step && same_view && !entry->second.listed && !slow && !moved &&
      Length2(carrier_change.offset) == 0.f) {
    constexpr float kPoseBlendSeconds = .2f;
    auto& duration = current.hair_blend.duration;
    duration = std::min(duration, kPoseBlendSeconds * kStepsPerSecond);
  }
  // 仅在所有实时发链均从本次装配快照起步时，才可放弃旧姿态补偿。
  // 部分命中、跨半步插值和预录曲线都不能替代这项检查。
  if (!nearby && current.hair_blend.local.empty()) {
    current.relocated_hair = true;
    for (const auto& group : hair_levels)
      for (int index : group)
        if (!restored_chains[index] &&
            objects[chains[index].source].clips.empty())
          current.relocated_hair = false;
  }
  restore_anchors.clear();
  carrier_change.head_cut = true;
}
}  // namespace anydiva::rig
