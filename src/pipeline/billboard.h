#ifndef ANYDIVA_SRC_PIPELINE_BILLBOARD_H_
#define ANYDIVA_SRC_PIPELINE_BILLBOARD_H_

#include <algorithm>
#include <cmath>

#include "animation/rig_math.h"

namespace anydiva::pipeline_detail {

/// 45BF10 只取当前视图的三阶旋转求逆。每次取景独立计算，主镜头和监视器互不覆盖。
inline SceneMatrix BillboardRotation(const float* view) {
  auto rotation = rig::Identity();
  for (int column = 0; column < 3; ++column)
    std::copy_n(view + 4 * column, 3, rotation.begin() + 4 * column);
  return rig::Inverse(rotation);
}

/// 原始轴向广告牌保留 A3DA 的局部 Y 轴、原点和三轴尺度。只旋转横截面，
/// 使法线指向当前视点在横截面内的投影。不修改动画，监视器可独立取景。
inline SceneMatrix AxialBillboard(const SceneMatrix& world, rig::Vec eye) {
  const rig::Vec x{world[0], world[1], world[2]};
  const rig::Vec y{world[4], world[5], world[6]};
  const rig::Vec z{world[8], world[9], world[10]};
  const auto to_eye = eye - rig::Pos(world);
  const auto width = rig::Cross(y, to_eye);
  const float w2 = rig::Length2(width);
  const float y2 = rig::Length2(y);
  // 相机正好看向轴、节点缩为零或动画数据无效时，沿用该帧原始变换。
  if (!(y2 > 1e-12f && w2 > 1e-12f * y2 * rig::Length2(to_eye)) ||
      !std::isfinite(w2))
    return world;
  const float sign = rig::Dot(rig::Cross(x, y), z) < 0 ? -1.f : 1.f;
  const auto right = width * (sign * std::sqrt(rig::Length2(x) / w2));
  const auto normal =
      rig::Cross(width, y) * std::sqrt(rig::Length2(z) / (w2 * y2));
  SceneMatrix result = world;
  result[0] = right.x;
  result[1] = right.y;
  result[2] = right.z;
  result[8] = normal.x;
  result[9] = normal.y;
  result[10] = normal.z;
  return result;
}

/// 原版 45BE30 和 45D6AC 先检查全朝向，再检查轴向。右乘使相机旋转作用于
/// 局部顶点，保留 A3DA 给定的位置、镜像与尺度，绘制和透明排序共用同一结果。
inline SceneMatrix BillboardModel(const SceneBatch& batch,
                                  const SceneMatrix& world,
                                  const SceneMatrix& rotation, rig::Vec eye) {
  if (batch.camera_billboard)
    return rig::Mul(world, rotation);
  return batch.axial_billboard ? AxialBillboard(world, eye) : world;
}

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_BILLBOARD_H_
