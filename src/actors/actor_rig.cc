#include "actors/actor_rig.h"

#include <cmath>

#include "actors/costume.h"
#include "actors/model.h"
#include "debug/rig_debug.h"
#include "physics/wind.h"
#include "resources/dsc.h"

namespace anydiva {
using namespace rig;

ActorRig::ActorRig(int slot, const std::string& outfit, ModelLoader& loader,
                   std::vector<Part>& parts, const Rom& rom, const Song& song,
                   const ChartTimeline& timeline, const WindTrack& wind)
    : slot_(slot),
      timeline_(timeline),
      wind_(wind),
      motion_(rom, song, timeline, slot, outfit) {
  // ROM 骨名仅对 ASCII 代号忽略大小写。完整骨架编号与每件网格的调色板槽号不同。
  for (std::size_t i = 0; i < keys_.size(); ++i) {
    keys_[i] = motion_.Name(int(i));
    for (char& c : keys_[i])
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    inverse_bind_[i] = Inverse(motion_.rest[i]);
  }
  const Costume look = ResolveCostume(rom, outfit);
  face_depth_ = look.face_depth;
  parts = loader.Outfit(look, motion_, physics_, &garments_,
                        timeline.EditBlushParts(slot));
  // 重复关节使用服装中第一份有效逆绑定，模型未引用的节点保留动作的静止逆矩阵。
  std::array<bool, 201> assigned{};
  for (const auto& part : parts) {
    for (const auto& bone : part.bones) {
      if (bone.id < 0 || assigned.at(bone.id))
        continue;
      assigned[bone.id] = true;
      inverse_bind_[bone.id] = bone.inverse_bind;
    }
  }
  physics_.LoadStage(rom, song, timeline, slot, &motion_,
                     [this](const auto& joints, PhysicsFrame& frame) {
                       BindPose(joints, frame);
                     });
}

bool ActorRig::Evaluate(double seconds, PhysicsFrame& frame, float merged_ratio,
                        const EditCameraClock* camera_clock) {
  if (!motion_.Sample(seconds, merged_ratio, camera_clock))
    return false;
  frame.layers = motion_.layers;
  frame.model = motion_.MotionModel();
  frame.wind = wind_.Sample(timeline_, seconds);
  frame.wind_scale = timeline_.WindScale(slot_, seconds);
  BindPose(motion_.world, frame);
  return true;
}

void ActorRig::BindPose(const std::array<Mat, 201>& joints,
                        PhysicsFrame& frame) {
  for (std::size_t i = 0; i < keys_.size(); ++i) {
    frame.joints[keys_[i]] = joints[i];
    frame.skin[keys_[i]] = Mul(joints[i], inverse_bind_[i]);
  }
  garments_.Sample(joints, frame);
}

bool ActorRig::Sample(double seconds, float merged_ratio,
                      const EditCameraClock* camera_clock) {
  // 暂停换装或监视器同帧取景时，复用整套实时姿态。音频墙钟可能在
  // 相邻呈现之间回退几个微秒，这也必须复用上一份姿态，否则会在实时
  // 与固定步之间来回切换，表现为摄像机、头发和衣料同时抖动。
  // 音频游标和渲染线程使用不同的采样边界，偶尔会出现亚毫秒级回退。
  // 这是同一呈现帧的时钟抖动，不应把实时物理切回固定步。显式定位会
  // 先调用 ResetPhysics，因此不会被这个保护吞掉。
  // 音频游标偶尔会跨过一整个呈现周期后回退。显式定位会由 Actors::ResetPhysics
  // 先清掉 runtime_sample_，因此这里可以安全地保留短时钟回退的上一姿态。
  // 这样不会把布料和发链从实时状态切回固定步，也不会吞掉真正的用户定位。
  constexpr double kRuntimeClockJitter = 1.0 / 30.0;
  // 只吞掉同一呈现帧的重复采样和一个显示周期内的时钟回退。向前的时间即使
  // 小于 1 ms 也必须重新求值，否则高刷新率或音频时钟微步会停住一帧，
  // 下一次较大步进时角色、衣料和摄像机一起跳动。
  if (runtime_sample_ && seconds <= *runtime_sample_ &&
      *runtime_sample_ - seconds <= kRuntimeClockJitter)
    return motion_.visible;
  runtime_sample_.reset();
  // 回跳时动画和物理必须在求姿态前就选中同一条重演路径。若等到
  // Physics::Sample 才切回固定步，当前画面的挂点仍带有实时入口舍入。
  if (!std::isfinite(merged_ratio) || !physics_.CanAdvanceRuntime(seconds))
    merged_ratio = 0.f;
  pose_valid_ = Evaluate(seconds, pose_, merged_ratio, camera_clock);
  if (!pose_valid_) {
    if (merged_ratio > 0)
      physics_.HideRuntime();
    return false;
  }
  // 补步可能把 motion_ 留在另一时刻。保留本帧显示矩阵和 IK，物理只看运动根。
  const bool visible = motion_.visible;
  const Mat display = motion_.model;
  display_offset_ = Pos(display) - Pos(pose_.model);
  motion_.IkGoals(goals_);
  physics_.Sample(
      seconds, pose_,
      [this](double time, PhysicsFrame& frame) {
        return Evaluate(time, frame);
      },
      merged_ratio);
  // OSG 和 CLS 写回的是模型空间坐标。此后所有渲染和装备挂接统一取显示矩阵。
  pose_.model = display;
  if (merged_ratio > 0.f)
    runtime_sample_ = seconds;
  return visible;
}

void ActorRig::Inspect(RigFrame& frame, bool with_physics) const {
  frame.slot = slot_;
  frame.layers = pose_.layers;
  frame.goals = goals_;
  frame.stage_wind = pose_.wind;
  frame.wind_scale = pose_.wind_scale;
  motion_.Hierarchy(frame.parents);
  for (std::size_t i = 0; i < keys_.size(); ++i) {
    frame.names[i] = motion_.Name(int(i));
    frame.world[i] = Mul(pose_.model, pose_.joints.at(keys_[i]));
  }
  if (with_physics) {
    physics_.Inspect(pose_, frame.physics);
    // 身体碰撞和布点已由 pose_.model 重算，舞台固体不跟随演员。只有发链和
    // 衣料链直接使用求解器世界坐标，需要补同一份显示平移。
    for (auto& link : frame.physics.links) {
      link.a = link.a + display_offset_;
      link.b = link.b + display_offset_;
    }
  }
}
}  // namespace anydiva
