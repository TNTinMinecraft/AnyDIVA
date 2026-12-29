#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "pipeline/state.h"

namespace anydiva::pipeline_detail {
namespace {
// 创建帧缓冲时 bgfx 会增加附件引用。归还临时引用后，成功时由 fb 继续持有，失败时直接回收。
struct Attachments {
  TextureId handles[3]{};
  uint8_t count{};

  ~Attachments() {
    for (uint8_t i = 0; i < count; ++i)
      bgfx::destroy(handles[i]);
  }

  // 只把创建成功的句柄交给析构函数。共享视图的借用句柄不进入此表。
  TextureId Add(int w, int h, Format::Enum format, uint64_t flags,
                const char* name) {
    auto texture =
        bgfx::createTexture2D(w, h, false, 1, format, flags | kClampUv);
    if (!bgfx::isValid(texture))
      throw std::runtime_error(std::string("Target allocation failed: ") +
                               name);
    handles[count++] = texture;
    return texture;
  }
};
}  // namespace

void Target::Clear() noexcept {
  if (bgfx::isValid(fb))
    bgfx::destroy(fb);
  fb = BGFX_INVALID_HANDLE;
  tex = aux = depth = BGFX_INVALID_HANDLE;
}

void Target::Create(View id, int w, int h, Format::Enum format, bool z,
                    int samples, Target* shared) {
  if (width != w || height != h)
    Clear();
  width = w;
  height = h;
  if (id == kPresent || bgfx::isValid(fb))
    return;

  const uint64_t flags = samples == 4   ? BGFX_TEXTURE_RT_MSAA_X4
                         : samples == 2 ? BGFX_TEXTURE_RT_MSAA_X2
                                        : BGFX_TEXTURE_RT;
  Attachments owned;
  TextureId primary = BGFX_INVALID_HANDLE;
  TextureId normals = BGFX_INVALID_HANDLE;
  TextureId depth_buffer = BGFX_INVALID_HANDLE;
  if (shared) {
    primary = shared->tex;
    // MM 的合成 draw 仅有主颜色附件，不清除、不测试、也不覆盖旧深度。
    if (id != kOutline)
      depth_buffer = shared->depth;
    const TextureId borrowed[]{primary, depth_buffer};
    fb = bgfx::createFrameBuffer(id == kOutline ? 1 : 2, borrowed, false);
  } else {
    primary = owned.Add(w, h, format, flags, name);
    if (id == kOpaque)
      normals = owned.Add(w, h, Format::RGBA16F, flags, name);
    if (z)
      depth_buffer = owned.Add(w, h, Format::D32F, flags, name);
    bgfx::setName(primary, name);
    fb = bgfx::createFrameBuffer(owned.count, owned.handles, false);
  }
  if (!bgfx::isValid(fb))
    throw std::runtime_error(std::string("Bad bgfx framebuffer: ") + name);
  tex = primary;
  aux = normals;
  depth = depth_buffer;
  bgfx::setName(fb, name);
}
}  // namespace anydiva::pipeline_detail

namespace anydiva {
using namespace pipeline_detail;

Pipeline::Impl::Impl() {
  bgfx::setPaletteColor(0, 0.f, 0.f, 0.f, 0.f);
  static_assert(sizeof(FxVertex) == 44);
  fx_layout.begin()
      .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
      .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
      .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Float)
      .add(bgfx::Attrib::TexCoord1, 2, bgfx::AttribType::Float)
      .end();
  const auto* caps = bgfx::getCaps();
  flip = caps->originBottomLeft;
  homogeneous = caps->homogeneousDepth;
  if (!(caps->formats[shadow_format] & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER))
    shadow_format = Format::RGBA16F;
  if (bgfx::getRendererType() != bgfx::RendererType::Noop &&
      (caps->limits.maxFBAttachments < 3 ||
       !(caps->formats[Format::RGBA16F] &
         BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER) ||
       !(caps->formats[Format::D32F] & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER)))
    throw std::runtime_error(
        "The scene requires RGBA16F MRT and D32F render targets");
  layout.begin()
      .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
      .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
      .end();
  const uint8_t blank[] = {0, 0, 0, 255};
  black.Update(1, 1, blank);
  lut = bgfx::createTexture2D(512, 1, false, 1, Format::RG16F, kClampUv);
  if (!bgfx::isValid(lut))
    throw std::runtime_error("Tone table allocation failed");
}

Pipeline::Impl::~Impl() {
  // The CPU destination of an outstanding read must outlive its fence.
  while (read_frame && int32_t(bgfx::frame() - read_frame) < 0) {
  }
  while (!readings.empty())
    FinishReadings(bgfx::frame());
  if (bgfx::isValid(probe_pixel))
    bgfx::destroy(probe_pixel);
  if (bgfx::isValid(fx_vertices))
    bgfx::destroy(fx_vertices);
  if (bgfx::isValid(fx_indices))
    bgfx::destroy(fx_indices);
  if (resident)
    for (auto t : environment)
      bgfx::destroy(t);
  bgfx::destroy(lut);
}

