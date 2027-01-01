#include <algorithm>
#include <stdexcept>

#include "pipeline/state.h"
#include "platform/native_window.h"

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

ScreenTriangle::ScreenTriangle() {
  bgfx::VertexLayout layout;
  layout.begin()
      .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
      .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
      .end();
  const bool flip = bgfx::getCaps()->originBottomLeft;
  const float v0 = flip ? 0.f : 1.f, v1 = flip ? 2.f : -1.f;
  const float vertices[][5] = {
      {-1, -1, 0, 0, v0}, {3, -1, 0, 2, v0}, {-1, 3, 0, 0, v1}};
  handle = bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)),
                                    layout);
  if (!bgfx::isValid(handle))
    throw std::runtime_error("Screen triangle allocation failed");
}

void Target::Clear() noexcept {
  if (bgfx::isValid(fb))
    bgfx::destroy(fb);
  fb = BGFX_INVALID_HANDLE;
  tex = aux = depth = BGFX_INVALID_HANDLE;
  borrowed = false;
}

void Target::Create(View id, int w, int h, Format::Enum format, bool z,
                    int samples, Target* shared) {
  // 切换抗锯齿或预览通道时，即使尺寸未变也可能需要保留独立纹理。
  if (width != w || height != h || borrowed != bool(shared) ||
      (shared && tex.idx != shared->tex.idx))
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
    // MM 轮廓合成只写颜色。MLAA 的边缘目标本身也没有深度附件。
    if (id != kOutline)
      depth_buffer = shared->depth;
    const TextureId attachments[]{primary, depth_buffer};
    fb = bgfx::createFrameBuffer(bgfx::isValid(depth_buffer) ? 2 : 1,
                                 attachments, false);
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
  borrowed = shared != nullptr;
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
  const auto area = platform::ContentViewport(width, height);
  const int nw = area.width, nh = area.height;
  x = area.x;
  y = area.y;
  // Bound the extra HDR and multisample allocations on large desktops.
  int next = opt.scale;
  const int limit = bgfx::getCaps()->limits.maxTextureSize;
  // 100% 且超采样为 1x 时逐像素对应视口，避免 1080 行先补到 1088 再缩回。
  auto scaled = [&](int n) { return opt.quality.RenderPixels(n, next); };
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
#ifdef __ANDROID__
  SDL_Log("3D scene %dx%d -> viewport %dx%d (%d%%, SSAA %.1fx)", w, h,
          out_w, out_h, opt.quality.percent, 1. + scale * .5);
#endif
  requested = msaa = samples;
  held_pixel = false;
  exposure_history.valid = false;
  averaged_history = kCount;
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
  // 首先把 SSS 颜色复制到 kScatterCopy，之后主场景才会覆盖这两张纹理。
  // 当前饰件的两套裁剪规则仍有差异，主场景保留自己的深度清除。
  Target* owner = nullptr;
  if (shared || (id == kScatter &&
                 ReuseScatter(msaa, inspecting, overview, selected)))
    owner = &target[kOpaque];
  else if (id == kResolve && ReuseEdges(opt.aa, inspecting, overview, selected))
    owner = &target[kEdges];
  const int samples = UsesSceneSamples(id) ? msaa : 1;
  t.Create(id, std::max(1, width), std::max(1, height), format, z, samples,
           owner);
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
  bgfx::setVertexBuffer(0, screen_triangle.handle);
  source.Bind(0, input, SourceSampler(id, opt.aa));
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
