#ifndef ANYDIVA_SRC_PIPELINE_FACE_PROBE_H_
#define ANYDIVA_SRC_PIPELINE_FACE_PROBE_H_

#include <algorithm>
#include <array>
#include <cmath>

namespace anydiva::pipeline_detail {

/// 单个演员的遮挡方片。bounds 按纹理原点记录半开像素区间，
/// info 依次存反向深度、正眼深、已提交标记和保留位。默认值代表缺席。
struct FaceProbeRect {
  std::array<float, 4> bounds{};
  std::array<float, 4> info{};
};

/// 将原版 49CE1A 的朝向相机方片投影到实际 HDR 深度图。orientation 和
/// FaceMeter 一致，纹理原点在下时取 +1，在上时取 -1。被裁光的查询
/// 仍然占用一拍，不能跟完全没有提交查询的演员混在一起。
inline FaceProbeRect ProjectFaceProbe(const std::array<float, 4>& clip,
                                      float projection_x, float projection_y,
                                      int width, int height, bool homogeneous,
                                      float orientation) {
  FaceProbeRect result;
  result.info[2] = 1.f;
  const float depth = clip[3];
  if (width <= 0 || height <= 0 || !std::isfinite(depth) || depth <= 0.f ||
      !std::isfinite(clip[0]) || !std::isfinite(clip[1]) ||
      !std::isfinite(clip[2]) || !std::isfinite(projection_x) ||
      !std::isfinite(projection_y) || !std::isfinite(orientation) ||
      projection_x == 0.f || projection_y == 0.f || orientation == 0.f ||
      clip[2] > depth || clip[2] < (homogeneous ? -depth : 0.f))
    return result;

  // 反 Z 的近端是 1。GL 的裁剪坐标要先从 [-1,1] 换到深度纹理的 [0,1]。
  const float ndc_z = clip[2] / depth;
  result.info[0] = homogeneous ? .5f * (ndc_z + 1.f) : ndc_z;
  result.info[1] = depth;

  // 像素中心为 i + 0.5。两端采用相同的向上取整，允许远处不足一个
  // 像素的方片没有覆盖，避免把屏幕之外的脸强行夹到边缘采样。
  auto project_axis = [depth](float center, float scale, int size) {
    constexpr float kHalfExtent = .0035f;  // 世界空间米
    const float radius = std::abs(scale) * kHalfExtent;
    const auto edge = [depth, size](float position) {
      const float pixel = .5f * (1.f + position / depth) * size;
      return std::clamp(std::ceil(pixel - .5f), 0.f, float(size));
    };
    return std::array{edge(center - radius), edge(center + radius)};
  };
  const auto x = project_axis(clip[0], projection_x, width);
  const auto y = project_axis(clip[1] * orientation, projection_y, height);
  if (x[0] < x[1] && y[0] < y[1])
    result.bounds = {x[0], y[0], x[1], y[1]};
  return result;
}

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_FACE_PROBE_H_
