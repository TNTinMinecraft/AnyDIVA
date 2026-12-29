#ifndef ANYDIVA_SRC_PIPELINE_PROJECTION_H_
#define ANYDIVA_SRC_PIPELINE_PROJECTION_H_

#include "scene/scene.h"

namespace anydiva::pipeline_detail {

/// 原版主通道在两个轴上都偏移四分之一像素。参数是最终选定的场景目标尺寸，
/// 包括超采样，排除窗口黑边。右手投影的 clip.w 为 −z，因此将相位写入 z 列。
/// 保留镜头本身的偏轴量、焦距和反向深度。输入矩阵可供多个目标重复使用。
constexpr SceneMatrix RasterProjection(SceneMatrix projection, int width,
                                       int height) {
  if (width > 0 && height > 0) {
    projection[8] += 0.5f / width;
    projection[9] += 0.5f / height;
  }
  return projection;
}

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_PROJECTION_H_
