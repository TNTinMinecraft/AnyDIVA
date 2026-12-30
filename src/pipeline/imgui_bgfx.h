#ifndef ANYDIVA_SRC_PIPELINE_IMGUI_BGFX_H_
#define ANYDIVA_SRC_PIPELINE_IMGUI_BGFX_H_

#include <cstdint>

#include <bgfx/bgfx.h>
#include <imgui.h>

namespace anydiva {

/// 左上角为原点的二维视图。按绘制顺序提交，保留透明图层和文字的遮挡关系。
void SetUiProjection(uint16_t view, int width, int height);

/// 桌面和移动端共用的 Dear ImGui 绘制后端。宿主负责窗口、输入、帧提交和上下文。
class ImGuiBgfx {
 public:
  ImGuiBgfx() = default;

  ~ImGuiBgfx() { Shutdown(); }

  ImGuiBgfx(const ImGuiBgfx&) = delete;
  ImGuiBgfx& operator=(const ImGuiBgfx&) = delete;

  /// 在 bgfx 和 ImGui 均初始化后调用，在释放任一上下文前关闭。
  void Init();
  void Shutdown();
  /// 宿主选择字体。切换像素倍率或重建字库时允许重新上传。
  void UploadFonts(bool high_density = false);
  /// width 和 height 为实际交换链像素，顶点坐标为 ImGui 逻辑单位。
  void Draw(ImDrawData* data, int width, int height, uint16_t view = 0);

  /// AET、视频和 ImGui 共用顶点格式及二维图像材质。
  const bgfx::VertexLayout& Layout() const { return layout_; }

  bgfx::UniformHandle Sampler() const { return sampler_; }

  bgfx::ProgramHandle BindFlat(bgfx::TextureHandle texture) const;
  static constexpr ImTextureID kGlyphFlag = 0x80000u;

 private:
  bgfx::ProgramHandle program_ = BGFX_INVALID_HANDLE;
  bgfx::ProgramHandle lyric_program_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle sampler_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle material_ = BGFX_INVALID_HANDLE;
  bgfx::TextureHandle font_ = BGFX_INVALID_HANDLE;
  bgfx::VertexLayout layout_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_IMGUI_BGFX_H_
