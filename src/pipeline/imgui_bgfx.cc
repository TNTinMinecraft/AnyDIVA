#include "pipeline/imgui_bgfx.h"

#include <cstring>
#include <stdexcept>
#include <string>

#include <bgfx/embedded_shader.h>
#include <bx/math.h>

#include "material.bin.h"
#include "platform/native_window.h"

namespace anydiva {
namespace {
constexpr float kFlat[4]{};
constexpr uint64_t kColor = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A;
constexpr uint32_t kClamp = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;

template <class Handle>
void Release(Handle& handle) {
  if (bgfx::isValid(handle)) {
    bgfx::destroy(handle);
    handle = BGFX_INVALID_HANDLE;
  }
}
}  // namespace

void SetUiProjection(uint16_t view, int w, int h) {
  float matrix[16];
  bx::mtxOrtho(matrix, 0, float(w), float(h), 0, 0, 100.f, 0,
               bgfx::getCaps()->homogeneousDepth);
  bgfx::setViewTransform(view, nullptr, matrix);
  bgfx::setViewRect(view, 0, 0, uint16_t(w), uint16_t(h));
  bgfx::setViewMode(view, bgfx::ViewMode::Sequential);
}

// 根据实际后端选择嵌入的着色器。链接后由 bgfx 接管两枚着色器句柄。
bgfx::ProgramHandle MakeProgram(const char* vs, const char* fs) {
  auto api = bgfx::getRendererType();
  auto program = bgfx::createProgram(
      bgfx::createEmbeddedShader(materialShaders, api, vs),
      bgfx::createEmbeddedShader(materialShaders, api, fs), true);
  if (!bgfx::isValid(program))
    throw std::runtime_error(std::string("Missing bgfx program: ") + fs);
  return program;
}

void ImGuiBgfx::Init() {
  program_ = MakeProgram("vs_material", "fs_material");
  lyric_program_ = MakeProgram("vs_material", "fs_lyrics");
  sampler_ = bgfx::createUniform("s_texColor", bgfx::UniformType::Sampler);
  material_ = bgfx::createUniform("u_material", bgfx::UniformType::Vec4);
  layout_.begin()
      .add(bgfx::Attrib::Position, 2, bgfx::AttribType::Float)
      .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
      .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true)
      .end();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.BackendRendererName = "AnyDIVA/bgfx";
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
}

void ImGuiBgfx::Shutdown() {
  if (bgfx::isValid(program_) && ImGui::GetCurrentContext()) {
    auto& io = ImGui::GetIO();
    io.Fonts->SetTexID(0);
    io.BackendRendererName = nullptr;
    io.BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
  }
  Release(font_);
  Release(lyric_program_);
  Release(material_);
  Release(sampler_);
  Release(program_);
}

bgfx::ProgramHandle ImGuiBgfx::BindFlat(bgfx::TextureHandle texture) const {
  bgfx::setTexture(0, sampler_, texture, kClamp);
  bgfx::setUniform(material_, kFlat);
  return program_;
}

// 2× 仅提高字形采样密度，布局和鼠标命中仍使用同一套逻辑字号。
// 图集升级后可继续用于 1×，避免在两块屏幕之间反复栅格化中日韩字形。
void ImGuiBgfx::UploadFonts(bool high_density) {
  auto& atlas = *ImGui::GetIO().Fonts;
  const auto limit = bgfx::getCaps()->limits.maxTextureSize;
  if (high_density && limit >= 8192) {
    atlas.Flags |= ImFontAtlasFlags_NoPowerOfTwoHeight;
    atlas.TexDesiredWidth = 8192;
    for (auto& font : atlas.Sources)
      font.RasterizerDensity = 2.f;
    if (!atlas.Build() || atlas.TexHeight > limit) {
      // 自定义字体的图集可能超过设备上限。保留可用的原始字号和清晰的界面。
      atlas.TexDesiredWidth = 4096;
      for (auto& font : atlas.Sources)
        font.RasterizerDensity = 1.f;
      if (!atlas.Build())
        throw std::runtime_error("Cannot build ImGui font atlas");
    }
  }
  unsigned char* rgba;
  int tw, th;
  atlas.GetTexDataAsRGBA32(&rgba, &tw, &th);
  if (!rgba || tw <= 0 || th <= 0 || tw > limit || th > limit ||
      uint64_t(tw) * th * 4 > UINT32_MAX)
    throw std::runtime_error("Invalid ImGui font atlas size");
  auto next = bgfx::createTexture2D(uint16_t(tw), uint16_t(th), false, 1,
                                    bgfx::TextureFormat::RGBA8, 0,
                                    bgfx::copy(rgba, uint32_t(tw) * th * 4));
  if (!bgfx::isValid(next))
    throw std::runtime_error("Cannot upload ImGui font atlas");
  Release(font_);
  font_ = next;
  atlas.SetTexID(ImTextureID(font_.idx) + 1);
  atlas.ClearTexData();
}

