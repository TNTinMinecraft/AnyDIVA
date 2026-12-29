#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <span>
#include <vector>

#include "physics/osage_sequence.h"
#include "physics/solver_force.h"
#include "physics/solver_internal.h"
#include "resources/dsc.h"

namespace anydiva::rig {
using namespace solver;

// 同一套装从头播放时只清实时状态。换演员、换舞台和换装由 Reset 清除动作快照。
void Physics::Impl::RestartPlayback() {
  if (!precomputed) {
    Reset();
    return;
  }
  saved.clear();
  hair_events = {};
  sampled = {};
  ClearState();
  Activate(nullptr, -1);
  InstallBindings();
  for (auto& obj : objects)
    obj.clips.clear();
  stage = nullptr;
}

// 4C7440 的准备上下文只在装配时存活。不能让运行中的动画播放器为准备帧
// 改换动作，也不能按歌曲秒数跨过角色隐藏区时丢掉动作局部帧。
struct Physics::Impl::Preparation {
  struct Target {
    double seconds;
    int stage_id = -1;
    solver::Stage* stage =
        nullptr;  // 由 Impl::stages 持有，空值表示无场景碰撞。
  };

  struct Group {
    MotionLayer layer;
    std::map<int, Target> targets;
  };

  Impl& sim;
  const MotionPlayer& motion;
  std::array<std::string, 201> names;
  std::array<Mat, 201> joints;
  std::array<Mat, 201> inverse;
  PhysicsFrame pose;
  std::set<int> seen;
  const StageFiles& by_stage;
  const PoseBinder& bind_pose;

  // 关节名和逆绑定矩阵在所有候选间复用。部分辅助挂点只能通过 skin 回退查询，
  // 所以预演与播放必须同时提供绝对关节和去除绑定姿态后的变换。
  Preparation(Impl& solver, const MotionPlayer& player,
              const StageFiles& loaded, const PoseBinder& binder)
      : sim(solver), motion(player), by_stage(loaded), bind_pose(binder) {
    if (!bind_pose) {
      for (std::size_t i = 0; i < names.size(); ++i) {
        names[i] = Lower(motion.Name(static_cast<int>(i)));
        inverse[i] = Inverse(motion.rest[i]);
      }
    }
    pose.joints.reserve(names.size());
    pose.skin.reserve(names.size());
  }

  // 秒数决定角色放置和身高。碰撞舞台由准备目标指定，不改变姿态取样时间。
  bool Sample(int frame, Target target, bool bind) {
    const double seconds = target.seconds;
    auto& layer = pose.layers.front();
    if (!motion.SamplePhysicsClip(layer.motion_id, frame, seconds, joints,
                                  pose.model))
      return false;
    layer.frame = frame;
    // 裙摆等挂在 EXP 辅助骨上。预演直接借用装备的绑定逻辑，禁止把
    // 回退腰骨上的局部坐标当作真实挂点坐标保存。
    if (bind_pose) {
      bind_pose(joints, pose);
    } else {
      for (std::size_t i = 0; i < joints.size(); ++i) {
        pose.joints[names[i]] = joints[i];
        pose.skin[names[i]] = Mul(joints[i], inverse[i]);
      }
    }
    sim.current.tick =
        static_cast<int>(std::ceil(seconds * kStepsPerSecond - 1.e-6));
    if (bind) {
      layer.skin_frame = frame;
      auto& preset = sim.GetPreset(layer);
      sim.BindProfile(preset, frame);
      sim.InstallBindings();
      sim.Select(pose.layers);
    }
    const auto input = Input();
    sim.Colliders(input);
    // 初次摆姿先收普通舞台，之后才安装专用 0x4F 事件。
    if (bind) {
      sim.stage = target.stage;
      if (sim.stage)
        sim.stage->attached.Update(sim.body_joints);
    } else {
      sim.SelectStage(input, target.stage);
    }
    return true;
  }

  // 视图只在下一次采样前使用。固定帧没有舞台风，运动层由本上下文独占。
  Frame Input() const {
    return {pose.skin, pose.model, {}, &pose.joints, pose.layers};
  }

  // 单链保存只接收有效键。连续模式的末帧别名与零帧各有一份独立快照。
  void Save(int frame) {
    if (const auto key = physics_detail::MakeOsageKey(
            pose.layers.front().motion_id, static_cast<float>(frame)))
      sim.SavePreparedHair(*key);
  }

  // 已处理帧的优先级按调用顺序决定，先 osage_init，再脚本、默认零帧和 0x41。
  void Fixed(int frame, Target target, int override_count = -1) {
    if (frame < 0 || seen.contains(frame) || !Sample(frame, target, true))
      return;
    seen.insert(frame);
    const int count = physics_detail::WarmupIterations(
        sim.active->motion.PreparationIterations(), override_count);
    sim.WarmHair(Input(), frame, count, target.stage);
    Save(frame);
  }

  // 4F5CF0 每个局部帧只求一次外力。自然回绕重新定位事件游标，保留过渡时钟。
  void AdvanceForces(int frame, bool wrapped) {
    sim.active->motion.Advance(sim.current.external, frame,
                               sim.ForceSpaces(Input()), 1.f, wrapped,
                               pose.layers.front().frames);
    // 4F5D50 重建事件游标，未到新键的组保留上一次 0x4A 写入值。
    for (auto& chain : sim.chains) {
      if (!sim.objects[chain.source].clips.empty())
        continue;
      chain.skip_bound = sim.active->motion.SkipBoundAt(frame, chain.group.part,
                                                        chain.skip_bound);
      DispatchChainForce(chain, sim.current.external);
    }
  }

