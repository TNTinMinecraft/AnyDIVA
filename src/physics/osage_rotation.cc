#include "physics/osage_rotation.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace anydiva::rig {

OsageRotation RotateOsage(const Mat& frame, Vec direction, int order,
                          const std::array<float, 4>* limits) {
  // 1A6E20 使用基列的转置。带非等比缩放时，仿射逆会改变求得的方向。
  const Vec d{Dot({frame[0], frame[1], frame[2]}, direction),
              Dot({frame[4], frame[5], frame[6]}, direction),
              Dot({frame[8], frame[9], frame[10]}, direction)};
  float y, z;
  if (order == 1) {
    y = std::atan2(-d.z, d.x);
    z = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z));
  } else {
    z = std::atan2(d.y, d.x);
    y = std::atan2(-d.z, std::sqrt(d.x * d.x + d.y * d.y));
  }
  bool clipped = false;
  if (limits) {
    const auto& [min_y, max_y, min_z, max_z] = *limits;
    const float a = std::clamp(y, min_y, max_y);
    const float b = std::clamp(z, min_z, max_z);
    clipped = a != y || b != z;
    y = a;
    z = b;
  }
  // 按原次序连续右乘，保留子段求角还需要的两条横轴。
  const Mat bone = order == 1 ? Mul(Mul(frame, RotY(y)), RotZ(z))
                              : Mul(Mul(frame, RotZ(z)), RotY(y));
  return {bone, y, z, clipped};
}

OsageSegment FinishOsageSegment(const Mat& frame, Vec parent, Vec tip,
                                float length, int order,
                                const std::array<float, 4>& limits,
                                float axis_scale) {
  const auto rotation = RotateOsage(frame, tip - Pos(frame), order, &limits);
  const float d2 = Length2(tip - parent);
  const bool short_segment = d2 < length * length;
  const float distance = short_segment ? length : std::sqrt(d2);
  const float step = axis_scale == 1.f ? distance : distance / axis_scale;
  Mat next = rotation.bone;
  for (int i = 0; i < 3; ++i)
    next[12 + i] += next[i] * step;
  // 47FF7B 等长或碰撞后超长且角度有效时，原样保留求解器给出的粒子位置。
  if (short_segment || rotation.clipped)
    tip = Pos(next);
  return {rotation, next, tip, step, short_segment};
}

float OsageSpeedLimit(float h) {
  return h >= 1.f ? .2f : .2f / (2.f - h);
}

OsageSpeeds OsageVelocity(Vec tip, Vec previous, float h, float friction) {
  const Vec raw = h > 0 ? (tip - previous) / h : Vec{};
  const Vec damped = raw * friction;
  const float limit = OsageSpeedLimit(h);
  const float speed2 = Length2(damped);
  // 47FFAB 先做接触衰减，再对整个向量限速，限速不会回写本帧位置。
  const Vec limited =
      speed2 > limit * limit ? damped * (limit / std::sqrt(speed2)) : damped;
  return {raw, damped, limited};
}

}  // namespace anydiva::rig