void ImGuiBgfx::Draw(ImDrawData* data, int width, int height, uint16_t view) {
  if (!data || !data->TotalVtxCount || width <= 0 || height <= 0 ||
      data->DisplaySize.x <= 0 || data->DisplaySize.y <= 0)
    return;
  // ImGui 顶点和鼠标使用逻辑坐标，bgfx 视口与裁剪使用交换链像素。
  SetUiProjection(view, int(data->DisplaySize.x), int(data->DisplaySize.y));
  bgfx::setViewRect(view, 0, 0, uint16_t(width), uint16_t(height));
  const platform::FramebufferScale scale{
      data->FramebufferScale.x, data->FramebufferScale.y, width, height};
  for (auto* list : data->CmdLists) {
    uint32_t nv = list->VtxBuffer.Size, ni = list->IdxBuffer.Size;
    if (!nv || !ni)
      continue;
    constexpr bool wide = sizeof(ImDrawIdx) == 4;
    if (bgfx::getAvailTransientVertexBuffer(nv, layout_) < nv ||
        bgfx::getAvailTransientIndexBuffer(ni, wide) < ni)
      break;
    bgfx::TransientVertexBuffer vb;
    bgfx::TransientIndexBuffer ib;
    bgfx::allocTransientVertexBuffer(&vb, nv, layout_);
    bgfx::allocTransientIndexBuffer(&ib, ni, wide);
    std::memcpy(vb.data, list->VtxBuffer.Data, nv * sizeof(ImDrawVert));
    std::memcpy(ib.data, list->IdxBuffer.Data, ni * sizeof(ImDrawIdx));
    for (auto& cmd : list->CmdBuffer) {
      if (cmd.UserCallback) {
        if (cmd.UserCallback != ImDrawCallback_ResetRenderState)
          cmd.UserCallback(list, &cmd);
        continue;
      }
      const auto& r = cmd.ClipRect;
      const auto clip = scale.Clip(r.x, r.y, r.z, r.w);
      if (!clip.width || !cmd.ElemCount || !cmd.GetTexID())
        continue;
      bgfx::setScissor(clip.x, clip.y, clip.width, clip.height);
      bgfx::setVertexBuffer(0, &vb, cmd.VtxOffset, nv - cmd.VtxOffset);
      bgfx::setIndexBuffer(&ib, cmd.IdxOffset, cmd.ElemCount);
      bgfx::setTexture(
          0, sampler_, bgfx::TextureHandle{uint16_t(cmd.GetTexID() - 1)},
          kClamp | ((cmd.GetTexID() & 0x40000u) ? BGFX_SAMPLER_POINT : 0));
      if (cmd.GetTexID() & kGlyphFlag) {
        // 抓帧 4228 的 EID 2578 在抗锯齿之后叠加字形，只混合 RGB，保留画面 alpha。
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_BLEND_ALPHA |
                       BGFX_STATE_MSAA);
        bgfx::submit(view, lyric_program_);
        continue;
      }
      // Preview thumbnails display the RGB channels independent of coverage and linear depth.
      constexpr float preview[4] = {0, 1, 0, 0};
      constexpr float signed_map[4] = {0, 1, 0, 12};
      bgfx::setUniform(material_, (cmd.GetTexID() & 0x20000u)   ? signed_map
                                  : (cmd.GetTexID() & 0x10000u) ? preview
                                                                : kFlat);
      bgfx::setState(kColor | BGFX_STATE_BLEND_ALPHA | BGFX_STATE_MSAA);
      bgfx::submit(view, program_);
    }
  }
}

}  // namespace anydiva
