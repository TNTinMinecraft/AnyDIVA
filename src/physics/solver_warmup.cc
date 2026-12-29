#include <algorithm>
#include <cstddef>
#include <iterator>

#include "physics/osage_pose.h"
#include "physics/osage_scale.h"
#include "physics/solver_force.h"
#include "physics/solver_internal.h"

namespace anydiva::rig {
using namespace solver;

// 槽 9 只摆一次姿态，不推进时间。source 为 -1 时准备全部实时装备。
// 按挂接层级处理，使子链读取本次摆出的父骨，OPD 仍由正常播放路径采样。
void Physics::Impl::SeedHair(const Frame& input, int source) {
  current.parent_height = physics_detail::UniformHeight(input.model);
  for (const auto& group : levels) {
    for (int i : group) {
      auto& c = chains[i];
      if (source >= 0 && c.source != static_cast<std::size_t>(source))
        continue;
      c.recorded = !objects[c.source].clips.empty();
      if (c.recorded)
        continue;
      current.parents[i] = ParentFrame(c, input);
      SeedHairPose(c, current.parents[i], stage, current.particles, scratch);
      // 角缓存与摆姿共用槽位。零轮也写 Y/Z，不覆盖原有局部点、速度、X 角或段长。
      for (int k = c.first; k < c.first + int(c.nodes.size()); ++k) {
        auto& angles = current.local[k].angles;
        angles.y = scratch[k].local_angles.y;
        angles.z = scratch[k].local_angles.z;
        scratch[k].local_angles.x = angles.x;
      }
    }
  }
}

// 590E50 每轮重新求重力、刚度和阻尼。只禁用舞台风，保留已经分发的动作力。
// round 从零开始，分阶段链走角色时钟，只有槽 10 使用逐轮减半的独立步长。
void Physics::Impl::WarmHairRound(const Frame& input, int round, int source) {
  Frame frozen = input;
  frozen.wind = {};
  const float rate = input.layers.empty() ? 1.f : input.layers.front().rate;
  SolveChains(frozen, {.scale = rate, .warm_round = round, .source = source});
}

// 4C68F0 在固定姿态下为每件装备单独预演。借用当前步的骨架和碰撞体，
// 动作事件按目标帧重新求值一次，预演结束时恢复播放时钟、舞台和换位标记。
void Physics::Impl::WarmHair(const Frame& input, double frame, int iterations,
                             std::optional<Stage*> base_stage) {
  const auto change = carrier_change;
  const auto live_forces = current.external;
  auto* live_stage = stage;
  carrier_change = {};
  current.external = {};

  // 50A4A0 首次摆姿在 4F 覆盖舞台之前。显式零轮仍然执行这次摆姿。
  stage = base_stage ? *base_stage : BaseStage();
  if (stage)
    stage->attached.Update(body_joints);
  SeedHair(input, -1);

  SelectBoundContacts(frame);
  if (active) {
    const auto selected = motion_stages.find(active->motion.CollisionAt(frame));
    if (selected != motion_stages.end()) {
      stage = selected->second;
      if (stage)
        stage->attached.Update(body_joints);
    }
    active->motion.Advance(
        current.external, frame, ForceSpaces(input), input.layers.front().rate,
        false, input.layers.front().frames, input.layers.front().edit_loop);
  }
  for (auto& c : chains)
    if (!c.recorded)
      DispatchChainForce(c, current.external);

  if (iterations > 0) {
    for (std::size_t source = 0; source < objects.size(); ++source) {
      if (!objects[source].clips.empty() ||
          std::none_of(chains.begin(), chains.end(),
                       [source](const Chain& c) { return c.source == source; }))
        continue;
      // 正轮数先再摆一次，随后完整跑完该对象，不能按轮交错不同对象。
      const int slot = static_cast<int>(source);
      SeedHair(input, slot);
      for (int round = 0; round < iterations; ++round)
        WarmHairRound(input, round, slot);
    }
    CaptureHair(1.f);
  }
  stage = live_stage;
  SelectBoundContacts(input.layers.empty() ? -1. : input.layers.front().frame);
  carrier_change = change;
  current.external = live_forces;
  for (auto& c : chains)
    if (!c.recorded)
      DispatchChainForce(c, current.external);
}
}  // namespace anydiva::rig
