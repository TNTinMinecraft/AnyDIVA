#ifndef ANYDIVA_SRC_ANIMATION_EYE_PROFILE_H_
#define ANYDIVA_SRC_ANIMATION_EYE_PROFILE_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string_view>

#include "animation/motion_internal.h"

namespace anydiva::mot {

/// 用角色的眼球基准解算 MOT 和 LOOK_CAMERA。限角为弧度，偏移为眼球父空间的米。
struct EyeProfile {
  std::array<EyeLimits, 2> limits{};
  Vec offset{};
  float negative_gain = 1, positive_gain = 1;

  /// 4E00F0 的角色表由当前出演角色索引。换人后保留曲目开关，重选角色数据。
  static EyeProfile ForCharacter(std::string_view character, const Song& song) {
    struct Pitch {
      float negative, positive;
    };

    struct Entry {
      std::string_view name;
      Pitch old_pitch;
      float inner, outer;
      Vec offset;
      Pitch direction, clearance;
    };

    // 原表每项 0x44 字节。为便于核对，角度用度记录。eyes_xrot_adjust
    // 控制的附加倍率在十个角色中均为 (1,1)，与下方俯仰基准是两组独立参数。
    static constexpr Entry kEntries[] = {
        {"MIK",
         {-2.5f, 3.5f},
         -4.6f,
         6.5f,
         {.0149f, -.0213f},
         {-3.8f, 6},
         {-3.8f, 6}},
        {"RIN",
         {-4.3f, 6},
         -4.2f,
         7.2f,
         {.0335f, -.0112f},
         {-5.5f, 10},
         {-5.5f, 6.5f}},
        {"LEN",
         {-4.8f, 4.9f},
         -6,
         6.9f,
         {.0167f, -.0054f},
         {-6.5f, 6},
         {-6, 2}},
        {"LUK", {-2, 4}, -5, 6.5f, {.0114f, .0081f}, {-3.5f, 6}, {-3.5f, 6}},
        {"NER",
         {-2, 4.2f},
         -5.2f,
         8,
         {.0151f, -.0440f},
         {-2.6f, 6},
         {-2.6f, 6}},
        {"HAK", {-3, 7}, -5, 7.5f, {.0222f, -.0002f}, {-4, 7.5f}, {-3.5f, 6}},
        {"KAI",
         {-4.2f, 5.8f},
         -4.5f,
         6.5f,
         {.0250f, -.0231f},
         {-4, 6},
         {-3.8f, 3.5f}},
        {"MEI",
         {-3.8f, 3.4f},
         -4.5f,
         6.5f,
         {.0118f, -.0051f},
         {-5.6f, 6},
         {-5.6f, 5.5f}},
        {"SAK",
         {-3.7f, 3.8f},
         -4,
         6.5f,
         {.0229f, -.0149f},
         {-5, 4},
         {-5, 2.5f}},
        {"TET", {-4, 4}, -6.5f, 7, {.0137f, -.0080f}, {-5.5f, 6}, {-5, 4}},
    };
    constexpr float kRad = std::numbers::pi_v<float> / 180;
    constexpr Pitch kBase{-3.8f, 6};
    EyeProfile result;
    // 未知角色使用共用限角、零偏移及单位倍率。
    float lower = -3.5f * kRad, upper = 6 * kRad;
    float inner = -4.6f * kRad, outer = 6.5f * kRad;
    for (const auto& entry : kEntries) {
      if (entry.name != character)
        continue;
      result.offset = entry.offset;
      // 44A9F0 的基准对 MOT 和相机跟随都有效。OFF 只停用基准调整。
      if (song.eye_adjustment != EyeAdjustment::kOff) {
        const Pitch gain = song.eye_adjustment == EyeAdjustment::kClearance
                               ? entry.clearance
                               : entry.direction;
        result.negative_gain = gain.negative / kBase.negative;
        result.positive_gain = gain.positive / kBase.positive;
      }
      // 453516 旧限角先按 DIRECTION 反归一化，再由 Aim 施加实际基准。
      if (song.old_pv) {
        lower = entry.old_pitch.negative * kRad * kBase.negative /
                entry.direction.negative;
        upper = entry.old_pitch.positive * kRad * kBase.positive /
                entry.direction.positive;
        inner = entry.inner * kRad;
        outer = entry.outer * kRad;
      }
      break;
    }
    result.limits[0] = {{lower, inner}, {upper, outer}};
    result.limits[1] = {{lower, -outer}, {upper, -inner}};
    return result;
  }

  /// 45331A 以双眼中点确定会聚距离。近景只限制向内转动，俯仰仍对准真实镜头。
  std::array<Mat, 2> Track(Vec camera, const Mat& left,
                           const Mat& right) const {
    constexpr float kMinDistance = 2.f;
    Mat middle = left;
    for (int i = 12; i <= 14; ++i)
      middle[i] = (left[i] + right[i]) * .5f;
    auto delta = rig::TransformPoint(rig::Inverse(middle), camera);
    delta.z = std::abs(delta.z);
    float distance = rig::Length(delta);
    bool close_up = distance < kMinDistance;
    // 水平投影退化时原版先以零度为会聚边界，再考虑距离。
    bool projected = delta.x * delta.x + delta.z * delta.z > .01f;
    Vec target{};
    if (close_up && projected)
      target = rig::TransformPoint(middle, delta * (kMinDistance / distance));
    std::array<Mat, 2> result;
    for (int side = 0; side < 2; ++side) {
      auto parent_inverse = rig::Inverse(side ? right : left);
      Vec origin = offset;
      if (side)
        origin.x = -origin.x;
      EyeLimits limit = limits[side];
      if (close_up || !projected) {
        float yaw = 0;
        if (projected) {
          auto point = rig::TransformPoint(parent_inverse, target) - origin;
          yaw = std::atan2(point.x, point.z);
        }
        // 两个端点相等表示只能朝一个方向看，仍需正常求解俯仰。
        float& bound = side ? limit.max.y : limit.min.y;
        bound = std::clamp(yaw, limit.min.y, limit.max.y);
      }
      auto direction = rig::TransformPoint(parent_inverse, camera) - origin;
      result[side] = limit.Aim(direction, negative_gain, positive_gain);
    }
    return result;
  }
};

}  // namespace anydiva::mot

#endif  // ANYDIVA_SRC_ANIMATION_EYE_PROFILE_H_