  // 4C6AE0 在首目标前摆姿一次，此后逐帧推进。保存时不再重复摆姿或静止松弛。
  void Sequence(std::span<const int> targets, Target target) {
    const auto& layer = pose.layers.front();
    physics_detail::SequencePlan plan(
        layer.frames, sim.active->motion.PreparationIterations(), targets,
        seen);
    if (plan.Empty() || !Sample(plan.Previous(), target, true))
      return;
    sim.SeedHair(Input(), -1);
    sim.active->motion.PrimeSequence(sim.current.external, plan.Previous());
    int frame;
    bool wrapped, save, alias;
    while (plan.Next(frame, wrapped, save, alias)) {
      if (!Sample(frame, target, false))
        return;
      AdvanceForces(frame, wrapped);
      sim.SolveChains(Input(), {.sequence = true});
      if (save) {
        sim.CaptureHair(1.f);
        if (alias)
          Save(layer.frames - 1);
        Save(frame);
      }
    }
  }

  // 显式初值的舞台独立于同帧脚本场次。找不到配置时保留无碰撞状态。
  void Run(const Song& song, const Group& group) {
    const auto& [layer, targets] = group;
    seen.clear();
    pose.layers.assign(1, layer);
    sim.current.external = {};
    sim.current.follow = {};
    sim.Select(pose.layers);
    const auto& head = sim.active->motion;
    if (!sim.HasRealtimeHair())
      return;
    const auto start = targets.begin()->second;
    const Target fallback{start.seconds};
    for (const auto& [index, item] : song.osage_init) {
      if (item.frame < 0 || Lower(item.motion) != Lower(layer.name) ||
          seen.contains(item.frame))
        continue;
      const auto it = targets.find(item.frame);
      Target target = it == targets.end() ? fallback : it->second;
      const auto stage = by_stage.find(item.stage);
      target.stage = stage == by_stage.end() ? nullptr : stage->second;
      if (head.Sequential())
        Sequence(std::span(&item.frame, 1), target);
      else
        Fixed(item.frame, target);
    }
    if (head.Sequential()) {
      std::vector<int> frames;
      for (const auto& [frame, target] : targets)
        frames.push_back(frame);
      Sequence(frames, start);
      return;
    }
    for (const auto& [frame, target] : targets)
      if (frame != 0 || !head.SuppressDefaultZero())
        Fixed(frame, target);
    if (!head.SuppressDefaultZero())
      Fixed(0, fallback);
    for (const auto& event : head.Preparations())
      Fixed(event.frame, fallback, event.iterations);
  }
};

// 这些快照属于演员及当前装备。动作号相同的候选按原始帧号分组，不能按
// 是否重申同一动作来推测预演模式。脚本没有可用目标时保留实时入口的回退。
void Physics::Impl::PrepareHair(const Rom& rom, const Song& song,
                                const ChartTimeline& timeline, int performer,
                                const MotionPlayer& motion,
                                const StageFiles& by_stage,
                                const PoseBinder& bind) {
  if (levels.empty())
    return;
  std::map<int, Preparation::Group> groups;
  // 257730 收集 SET_MOTION，前奏相对 MUSIC_PLAY 可以是负数。
  // EDIT_MOTION 没有 SET_PLAYDATA 查找键，不按它的显示帧补造预演目标。
  for (const auto& cue : timeline.motions) {
    if (cue.performer != performer || !std::isfinite(cue.time) ||
        std::abs(cue.time) > 36000 || cue.lookup_frame < 0 ||
        (timeline.end_time > 0 && cue.time > timeline.end_time))
      continue;
    const auto layer = motion.PhysicsLayer(cue.index);
    if (layer.motion_id < 0 || layer.frames < 1)
      continue;
    auto& group = groups[layer.motion_id];
    group.layer = layer;
    const auto it = std::upper_bound(
        timeline.fields.begin(), timeline.fields.end(), cue.time,
        [](double time, const FieldCue& f) { return time < f.time; });
    const int field = it == timeline.fields.begin() ? 1 : std::prev(it)->index;
    // 4C79B0 同一动作帧重复出现时，以 stage_data 的较大行号为准。
    // DSC 场次只用于找到舞台，场次编号与舞台编号不能互换。
    Preparation::Target target{cue.time};
    const auto name = song.fields.find(field);
    if (name != song.fields.end()) {
      if (const auto* record = rom.FindStage(name->second))
        target.stage_id = record->row_index;
      const auto stage = by_stage.find(name->second);
      if (stage != by_stage.end())
        target.stage = stage->second;
    }
    auto [slot, added] = group.targets.try_emplace(cue.lookup_frame, target);
    if (!added && slot->second.stage_id < target.stage_id)
      slot->second = target;
  }
  if (groups.empty())
    return;
  Preparation preparation(*this, motion, by_stage, bind);
  for (const auto& [id, group] : groups)
    preparation.Run(song, group);
  precomputed = true;
  RestartPlayback();
}
}  // namespace anydiva::rig
