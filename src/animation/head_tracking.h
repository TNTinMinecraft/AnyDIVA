#ifndef ANYDIVA_SRC_ANIMATION_HEAD_TRACKING_H_
#define ANYDIVA_SRC_ANIMATION_HEAD_TRACKING_H_

#include <algorithm>
#include <cmath>
#include <numbers>

#include "animation/motion_internal.h"
#include "animation/rig_math.h"

namespace anydiva::mot::head {

// 4DFF30 的十组角色参数在此路径完全相同。俯仰以向下为正。
inline constexpr float kDegree = std::numbers::pi_v<float> / 180;
inline constexpr float kYaw = 60 * kDegree;

/// 4523A6 用三条独立的 5 厘米死区跟随演员空间的相机位置，眼球仍看原目标。
inline Vec Follow(Vec previous, Vec camera) {
  auto follow = [](float old, float now) {
    return std::clamp(old, now - .05f, now + .05f);
  };
  return {follow(previous.x, camera.x), follow(previous.y, camera.y),
          follow(previous.z, camera.z)};
}

/// 4545C0 的带符号最短角差。只有开关过渡结束后才启用角度滤波。
inline float Delta(float target, float previous) {
  return std::remainder(target - previous, 2 * std::numbers::pi_v<float>);
}

/// 4526BC 先确定肩轴与颈部的扭转，再收紧向外的一侧，避免重复计算身体转角。
inline float ClampYaw(const Pose& pose, const Skeleton& skeleton,
                      const Mat& neck, float yaw) {
  const auto shoulder = [&](int control) {
    return rig::Pos(pose.world[skeleton.controls[control].node]);
  };
  const Vec axis = shoulder(135) - shoulder(102);
  float twist = Delta(std::atan2(axis.x, axis.z), std::atan2(neck[0], neck[2]));
  const float upper = kYaw + std::min(0.f, twist);
  const float lower = -kYaw + std::max(0.f, twist);
  return yaw > upper ? upper : std::max(yaw, lower);
}

/// 452848 超出相机跟随域时退回中立位。再次进入时要求视线回到更窄的锥体，
/// 因此同一个目标在两段不同的运动历史中可能得到不同结果。
inline bool Reject(Vec direction, float yaw, bool previous) {
  const float elevation = (previous ? 45 : 75) * kDegree;
  return std::hypot(direction.x, direction.y) <
             rig::Length(direction) * std::cos(elevation) ||
         std::abs(yaw) > (previous ? 30 : 130) * kDegree;
}

/// 452540 在角色空间解头部。p3 控制目标幅度，blend 控制与原动作的过渡。
/// 关闭时沿用上次目标角，允许此时动作本身继续改变头部方向。
inline void Apply(Pose& pose, const Skeleton& skeleton, Vec camera,
                  PartialTracks::HeadState& state, float step, float strength,
                  float blend, bool enabled) {
  using namespace rig;
  const auto& neck = pose.world[skeleton.controls[9].node];
  const int node = skeleton.controls[10].node;
  const auto inv = Inverse(neck);
  const auto end = TransformPoint(inv, Pos(pose.world[node + 2]));
  if (enabled)
    state.camera = Follow(state.camera, camera);
  const Vec direction = TransformPoint(inv, state.camera);
  if (Length2(end) <= 1e-12f || Length2(direction) <= 1e-12f)
    return;
  const float rate = blend < 1.f ? 1.f : .25f * step;
  float target_yaw = 0;
  if (enabled) {
    const float yaw = std::atan2(-direction.x, direction.y);
    state.rejected = Reject(direction, yaw, state.rejected);
    if (!state.rejected)
      target_yaw = ClampYaw(pose, skeleton, neck, yaw) * strength;
    state.yaw += rate * Delta(target_yaw, state.yaw);
  }
  // 偏航轴取颈部上方与演员上方的角平分线，旋转中心保持在 j_kao。
  const Vec up{neck[8], neck[9] + 1, neck[10]};
  const float turn = state.yaw - std::atan2(-end.x, end.y);
  const Mat& joint = pose.world[node + 1];
  Mat aimed = Mul(Rotate(up, turn * blend), joint);
  for (int i = 12; i < 15; ++i)
    aimed[i] = joint[i];
  if (enabled) {
    const Vec local = TransformPoint(Inverse(aimed), state.camera);
    float pitch = std::atan2(-local.z, std::hypot(local.x, local.y));
    const float gain = pitch < 0 ? .3f : .95f;
    pitch *= (kYaw - std::abs(target_yaw) * gain) / kYaw;
    pitch = std::clamp(pitch, -60 * kDegree, 35 * kDegree);
    state.pitch +=
        rate * Delta(state.rejected ? 0 : pitch * strength, state.pitch);
  }
  // 452D2E 写回链根局部旋转。仅重建头部控制和面部子树，不覆盖肩部与四肢。
  auto rotation =
      Mul(Inverse(pose.world[node]), Mul(aimed, RotY(state.pitch * blend)));
  rotation[12] = rotation[13] = rotation[14] = 0;
  pose.local[node + 1] = rotation;
  pose.Rebuild(skeleton, 10, 99);
}

}  // namespace anydiva::mot::head

#endif  // ANYDIVA_SRC_ANIMATION_HEAD_TRACKING_H_