void Pipeline::Impl::Resize(int width, int height, int samples) {
  int nw = std::max(1, std::min(width, height * 16 / 9)),
      nh = std::max(1, std::min(height, width * 9 / 16));
  x = (width - nw) / 2;
  y = (height - nh) / 2;
  // Bound the extra HDR and multisample allocations on large desktops.
  int next = opt.scale;
  const int limit = bgfx::getCaps()->limits.maxTextureSize;
  // 渲染比例只用于三维场景，菜单、谱面与字幕仍按窗口的原始尺寸合成。
  const int percent = std::clamp(opt.quality.percent, 50, 100);
  auto scaled = [&](int n) {
    const int pixels = std::max(1, (n * (next + 2) * percent + 100) / 200);
    // 原版 4A20D1 将常规场景目标向上对齐到 16；字幕与输出仍用原始窗口。
    // 自定义超采样走面积积分，保留 1.5 和 2 倍的精确采样窗口。
    if (!next && percent == 100 && pixels <= limit - 15)
      return (pixels + 15) & ~15;
    return pixels;
  };
  while (next && (scaled(nw) > limit || scaled(nh) > limit ||
                  int64_t(scaled(nw)) * scaled(nh) * (80 + 20 * samples) >
                      1600ll * 1024 * 1024))
    --next;
  if (out_w == nw && out_h == nh && samples == requested && next == scale &&
      w == scaled(nw) && h == scaled(nh))
    return;
  scale = next;
  out_w = nw;
  out_h = nh;
  w = scaled(nw);
  h = scaled(nh);
  requested = msaa = samples;
  held_pixel = false;
  exposure_history.valid = false;
  auto formats = bgfx::getCaps()->formats;
  auto support = formats[Format::RGBA16F] & formats[Format::D32F];
  if (msaa == 4 && !(support & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA_X4))
    msaa = 2;
  if (msaa == 2 && !(support & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER_MSAA_X2))
    msaa = 1;
  // 取景内容独立于窗口与 MSAA。尺寸变化时保留所有拍照槽和两套监视器的读写面。
  for (int id = kCount - 1; id > 0; --id) {
    if ((id >= kPhotoA && id <= kMonitorB) || id == kStageMonitorA ||
        id == kStageMonitorB)
      continue;
    target[id].Clear();
  }
}

void Pipeline::Impl::Prepare(View id, const char* name, int width, int height,
                             bool z, Format::Enum format) {
  auto& t = target[id];
  t.name = name;
  const bool shared = SharesSceneColor(id);
  const int samples = UsesSceneSamples(id) ? msaa : 1;
  t.Create(id, std::max(1, width), std::max(1, height), format, z, samples,
           shared ? &target[kOpaque] : nullptr);
  bgfx::setViewName(id, name);
  bgfx::setViewFrameBuffer(id, t.fb);
  bgfx::setViewRect(id, id == kPresent ? x : 0, id == kPresent ? y : 0, t.width,
                    t.height);
  if (z) {
    bgfx::setViewClear(id, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH,
                       id == kShadow ? 0xffffffff : 0u,
                       id == kShadow ? 1.f : 0.f);
    bgfx::touch(id);
  }
  if (shared)
    bgfx::setViewMode(id, bgfx::ViewMode::Sequential);
}

void Pipeline::Impl::Submit(View id, const Program& program, uint64_t state) {
  bgfx::setState(state);
  bgfx::submit(id, program.handle);
  ++target[id].draws;
}

void Pipeline::Impl::Quad(View id, const Program& program, TextureId input,
                          const V& op, int fade_bucket) {
  // The triangle maps pixel centers to texel centers, including GL's bottom-left origin.
  float v0 = flip ? 0.f : 1.f, v1 = flip ? 2.f : -1.f;
  const QuadVertex verts[] = {
      {-1, -1, 0, 0, v0}, {3, -1, 0, 2, v0}, {-1, 3, 0, 0, v1}};
  bgfx::TransientVertexBuffer vb;
  bgfx::allocTransientVertexBuffer(&vb, 3, layout);
  std::memcpy(vb.data, verts, sizeof(verts));
  bgfx::setVertexBuffer(0, &vb);
  const bool reduction = id >= kHalf && id <= kMeasure;
  const bool bloom = id >= kCone && id <= kBloomComposite;
  const bool probe = id == kFaceProbeA || id == kFaceProbeB;
  const auto sample = id == kTone || probe ? kClampUv | BGFX_SAMPLER_POINT
                      : reduction || bloom ? kBlackBorder
                                           : kClampUv;
  source.Bind(0, input, sample);
  operation.Set(op);
  if (fade_bucket >= 0) {
    // 原版 transparency.frag 输出 base + (layer - base) * opacity。
    // 底色已备份，目标是刚绘完的整组。用反向常量混合保证只读取一张纹理。
    constexpr auto factors = BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_INV_FACTOR,
                                                   BGFX_STATE_BLEND_FACTOR);
    bgfx::setState(kColor | BGFX_STATE_MSAA | factors,
                   0x01010101u * static_cast<unsigned>(fade_bucket));
    bgfx::submit(id, program.handle);
    ++target[id].draws;
    return;
  }
  // 只改主场景 RGB，A 留给视频合成。原版第二次 draw 没有深度附件。
  constexpr uint64_t ink_state =
      BGFX_STATE_WRITE_RGB | BGFX_STATE_MSAA |
      BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_SRC_ALPHA,
                            BGFX_STATE_BLEND_INV_SRC_ALPHA);
  // 舞台电视的四点缩小保留已清为 1 的 alpha，避免上一帧的天空遮罩挖空屏幕。
  const bool stage_screen = id == kStageMonitorA || id == kStageMonitorB;
  const auto write = stage_screen ? BGFX_STATE_WRITE_RGB : kColor;
  Submit(id, program,
         id == kOutline ? ink_state : write | (id == kPresent ? kOver : 0));
}

}  // namespace anydiva
