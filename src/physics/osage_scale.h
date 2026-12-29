#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_SCALE_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_SCALE_H_

#include <cmath>
#include <initializer_list>

#include "animation/rig_math.h"

namespace anydiva::rig::physics_detail {

/// 只接受三个正交等长的基列。退化、非等比、剪切和近单位矩阵不另作
/// 身高换算，避免把局部骨骼变形或长链的单精度舍入误差当成全局缩放。
inline float UniformHeight(const Mat& transform) {
  const Vec y{transform[4], transform[5], transform[6]};
  const float scale2 = Length2(y);
  if (!(scale2 > 1.e-12f) || !std::isfinite(scale2) ||
      std::abs(scale2 - 1.f) < 2.e-5f)
    return 1.f;
  const Vec x{transform[0], transform[1], transform[2]};
  const Vec z{transform[8], transform[9], transform[10]};
  const float tolerance = scale2 * 1.e-4f;
  if (!(std::abs(Length2(x) - scale2) <= tolerance &&
        std::abs(Length2(z) - scale2) <= tolerance &&
        std::abs(Dot(x, y)) <= tolerance && std::abs(Dot(x, z)) <= tolerance &&
        std::abs(Dot(y, z)) <= tolerance))
    return 1.f;
  return std::sqrt(scale2);
}

/// 仅当世界挂点保留了本次模型身高时换算。演员为等身时，骨骼自身的
/// 缩放仍归原姿态处理。返回模型上的倍率，各节不再从累计旋转中重新估算。
inline float HairScale(const Mat& parent, float height) {
  if (height == 1.f)
    return 1.f;
  const float actual = UniformHeight(parent);
  return actual != 1.f && std::abs(actual - height) <= 1.e-4f * height ? height
                                                                       : 1.f;
}

/// 1A6E20 和 47EC20 的互逆投影使用正交参考系。AnyDIVA 的父矩阵带有
/// 演员身高，直接转置再乘会把位移和速度重复缩放。仅修改临时副本的基列。
inline Mat HairReference(Mat parent, float height) {
  const float scale = HairScale(parent, height);
  if (scale != 1.f)
    for (int column : {0, 4, 8})
      for (int row = 0; row < 3; ++row)
        parent[column + row] /= scale;
  return parent;
}

}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_SCALE_H_
