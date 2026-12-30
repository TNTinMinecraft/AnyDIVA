#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

namespace {
// 只在可渲染、可读取的 RGBA8 上启用环雾。本项目的 bgfx GL 实现不标记 TEXTURE_VERTEX，
// 但桌面目标编译的是带显式顶点采样的 GLSL 4.30。其余后端仍以各自的能力位为准。
bool SupportsFogDensity() {
  const auto flags = bgfx::getCaps()->formats[Format::RGBA8];
  const auto required =
      BGFX_CAPS_FORMAT_TEXTURE_2D | BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER;
  const bool vertex = (flags & BGFX_CAPS_FORMAT_TEXTURE_VERTEX) ||
                      bgfx::getRendererType() == bgfx::RendererType::OpenGL;
  return (flags & required) == required && vertex;
}
}  // namespace

TextureId Pipeline::Impl::FxTexture(
    const std::shared_ptr<const SceneImage>& image, ParticleUpload* prepared) {
  if (!image || image->cube)
    return white;
  auto& slot = fx_textures[image.get()];
  if (slot.source.expired()) {
    slot.image.UploadMaterial(*image,
                              prepared ? prepared->Buffer(*image) : nullptr);
    slot.source = image;
  }
  return slot.image ? slot.image.Get() : white;
}

// 同一场次可能同时启用多组发射器。按实际首批发射时刻摊开上传，避免首次绘制时
// 集中生成 mip 和创建纹理。跳转直接落在效果中间时优先保证可见批次，不推迟或丢弃粒子。
void Pipeline::Impl::CacheParticles(double time, ParticleUpload& prepared) {
  for (const auto& batch : particles.batches) {
    FxTexture(batch.image, &prepared);
    FxTexture(batch.second, &prepared);
  }
  if (prefetched_particle)
    return;
  for (const auto& cue : prepared.Upcoming(time, 1.5)) {
    if (fx_textures.contains(cue.image.get()) || !prepared.Buffer(*cue.image))
      continue;
    if (std::max(cue.image->width, cue.image->height) >
        bgfx::getCaps()->limits.maxTextureSize)
      continue;
    FxTexture(cue.image, &prepared);
    prefetched_particle = true;
    break;
  }
}

// 原版用 density_offset 清底。雾点以普通 alpha 覆盖写 RGB，材质仅在顶点阶段读取 R。
// bgfx 按 view ID 执行。即使 DrawFx 最后提交，kFogDensity 也在阴影和主场景之前完成。
void Pipeline::Impl::PrepareFogRing() {
  const int side = FogRingFrame::kSide;
  Prepare(kFogDensity, "FT fog density", side, side, false, Format::RGBA8);
  const uint32_t gray = uint32_t(std::clamp(ring.bias, 0.f, 1.f) * 255 + .5f);
  bgfx::setViewClear(kFogDensity, BGFX_CLEAR_COLOR, gray * 0x01010100u | 0xffu);
  bgfx::touch(kFogDensity);
  ring_active = true;
}

void Pipeline::Impl::SampleFx(double time, SceneFx* fx,
                              const FxCamera& camera) {
  particles.Clear();
  weather.Clear();
  splash.Clear();
  ring.Clear();
  ring_active = false;
  particle_stats = {};
  contacts = water_draws = 0;
  water_uv = {};
  std::erase_if(fx_textures,
                [](auto& entry) { return entry.second.source.expired(); });
  if (!fx)
    return;
  particle_stats = fx->particles.GetStats();
  if (opt.particles) {
    fx->particles.Sample(time, camera, particles);
    CacheParticles(time, fx->uploads);
  }
  if (camera.stage && opt.weather) {
    const bool density_pass = SupportsFogDensity();
    fx->weather.Sample(time, camera, weather, density_pass ? &ring : nullptr);
    if (opt.fog && ring.points.active && params.height_fog.density > .0001f)
      PrepareFogRing();
  }
  if (camera.stage && opt.water) {
    if (auto* surface = fx->water.Sample(time, camera, splash)) {
      waves.Update(surface->map);
      water_uv = {0, surface->scale, surface->x, surface->z};
      contacts = surface->contacts;
    }
  }
}

uint64_t Pipeline::Impl::FxBlendState(FxBlend blend) {
  constexpr uint64_t add = BGFX_STATE_BLEND_FUNC_SEPARATE(
      BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_ONE,
      BGFX_STATE_BLEND_INV_DST_ALPHA, BGFX_STATE_BLEND_ONE);
  switch (blend) {
    case FxBlend::kAdd:
      return add;
    case FxBlend::kSubtract:
      return add | BGFX_STATE_BLEND_EQUATION_SEPARATE(
                       BGFX_STATE_BLEND_EQUATION_REVSUB,
                       BGFX_STATE_BLEND_EQUATION_ADD);
    case FxBlend::kMultiply:
      return BGFX_STATE_BLEND_FUNC_SEPARATE(
          BGFX_STATE_BLEND_DST_COLOR, BGFX_STATE_BLEND_ZERO,
          BGFX_STATE_BLEND_ZERO, BGFX_STATE_BLEND_ONE);
    case FxBlend::kScreen:
      return BGFX_STATE_BLEND_FUNC_SEPARATE(
          BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_COLOR,
          BGFX_STATE_BLEND_INV_DST_ALPHA, BGFX_STATE_BLEND_ONE);
    case FxBlend::kOpaque:
      return 0;
    default:
      return kOver;
  }
}

