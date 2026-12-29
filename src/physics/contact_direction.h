#ifndef ANYDIVA_SRC_PHYSICS_CONTACT_DIRECTION_H_
#define ANYDIVA_SRC_PHYSICS_CONTACT_DIRECTION_H_

#include <cmath>
#include <cstddef>
#include <span>

#include "animation/rig_math.h"
#include "physics/solver_common.h"

namespace anydiva::rig::solver {
// 将两个平面与球面求交。a、b 是单位法向，h、k 是相对球心的有符号距离，
// 交点为 center ± half。近乎平行或没有实交点时保留调用方的旧解。
inline bool ContactChord(Vec a, float h, Vec b, float k, float radius,
                         Vec& center, Vec& half) {
  Vec line = Cross(a, b);
  float denom = Length2(line);
  if (denom <= 1.e-6f)
    return false;
  float d = Dot(a, b);
  center = a * h + (b - a * d) * ((k - h * d) / denom);
  float room = radius * radius - Length2(center);
  if (room < 0)
    return false;
  half = line * std::sqrt(room / denom);
  return true;
}

// 固定世界段长 L 时，末端为 origin + L * d，单位方向 d 必须满足 dot(n,d) <= h。
// 球形碰撞体的约束由余弦定理得到，胶囊每次只加入距候选端点最近的一个球。
struct DirectionLimit {
  Vec n;
  float h;

  // 给当前接触建立必要条件。不能安全地表示成圆时，调用方放弃这次修正。
  bool Contact(const Collider& body, Vec origin, Vec end, float span,
               float radius) {
    if (body.type == 3) {
      n = -body.b;
      h = (Dot(origin - body.a, body.b) - radius) / span;
    } else if (body.type == 1 || body.type == 2) {
      Vec center =
          body.type == 1 ? body.a : Collider::Closest(body.a, body.b, end);
      Vec offset = center - origin;
      float distance = Length(offset);
      if (distance <= Collider::kEps)
        return false;
      n = offset / distance;
      float total = body.radius + radius;
      h = (Length2(offset) + span * span - total * total) /
          (2.f * span * distance);
    } else
      return false;
    return h >= -1 && h <= 1;
  }
};

// 原方向不可用时，最近可行点在某个边界圆或两圆交点上。只在所有约束都满足
// 时更新 result，退化到同轴、相切等情况且找不到稳定解时返回 false。
inline bool NearestDirection(std::span<const DirectionLimit> limits,
                             Vec preferred, Vec& result) {
  float best = -1;
  auto consider = [&](Vec direction) {
    float score = Dot(preferred, direction);
    if (score <= best)
      return;
    for (auto [n, h] : limits)
      if (Dot(n, direction) > h + 1.e-5f)
        return;
    best = score;
    result = direction;
  };
  for (size_t i = 0; i < limits.size(); ++i) {
    auto [n, h] = limits[i];
    Vec tangent = preferred - n * Dot(n, preferred);
    if (Length2(tangent) > 1.e-10f)
      consider(n * h + Unit(tangent) * std::sqrt(1 - h * h));
    for (auto [other, k] : limits.first(i)) {
      Vec center, half;
      if (!ContactChord(n, h, other, k, 1, center, half))
        continue;
      consider(center + half);
      consider(center - half);
    }
  }
  return best > -1;
}

}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_CONTACT_DIRECTION_H_
