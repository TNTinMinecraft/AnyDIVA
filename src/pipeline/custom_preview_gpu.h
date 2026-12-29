#ifndef ANYDIVA_SRC_PIPELINE_CUSTOM_PREVIEW_GPU_H_
#define ANYDIVA_SRC_PIPELINE_CUSTOM_PREVIEW_GPU_H_

#include <bgfx/bgfx.h>
#include <imgui.h>

#include "pipeline/render.h"

namespace anydiva {

/// 自定义页独占的离屏通道。仅在菜单绘制，位于 AET 前景视图之前。
class CustomPreviewGpu {
 public:
  CustomPreviewGpu() = default;
  ~CustomPreviewGpu();
  CustomPreviewGpu(const CustomPreviewGpu&) = delete;
  CustomPreviewGpu& operator=(const CustomPreviewGpu&) = delete;

  /// 使用已经上传的材质和动态蒙皮网格。目标颜色由本对象持有，alpha 为覆盖率。
  /// angle 为绕 Y 轴的弧度，zoom 为正交放大倍率，1 表示全身。channel 区分同帧的六个目标。
  ImTextureID Render(const StageScene& scene, Geometry& geometry, bool toon,
                     float angle, float zoom, int channel);

 private:
  void Initialize();
  bgfx::FrameBufferHandle target_ = BGFX_INVALID_HANDLE;
  bgfx::ProgramHandle program_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle base_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle mask_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle second_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle options_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle detail_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle specular_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle normal_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle tint_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle layers_ = BGFX_INVALID_HANDLE;
  Texture white_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_CUSTOM_PREVIEW_GPU_H_
