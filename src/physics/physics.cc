#include <algorithm>
#include <iterator>

#include "debug/rig_debug.h"
#include "physics/solver_force.h"
#include "physics/solver_internal.h"
#include "resources/dsc.h"

namespace anydiva::rig {
using namespace solver;

namespace {
// 仅用于连续播放时的墙钟抖动保护。显式回跳由调用方清空状态，超过该
// 窗口的时间倒退仍必须走确定性的固定步重建。
constexpr double kRuntimeClockJitter = 1.e-3;

// 把 DSC 的歌曲时间投影到当前动作的局部帧。MOTHEAD 跟随和步长必须使用
// 相同的倍率与量化容差，否则慢放动作会把更早的覆盖排在 DSC 写入之后。
double CueFrame(const MotionLayer& layer, double tick, double seconds) {
  const double elapsed = tick - seconds * kStepsPerSecond;
  return layer.frame - elapsed * layer.rate + .001;
}
}  // namespace

// 资源重新装配时清空预演树。普通重播由 RestartPlayback 保留整套装备的快照。
void Physics::Impl::Reset() {
  saved.clear();
  precomputed = false;
  prepared_hair.clear();
  hair_events = {};
  sampled.skin.clear();
  sampled.joints.clear();
  ClearState();
}

// 重建粒子数组。回跳找不到较早检查点时也会调用，此处仍保留缓存。
void Physics::Impl::ClearState() {
  runtime_step = runtime_hidden = false;
  entry_tick = -1;
  runtime_seconds = previous_runtime_seconds = sample_seconds = -1.;
  restore_anchors.clear();
  prior_roots.clear();
  restore_points.clear();
  restore_ready.clear();
  prepared_hair.resize(chains.size());
  current = {};
  current.particles.resize(scratch.size());
  current.parents.resize(chains.size());
  current.local.resize(scratch.size());
  current.has_local.resize(chains.size());
  restored_chains.assign(chains.size(), 0);
  current.grids.resize(sheets.size());
  std::size_t size = sizeof(State) +
                     scratch.size() * (sizeof(Particle) + sizeof(Vec) +
                                       sizeof(physics_detail::OsageLocal)) +
                     chains.size() * (sizeof(Mat) + 1) +
                     objects.size() * sizeof(unsigned);
  for (std::size_t i = 0; i < sheets.size(); ++i) {
    auto n = sheets[i].points.size();
    current.grids[i].p.resize(n);
    current.grids[i].velocity.resize(n);
    size += sizeof(GridState) + n * 2 * sizeof(Vec);
    // 每列保存一个参考矩阵，自由点另存局部位置、局部速度与显示插值的前一条竖边。
    const auto columns = std::size_t(sheets[i].width);
    size += columns * sizeof(Mat) + (n - columns) * 3 * sizeof(Vec);
  }
  // 以 16 MiB 为粒子数据的估算预算，不含容器和分配器的开销。
  cache_limit = std::clamp<std::size_t>(
      (16u << 20) / std::max<std::size_t>(size, 1), 1, 256);
  carrier_change = {};
}

// 对应 4DD914 的六种空间。1 只取演出位置偏航，2..5 取真实骨架关节的世界矩阵。
// 无关节表的旧调用方才退回蒙皮矩阵。头部空间的绑定方向取 face_root。
OsageMotion::Spaces Physics::Impl::ForceSpaces(const Frame& input) {
  const Mat yaw = RotY(std::atan2(input.model[8], input.model[10]));
  return {Identity(),
          yaw,
          input.Joint("kl_mune_b_wj", Identity()),
          input.Joint("kl_kubi", Identity(), "n_kubi_wj_ex"),
          input.Joint("face_root", Identity(), "j_kao_wj"),
          input.Joint("kl_kosi_etc_wj", Mat{})};
}

// 同一分组只取一次外力。481FA0 的分组起点决定首次递乘次数，各链独立推进。
void Physics::Impl::Forces(const Frame& input) {
  // DSC 用歌曲时间，MOTHEAD 用片段局部帧。跨过隐藏区间时只读最后一次可见步之后的指令。
  OsageMotion::Follow baseline;
  float script_frame = -1.f;
  const auto end = follow_cues.upper_bound(ClockSeconds());
  if (end != follow_cues.begin()) {
    const auto& [time, values] = *std::prev(end);
    // 两条轨道以 60 Hz 对齐。DSC 的微秒量化可能将同一个键写在固定步之前不足千分之一帧。
    if (active)
      script_frame = float(CueFrame(input.layers.front(),
                                    ClockSeconds() * kStepsPerSecond, time));
    baseline.values[OsageMotion::Follow::kHair] = values[0];
    baseline.values[OsageMotion::Follow::kOuter] = values[1];
    if (current.last_visible < 0 ||
        time > (runtime_step
                    ? previous_runtime_seconds
                    : current.last_visible / double(kStepsPerSecond))) {
      current.follow.values[OsageMotion::Follow::kHair] = values[0];
      current.follow.values[OsageMotion::Follow::kOuter] = values[1];
    }
  }
  if (active) {
    const auto& layer = input.layers.front();
    const auto frame = layer.frame;
    // 508440 只覆盖当前脚本动作。显式重选同一 MOT 时也要丢弃旧实例的相位。
    const auto edge = std::upper_bound(edit_loop_edges.begin(),
                                       edit_loop_edges.end(), ClockSeconds());
    const double prior_time =
        runtime_step ? previous_runtime_seconds
                     : current.last_visible / double(kStepsPerSecond);
    if (edge != edit_loop_edges.begin() && *std::prev(edge) > prior_time)
      current.external = {};
    active->motion.UpdateFollow(current.follow, current.external, frame,
                                baseline, script_frame);
    // 4DD83D 的外力波形、过渡年龄按 M × 角色速率推进。
    // 槽 3/4 的混合强制、脚本校时、装备倍率都不能替代这一路时钟。
    const float age_delta = input.osage_clock.merged_ratio * layer.rate;
    // SET_MOTION 即使仍选原动作，也会重装外力轨道。先消费跟随与
    // 0x41 事件，再清理旧的过渡源，避免把前一个片段的世界力混入当前姿态。
    if (runtime_step && entry_tick >= 0)
      current.external = {};
    // 4448A1 的自然回绕经 4DD530 → 4EF780 只重建游标，保留已有的外力。
    // 一拍跨越整个周期时，局部帧也可能等于或大于上一次的帧。
    const bool wrapped =
        layer.edit_loop && layer.frames > 1 &&
        current.external.motion_id == layer.motion_id &&
        current.external.frame >= 0 &&
        (frame < current.external.frame || age_delta >= layer.frames - 1);
    active->motion.Advance(
        current.external, frame,
        active->motion.Count() ? ForceSpaces(input) : OsageMotion::Spaces{},
        age_delta, wrapped, layer.frames, layer.edit_loop);
  } else {
    current.follow = baseline;
    current.external = {};
  }
  for (auto& c : chains)
    DispatchChainForce(c, current.external);
}

// 按输入姿态重建碰撞骨世界矩阵。显示子帧与固定步分别传入各自的姿态。
void Physics::Impl::UpdateJoints(const Frame& input) {
  for (auto& [name, world] : body_joints) {
    Mat bind = Deformation(binds, name, Identity());
    world = input.Joint(name, bind);
  }
}

// 每个固定步独立刷新全部碰撞体，避免将显示帧的局部修正带入下一次积分。
void Physics::Impl::Colliders(const Frame& input) {
  UpdateJoints(input);
  for (auto& c : chains)
    c.settings.Update(body_joints);
  for (auto& sheet : sheets)
    sheet.settings.Update(body_joints);
}

// 主链直接取动画挂点。子链读取上一级刚解出的关节矩阵或其末端。
Mat Physics::Impl::ParentFrame(const Chain& chain, const Frame& input) const {
  if (chain.parent < 0)
    return input.Joint(chain.anchor, chain.reference, chain.fallback);
  const auto& p = scratch[chain.parent];
  // 480175、47DAC5 和 480DD7 都从父链末节的段首骨重新出发，使用独立的
  // 尾骨长度 S+50。碰撞能把父粒子推得更远，但不会拉长子链的挂点。
  return chain.end_parent ? Shifted(p.world, chain.ParentEndSpan(p.span))
                          : p.world;
}

// 4F63B0 按当前动作帧设置接触开关。该值随装备配置切换重算，
// 无需跨检查点保存。装备槽和外力组的有效性由 OsageGroups::Bind 统一校验。
void Physics::Impl::SelectBoundContacts(double frame) {
  for (auto& c : chains)
    c.skip_bound = active && active->motion.SkipBoundAt(frame, c.group.part);
}

// 仅播放路径按歌曲时间取场次。预演有独立的候选舞台，未配置碰撞时允许空指针。
Stage* Physics::Impl::BaseStage(double seconds) const {
  auto it = cues.upper_bound(seconds);
  return it == cues.begin() ? nullptr : std::prev(it)->second;
}

// 专用 0x4F 记录优先于普通舞台。挂接形状每次都要用本步的角色骨架更新。
void Physics::Impl::SelectStage(const Frame& input, Stage* base_stage) {
  stage = base_stage;
  if (active) {
    int id = active->motion.CollisionAt(input.layers.front().frame);
    auto selected = motion_stages.find(id);
    if (selected != motion_stages.end())
      stage = selected->second;
  }
  if (stage)
    stage->attached.Update(body_joints);
}

// 没有关节表时才用绑定矩阵逆推，不让身高和服装的绑定差影响切换判定。
Mat Physics::Impl::HeadFrame(const Frame& input) const {
  const Mat bind =
      Deformation(binds, "j_kao_wj", Translate({0, 1.389f, -.04f}));
  return input.Joint("j_kao_wj", bind);
}

// 这里只判定换位并补偿持续平移。子链须等本步的上游骨矩阵可用后，才可恢复局部状态。
void Physics::Impl::UpdateCarrier(const Frame& input, bool initial) {
  const Mat head = HeadFrame(input);
  const Vec center =
      Pos(input.Joint("n_hara_cp", Identity(), "kl_kosi_etc_wj"));
  const bool resumed = Resumed();
  const bool cut = AtBoundary();
  const bool head_jump =
      !input.layers.empty() && input.layers.front().head_jump;
  carrier_change = current.carrier.Advance(head, center, initial, resumed,
                                           kRootTurn, cut, head_jump);
  // 实机所有 OSG 都从上一拍的世界端点计算跟随。不能先叠加载体位移，
  // 再按挂点变化补偿一次。固定步重建仍需估算中间的载体变换。
  if (runtime_step)
    carrier_change.head_cut = resumed;
  const auto offset = carrier_change.offset;
  if (!runtime_step && Length2(offset) > 0) {
    for (std::size_t i = 0; i < chains.size(); ++i) {
      const auto& chain = chains[i];
      for (std::size_t k = 0; k < chain.nodes.size(); ++k)
        current.particles[chain.first + k].tip += offset;
      auto& parent = current.parents[i];
      Position(parent, Pos(parent) + offset);
    }
  }
  current.last_visible = current.tick;
}

// OPD 布片使用当前动作记录并清零速度。无完整轨迹时继续实时积分。
void Physics::Impl::IntegrateSheets(const Frame& input, bool initial,
                                    bool resumed, float scale) {
  // 597330 的 CLS 普通入口读取 G×M×actor_rate。OSG 分阶段入口只用 G，
  // 但布片没有对应的分阶段槽位，不能沿用未含 M 的 StepScale。这样在
  // 120 Hz 或音频墙钟有小幅波动时，每次调用只推进实际经过的时间。
  const float cloth_scale = input.ClothStep(scale);
  for (std::size_t i = 0; i < sheets.size(); ++i) {
    auto& recording = objects[sheets[i].source];
    if (!recording.clips.empty()) {
      auto& grid = current.grids[i];
      sheets[i].Replay(grid.p, input, recording);
      grid.InvalidateAnchors();
      std::fill(grid.velocity.begin(), grid.velocity.end(), Vec{});
      grid.carrier = input.Joint("kl_kosi_etc_wj", Identity());
      continue;
    }
    const auto& force = current.external.gravity_override.current;
    // 597450 按布片所属组写入跟随值。仅 OSG 另有资源 move_cancel 覆盖。
    const float follow = current.follow.values[sheets[i].follow_group];
    sheets[i].Step(current.grids[i], input, initial, resumed, stage,
                   cloth_scale, force.active ? force.force : -kUp * kGravity,
                   follow);
  }
}

// 0x4F10E0 与 0x2538E9 都调用 0x509F80。把最近的 DSC 写入折回主动作局部帧，
// 再与 MOTHEAD 0x42 排序。只缩放每步的预测位移和速度还原，动作、音频及 OPD 时钟不变。
float Physics::Impl::StepScale(const Frame& input) const {
  const auto end = step_cues.upper_bound(ClockSeconds());
  const bool scripted = end != step_cues.begin();
  const float fallback = scripted ? std::prev(end)->second : 1.f;
  if (!active || input.layers.empty())
    return fallback >= 0 && std::isfinite(fallback) ? fallback : 1.f;
  const auto& layer = input.layers.front();
  // DSC 以十万分之一秒量化。帧号对齐时视为同一固定步，避免回跳时出现一帧的优先级差异。
  const double script_frame =
      scripted ? CueFrame(layer, ClockSeconds() * kStepsPerSecond,
                          std::prev(end)->first)
               : -1.;
  return active->motion.StepAt(layer.frame, fallback, script_frame, layer.rate);
}

// 一次可见更新。入段判断在搬移挂点前完成，保留上一姿态的头部局部方向。
// 每 120 步尝试保存一次检查点。暂停时 advance 不进入此函数。
void Physics::Impl::Tick(const Frame& input) {
  current.snapshot = false;
  std::fill(restored_chains.begin(), restored_chains.end(), 0);
  Select(input.layers, true);
  Forces(input);
  Colliders(input);
  SelectStage(input, BaseStage());
  const bool initial = current.last_visible < 0;
  const bool resumed = !initial && Resumed();
  // 固定步首次可见时从整步开始，实时播放使用当步的动作倍率。
  const float scale = initial && !runtime_step ? 1.f : StepScale(input);
  const bool warm = !initial && BeginHairSegment(input, scale);
  const auto previous_head = current.carrier.head;
  UpdateCarrier(input, initial);
  GatherAnchors(input);
  if (!initial)
    PrepareHairEntry(input, scale, warm, previous_head);
  IntegrateChains(input, initial, scale);
  if (!initial)
    CaptureHair(input.HairStep(scale));
  IntegrateSheets(input, initial, resumed, scale);
  if (initial)
    RememberSpanStart();
  if (!runtime_step && current.tick % 120 == 0 && saved.size() < cache_limit)
    saved.try_emplace(current.tick, current);
}

// 保存显示插值的起点。首帧在松弛后记录，使前后两端一致。
void Physics::Impl::RememberSpanStart() {
  for (std::size_t i = 0; i < scratch.size(); ++i) {
    scratch[i].previous = current.particles[i].direction;
    scratch[i].prior_span = current.particles[i].span;
  }
}

// 只能恢复严格早于目标步的检查点，最后一步负责重建插值起点。
// 向前跳转时，已有状态比缓存新就从当前位置继续。
void Physics::Impl::RestoreBefore(int target) {
  auto saved_tick = saved.lower_bound(target);
  if (saved_tick != saved.begin() &&
      (--saved_tick)->first >= (target < current.tick ? 0 : current.tick + 1))
    current = saved_tick->second;
  else if (target < current.tick)
    ClearState();
}

// 向上取整到显示时刻的右端固定步并返回区间内插值权重。整步时权重为 1。
// history 以秒为单位补齐所有缺失步。隐藏期间只推进时间，不推进粒子。
float Physics::Impl::Advance(double seconds, const Frame& input,
                             const History& history) {
  double exact = std::max(0., seconds * kStepsPerSecond);
  // 动作轨判定此子帧位于离散换位之前。直接取左端整步，不能在旧场景里先
  // 插入新场景的重力、碰撞或 OPD 轨迹。若首次定位到此处，仍由 history 复算。
  // 无混合 SET_MOTION 在指令生效前仍属旧片段。即使 osage_init 没有
  // 同名条目，脚本也可预备快照，提前求右端整步会让新姿态漏到上一镜。
  auto entry = hair_entries.find(int(std::ceil(exact - 1.e-6)));
  // 纯衣料和预计算回放没有实时发链快照，仍按本身的挂点变化插值。
  // 右端尚未求解，此时无法用左端的旧动作键判定新快照是否命中。
  // 只有原版可确认的快照候选才延后右端固定步。实时链本身不构成
  // 触发条件，否则普通动作内采样会被无故保持一帧，造成发束和衣料错位。
  const bool before_entry =
      entry != hair_entries.end() && seconds < entry->second.time &&
      (entry->second.covered || entry->second.listed ||
       (entry->second.continuing && entry->second.same_view));
  const bool held =
      before_entry || (!input.layers.empty() && input.layers.front().held);
  int target =
      held ? int(std::floor(exact + 1.e-6)) : int(std::ceil(exact - 1.e-6));
  float fraction = float(std::clamp(1 + exact - target, 0., 1.));
  if (target == current.tick)
    return fraction;
  RestoreBefore(target);
  while (current.tick < target) {
    ++current.tick;
    carrier_change = {};
    if (current.tick == target)
      RememberSpanStart();
    if (history && std::abs(exact - current.tick) > 1.e-6) {
      sampled.model = Identity();
      sampled.wind = {};
      sampled.wind_scale = 1.f;
      sampled.layers.clear();
      if (!history(current.tick / double(kStepsPerSecond), sampled))
        continue;
      Tick({sampled.skin, sampled.model, sampled.wind * sampled.wind_scale,
            &sampled.joints, sampled.layers, {}, sampled.wind});
    } else
      Tick(input);
  }
  return fraction;
}

void Physics::SetRawOsage(bool enabled) {
  if (!impl_ || impl_->raw_osage == enabled)
    return;
  impl_->raw_osage = enabled;
  impl_->RestartPlayback();
}

Physics::Physics() = default;
Physics::~Physics() = default;
Physics::Physics(Physics&&) noexcept = default;
Physics& Physics::operator=(Physics&&) noexcept = default;

void Physics::Load(const Rom& rom, const std::vector<SkinSource>& objects) {
  auto next = std::make_unique<Impl>();
  next->Read(rom, objects);
  impl_ = std::move(next);
}

const ClothBinding* Physics::Cloth(std::string_view object,
                                   std::string_view mesh) const {
  if (!impl_)
    return nullptr;
  auto it = impl_->cloth.find(Lower(object) + "/" + Lower(mesh));
  return it == impl_->cloth.end() ? nullptr : &it->second;
}

void Physics::LoadStage(const Rom& rom, const Song& song,
                        const ChartTimeline& timeline, int performer,
                        const MotionPlayer* motion, const PoseBinder& bind) {
  if (!impl_)
    return;
  impl_->Reset();
  impl_->stage = nullptr;
  impl_->cues.clear();
  impl_->step_cues.clear();
  impl_->follow_cues.clear();
  for (const auto& cue : timeline.osage_follow)
    if (cue.slot == performer && std::isfinite(cue.time))
      impl_->follow_cues[cue.time] = {cue.hair, cue.outer};
  impl_->motion_boundaries = timeline.PoseBoundaries(performer);
  impl_->CollectTransitionEntries(song, timeline, performer);
  impl_->motion_starts.clear();
  for (const auto& cue : timeline.motions)
    if (cue.performer == performer && cue.time >= 0 && cue.time <= 36000)
      impl_->motion_starts.push_back(
          int(std::lround(cue.time * kStepsPerSecond)));
  std::sort(impl_->motion_starts.begin(), impl_->motion_starts.end());
  impl_->PrepareProfiles(
      OsageProfiles::Collect(song, timeline, performer, &rom));
  for (const auto& cue : timeline.osage_steps) {
    if (cue.slot != performer || !std::isfinite(cue.time))
      continue;
    // 同时刻保留最后一次写入，包括复位。StepAt 在与动作键仲裁后逐步取角色倍率。
    impl_->step_cues[cue.time] = cue.scale;
  }
  impl_->motion_stages.clear();
  impl_->stages.clear();
  Impl::StageFiles resolved;
  auto resolve = [&](const std::string& file) -> Stage* {
    if (file.empty())
      return nullptr;
    auto [it, added] = resolved.try_emplace(file, nullptr);
    if (added) {
      Stage stage;
      if (stage.Read(rom.Local("stage_param/" + file))) {
        impl_->RegisterShapes(stage.attached);
        auto saved = impl_->stages.emplace(file, std::move(stage)).first;
        it->second = &saved->second;
      }
    }
    return it->second;
  };
  // 15A659661 按舞台补齐整组地面，保留独立文件的静态和挂接对象。
  // 共享文件的其他舞台可能有不同台阶，动作键也不能继承舞台的地面。
  Impl::StageFiles by_stage;
  auto resolve_stage = [&](const std::string& name,
                           const std::string& file) -> Stage* {
    auto [it, added] = by_stage.try_emplace(name, nullptr);
    if (!added)
      return it->second;
    it->second = resolve(file);
    if (it->second && it->second->has_ring)
      return it->second;
    if (const auto* record = rom.FindStage(name)) {
      const auto& ring = record->ring;
      auto& base = impl_->stages["stage_data:" + name];
      if (it->second)
        base = *it->second;
      base.x = ring.x;
      base.z = ring.z;
      base.width = ring.width;
      base.height = ring.height;
      base.inside = ring.inside;
      base.outside = ring.outside;
      base.has_ring = true;
      it->second = &base;
    }
    return it->second;
  };
  auto field_stage = [&](int field) -> Stage* {
    const auto name = song.fields.find(field);
    return name == song.fields.end()
               ? nullptr
               : resolve_stage(name->second, song.CollisionFile(field, -1));
  };
  impl_->cues[-1.e10] = field_stage(1);
  for (const auto& cue : timeline.fields)
    impl_->cues[cue.time] = field_stage(cue.index);
  for (const auto& [slot, id] : song.collision_ids)
    if (auto* stage = resolve(song.CollisionFile(-1, id)))
      impl_->motion_stages[id] = stage;
  if (motion) {
    for (const auto& [index, item] : song.osage_init)
      if (!item.stage.empty())
        resolve_stage(item.stage, song.StageCollisionFile(item.stage));
    impl_->PrepareHair(rom, song, timeline, performer, *motion, by_stage, bind);
  }
}

void Physics::Reset() {
  if (impl_)
    impl_->RestartPlayback();
}

std::size_t Physics::ChainCount() const {
  return impl_ ? impl_->chains.size() : 0;
}

std::size_t Physics::SheetCount() const {
  return impl_ ? impl_->sheets.size() : 0;
}

std::size_t Physics::NodeCount() const {
  return impl_ ? impl_->scratch.size() : 0;
}

std::size_t Physics::RecordedCount() const {
  return impl_ ? impl_->recorded : 0;
}

void Physics::Inspect(const PhysicsFrame& pose, PhysicsReport& out) const {
  out.links.clear();
  out.strands.clear();
  out.points.clear();
  out.sheets.clear();
  out.bodies.clear();
  out.tick = -1;
  out.skin_frame = -1;
  out.skin_overrides = 0;
  out.checkpoints = out.recorded = out.contacts = 0;
  if (!impl_ || impl_->current.last_visible < 0)
    return;
  const auto& sim = *impl_;
  out.tick = sim.current.last_visible;
  out.checkpoints = int(sim.saved.size());
  out.recorded = int(sim.recorded);
  if (sim.active_start && !pose.layers.empty()) {
    out.skin_frame = sim.current.profile_frame;
    out.skin_overrides = sim.active_start->Count();
  }
  // 多条链共享碰撞体，调试视图使用当前显示帧关节重新定位，避免与子帧角色错位。
  Frame input{pose.skin, pose.model, pose.wind * pose.wind_scale, &pose.joints,
              pose.layers, {}, pose.wind};
  PhysicsPose joints;
  joints.reserve(sim.body_joints.size());
  for (const auto& [name, _] : sim.body_joints)
    joints.emplace(name,
                   input.Joint(name, Deformation(sim.binds, name, Identity())));
  auto body = [&](const Collider& c) {
    Vec b = c.type == 1 ? c.a : c.b;
    for (const auto& s : out.bodies)
      if (s.type == c.type && s.radius == c.radius &&
          Length2(c.a - s.a) < 1.e-12f && Length2(b - s.b) < 1.e-12f)
        return;
    out.bodies.push_back({c.a, b, c.radius, c.type, false});
  };
  for (const auto& c : sim.chains) {
    bool recorded = !sim.objects[c.source].clips.empty();
    auto& strand = out.strands.emplace_back(
        PhysicsReport::Strand{c.external, int(out.links.size()),
                              int(c.nodes.size()), 0, c.head, recorded});
    for (int i = 0; i < strand.count; ++i) {
      const auto& s = sim.scratch[c.first + i];
      bool hit = !recorded && s.hit;
      out.links.push_back({Pos(s.world), Pos(Shifted(s.world, s.span)), hit});
      if (hit)
        ++strand.contacts;
    }
    out.contacts += strand.contacts;
    c.settings.VisitShapes(joints, body);
  }
  for (const auto& grid : sim.sheets) {
    int start = int(out.points.size()), width = grid.width;
    float peak = 0;
    // Grid::draw 保留模型空间的最终布点，包含子帧插值或 OPD 回放的结果。
    for (int i = 0; i < int(grid.drawn.size()); ++i) {
      out.points.push_back(TransformPoint(pose.model, grid.drawn[i]));
      if (i >= width) {
        float span = Length(grid.drawn[i] - grid.drawn[i - width]);
        peak = std::max(peak, std::abs(span - grid.points[i].length));
      }
    }
    out.sheets.push_back({grid.name, start, width,
                          int(grid.drawn.size()) / width, grid.seam,
                          !sim.objects[grid.source].clips.empty(), peak});
    grid.settings.VisitShapes(joints, body);
  }
  if (sim.stage) {
    auto stage = [&](const Collider& c) {
      out.bodies.push_back({c.a, c.b, c.radius, c.type, true});
    };
    sim.stage->attached.VisitShapes(joints, stage);
    for (const auto& solid : sim.stage->solids)
      stage(solid);
  }
}

// 按每条链的真实碰撞表复核最终显示端点。普通调试视图会合并同名形状，不能用来计算穿入。
// 诊断只读，不调用 push，也不会修改下一步的速度、碰撞状态或回跳检查点。
void Physics::InspectHair(HairReport& report) const {
  report.links.clear();
  report.tick = -1;
  report.remapped = false;
  report.snapshot = false;
  if (!impl_ || impl_->current.last_visible < 0)
    return;
  const auto& sim = *impl_;
  report.tick = sim.current.last_visible;
  report.remapped = sim.HairRebased();
  report.snapshot = sim.current.snapshot;
  for (const auto& c : sim.chains) {
    if (!c.head || !sim.objects[c.source].clips.empty())
      continue;
    const int count = static_cast<int>(c.nodes.size());
    for (int i = 0; i < count; ++i) {
      const auto& s = sim.scratch[c.first + i];
      const auto& p = sim.current.particles[c.first + i];
      const Vec end = Pos(Shifted(s.world, s.span));
      const float r = c.nodes[i].radius;
      const Collider* hit = nullptr;
      const float body = Length(DeepestContact(c.settings, end, r, &hit));
      const int index = hit ? int(hit - c.settings.shapes.data()) : -1;
      float stage2 = 0;
      int type = 0;
      auto check_stage = [&](const Collider& shape) {
        Vec delta;
        if (shape.Correction(end, r, delta) && Length2(delta) > stage2) {
          stage2 = Length2(delta);
          type = shape.type;
        }
      };
      if (sim.stage) {
        for (const auto& shape : sim.stage->solids)
          check_stage(shape);
        for (const auto& shape : sim.stage->attached.shapes)
          check_stage(shape);
      }
      report.links.push_back({c.external, i, count, end, Axis(s.world),
                              s.previous, body, std::sqrt(stage2),
                              Length(p.velocity), index, type, r});
    }
  }
}

void Physics::Sample(double seconds, PhysicsPose& skin, const Mat& model,
                     Vec wind, const History& history,
                     const PhysicsPose* joints,
                     std::span<const MotionLayer> layers, float merged_ratio,
                     float wind_scale) {
  if (!impl_ || (impl_->chains.empty() && impl_->sheets.empty()))
    return;
  if (!std::isfinite(seconds) || seconds > 86400)
    throw std::invalid_argument("Invalid physics time");
  // Physics 也被离线检查和监视器直接调用，不能只依赖 ActorRig 的外层
  // 容差。保留实时状态并钳回上一采样点，避免同一画面内先清空衣料、
  // 下一画面又重新初始化而产生可见抖动。较大的回跳仍按固定步重演。
  if (impl_->runtime_step && seconds < impl_->sample_seconds &&
      impl_->sample_seconds - seconds <= kRuntimeClockJitter)
    seconds = impl_->sample_seconds;
  Frame input{skin, model, wind * wind_scale, joints, layers, {}, wind};
  float t = 1.f;
  // 暂停时换装、同帧多次取景只重建蒙皮，不重复推进或回退保留槽的发链。
  const bool redraw = impl_->runtime_step && seconds == impl_->sample_seconds;
  const bool advance = !redraw && merged_ratio > 0 &&
                       std::isfinite(merged_ratio) && CanAdvanceRuntime(seconds);
  if (advance) {
    input.osage_clock.merged_ratio = merged_ratio;
    impl_->AdvanceRuntime(seconds, input);
  } else if (!redraw) {
    // 离线定位和回跳只能使用确定性的固定步历史，不可从某台机器的显示间隔续算。
    if (impl_->runtime_step)
      impl_->ClearState();
    t = impl_->Advance(seconds, input, history);
  }
  impl_->sample_seconds = seconds;
  if (impl_->current.last_visible < 0)
    return;
  // 只有本次调用的实时 Tick 使用了同一个 input，已完成选轨、关节和碰撞体变换。
  if (!advance)
    impl_->PrepareDisplay(input);
  impl_->Draw(input, skin, t);
}
}  // namespace anydiva::rig