void Pipeline::Impl::DrawFx(const float* view, const float* proj) {
  struct Range {
    const FxBatch* batch;
    View pass;
    uint32_t first, count;
  };

  std::vector<Range> draws;
  uint32_t nv = 0, ni = 0;
  bool cutout_ready = false;
  auto collect = [&](View id, const char* name, FxFrame& frame) {
    if (!frame.active && frame.batches.empty() && !frame.skipped)
      return;
    if (id != kFogDensity)
      Prepare(id, name, w, h);
    bgfx::setViewTransform(id, view, proj);
    for (auto& b : frame.batches) {
      size_t n = b.vertices.size();
      size_t count = b.indices.empty() ? n / 4 * 6 : b.indices.size();
      if (!n || !count)
        continue;
      if (n + nv > 1048576 || count + ni > 3145728 || count % 3 ||
          (b.indices.empty() && n % 4) ||
          std::any_of(b.indices.begin(), b.indices.end(),
                      [n](uint32_t i) { return i >= n; })) {
        ++frame.skipped;
        continue;
      }
      // 原版 GLITTER_ALPHA_TEST 早于 NPR，复用不透明场景颜色和深度，不改法线。
      // 透明粒子维持原始批次次序。两类共用一次动态缓冲上传。
      View pass = id;
      if (id == kParticleFx && b.depth_write && b.blend == FxBlend::kOpaque) {
        pass = kParticleCutout;
        if (!cutout_ready) {
          cutout_ready = true;
          Prepare(pass, "Particle cutout", w, h);
          bgfx::setViewTransform(pass, view, proj);
        }
      }
      draws.push_back({&b, pass, ni, uint32_t(count)});
      nv += uint32_t(n);
      ni += uint32_t(count);
    }
  };
  if (ring_active)
    collect(kFogDensity, "FT fog density", ring.points);
  collect(kWeatherFx, "Weather", weather);
  collect(kSplashFx, "Water splash", splash);
  collect(kParticleFx, "Particles", particles);
  if (draws.empty())
    return;
  if (!bgfx::isValid(fx_vertices)) {
    fx_vertices = bgfx::createDynamicVertexBuffer(nv, fx_layout,
                                                  BGFX_BUFFER_ALLOW_RESIZE);
    fx_indices = bgfx::createDynamicIndexBuffer(
        ni, BGFX_BUFFER_INDEX32 | BGFX_BUFFER_ALLOW_RESIZE);
    if (!bgfx::isValid(fx_vertices) || !bgfx::isValid(fx_indices))
      throw std::runtime_error("FX buffer allocation failed");
  }
  auto vb = bgfx::alloc(nv * sizeof(FxVertex));
  auto ib = bgfx::alloc(ni * sizeof(uint32_t));
  auto out = reinterpret_cast<uint32_t*>(ib->data);
  uint32_t base = 0;
  for (auto& draw : draws) {
    auto& b = *draw.batch;
    std::memcpy(vb->data + base * sizeof(FxVertex), b.vertices.data(),
                b.vertices.size() * sizeof(FxVertex));
    if (b.indices.empty()) {
      for (uint32_t i = 0; i < b.vertices.size(); i += 4)
        for (unsigned k : {0, 1, 2, 2, 1, 3})
          *out++ = base + i + k;
    } else
      for (auto index : b.indices)
        *out++ = base + index;
    base += uint32_t(b.vertices.size());
  }
  bgfx::update(fx_vertices, 0, vb);
  bgfx::update(fx_indices, 0, ib);
  for (auto& draw : draws) {
    auto& b = *draw.batch;
    bgfx::setVertexBuffer(0, fx_vertices, 0, nv);
    bgfx::setIndexBuffer(fx_indices, draw.first, draw.count);
    // 环雾密度点的边缘要钳制到同侧纹素。普通粒子的图集仍允许 UV 重复。
    const uint32_t sampling = draw.pass == kFogDensity
                                  ? kClampUv | BGFX_SAMPLER_MIN_ANISOTROPIC |
                                        BGFX_SAMPLER_MAG_ANISOTROPIC
                                  : 0;
    diffuse.Bind(0, FxTexture(b.image), sampling);
    second_map.Bind(1, FxTexture(b.second), 0);
    // fs_fx 在运行时才判断是否为叶片，Metal 要求每次绘制都绑定声明的采样器。
    irradiance.Bind(8, environment[0], kClampUv | BGFX_SAMPLER_W_CLAMP);
    gloss_map[0].Bind(9, environment[1], kClampUv | BGFX_SAMPLER_W_CLAMP);
    fx_space.Set({float(b.screen), 1, 0, 0});
    if (b.leaf) {
      eye.Set(eye_position);
      light_dir.Set(Vec(params.stage.direction));
      key.Set(Vec(params.stage.diffuse, float(opt.ibl)));
      lamp_spec.Set(Vec(params.stage.specular));
      env_back.Set(Vec(resident->colors[0]));
    }
    fx_mode.Set({b.leaf     ? -2.f
                 : b.second ? float(b.combine)
                            : -1.f,
                 b.cutoff, float(b.fog), float(b.blend)});
    const auto& f = b.fog == 2 ? params.height_fog : params.depth_fog;
    const auto range = b.fog == 2 ? f.HeightRange() : f.DepthRange();
    fog.Set({range.start, range.inverse_range,
             opt.fog && b.fog ? f.density : 0.f, 0});
    fog_color.Set(Vec(f.color));
    uint64_t state = kColor | BGFX_STATE_MSAA | FxBlendState(b.blend);
    if (b.depth_test)
      state |= BGFX_STATE_DEPTH_TEST_GEQUAL;
    if (b.depth_write)
      state |= BGFX_STATE_WRITE_Z;
    Submit(draw.pass, fx_program, state);
  }
}

}  // namespace anydiva
