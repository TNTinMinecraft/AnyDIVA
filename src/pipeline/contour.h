#ifndef ANYDIVA_SRC_PIPELINE_CONTOUR_H_
#define ANYDIVA_SRC_PIPELINE_CONTOUR_H_

#include <algorithm>
#include <array>
#include <cmath>

namespace anydiva::pipeline_detail {

/// 输入为视图矩阵第三行的世界 Y 分量，等于俯仰角的正弦。
/// 原版 ContourCoef.x 在接近平视时不变，俯拍和仰拍使用相同的增量。
inline float ContourThreshold(float view_y) {
  const float tilt = std::clamp(std::abs(view_y), .1f, 1.f);
  return .0027f + .004f * (tilt - .1f);
}

/// 将投影矩阵的垂直缩放换算为原版轮廓衰减的焦距系数。
inline float ContourScale(float projection_y) {
  return .35f * std::abs(projection_y);
}

/// 右手透视矩阵的反深度还原系数，眼深为 a / (d + b)。
/// GL 的 NDC 范围为 [-1,1]，深度纹理与其他后端一样返回 [0,1]。
inline std::array<float, 2> ContourDepth(float z_scale, float z_bias,
                                         bool homogeneous) {
  if (homogeneous)
    return {.5f * z_bias, .5f * (z_scale - 1.f)};
  return {z_bias, z_scale};
}

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_CONTOUR_H_
