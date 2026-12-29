#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include <bx/math.h>

#include "animation/rig_math.h"
#include "pipeline/contour.h"
#include "pipeline/skin_diffusion.h"
#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

// 选取当前镜头的光照、可见角色和后处理。阴影资源由 shadows.cc 按画质分配。
void Pipeline::Impl::Start(const float* view, const float* proj,
                           const StageScene* stage, const StageScene* actors,
                           double time, SceneFx* fx) {
  SetProbe();
  float inverse[16];
  bx::mtxInverse(inverse, view);
  eye_position = {inverse[12], inverse[13], inverse[14], flip ? 1.f : -1.f};
  SampleFx(time, fx,
           {{inverse[12], inverse[13], inverse[14]},
            {inverse[0], inverse[1], inverse[2]},
            {inverse[4], inverse[5], inverse[6]},
            {-inverse[8], -inverse[9], -inverse[10]},
            2.f * std::atan(1.f / proj[5]),
            stage,
            actors,
            actors != nullptr,
            toon ? params.npr[1][2] : 1.f});
  clip = params.clip_plane;
  for (int k = 0; k < 3; ++k) {
    float c = params.reflect_diffuse[k] + params.reflect_ambient[k];
    reflection_color[k] = c > 0 ? std::clamp(c, .1f, 2.f) : 1.f;
  }
  const auto visible = [&](const SceneBatch& batch) {
    return !batch.transforms.empty() &&
           (batch.is_prop ? opt.props : opt.characters);
  };
  const bool cast = actors && std::any_of(actors->batches.begin(),
                                          actors->batches.end(), visible);
  bool proxy =
      stage && std::any_of(stage->batches.begin(), stage->batches.end(),
                           [&](const SceneBatch& b) {
                             return !b.transforms.empty() && b.reflection_only;
                           });
  // DSC 可能只关闭投影。保留角色散射、描边和反射，跳过没有投影物的阴影图及其滤波。
  shadows = cast && opt.shadow && !params.script.shadow_off &&
            std::any_of(actors->batches.begin(), actors->batches.end(),
                        [&](const SceneBatch& b) {
                          return visible(b) && CastsShadow(b);
                        });
  // 舞台代理可能由 A3DA 临时隐藏。没有镜面来源时跳过空的绘制及模糊。
  const bool mirror_cast =
      cast && params.AllowsActorReflection(opt.reflect == 1);
  reflections = stage && (mirror_cast || proxy) && opt.reflect != 2 &&
                (opt.reflect == 1 || params.reflection || water_uv[1] > 0 ||
                 std::any_of(stage->batches.begin(), stage->batches.end(),
                             [](const SceneBatch& b) {
                               return !b.reflection_only &&
                                      !b.transforms.empty() &&
                                      b.material.shader == "FLOOR";
                             }));
  skin_scale = skin_amount = 0;
  // MM 的 nonsss 眼白仍使用距离相关的散射系数，不要求分配 SSS 缓冲。
  if (cast && (toon || opt.Skin(toon))) {
    rig::Vec camera{eye_position[0], eye_position[1], eye_position[2]};
    rig::Vec aim{interest[0], interest[1], interest[2]}, nearest = aim;
    float closest = 1e20f;
    for (const auto& body : actors->lead_centers) {
      rig::Vec center{body[0], body[1], body[2]};
      float d = rig::Length2(center - camera);
      if (d < closest) {
        closest = d;
        nearest = center;
      }
    }
    if (rig::Length2(nearest - aim) > 1.25f * 1.25f)
      aim = nearest;
    float distance = std::max(.25f, rig::Length(aim - camera));
    float field = std::max(.25f, 5.f / std::abs(proj[5]));
    skin_scale = 1.f / std::clamp(distance * field, .25f, 100.f);
    skin_amount = std::clamp(4.8f * (skin_scale - .02f), 0.f, .6f);
  }
  // NPR1 与 NPR1 nonsss 的区分来自画质设置，不能由远近镜头切换。
  sss = cast && opt.Skin(toon) && (toon || skin_amount > 0);
  // 演员暂时隐藏不改变场景的轮廓开关。显式关闭角色加载时才省去空绘制。
  outline = opt.contour && actors && params.DrawContour(toon);
  contour_threshold = ContourThreshold(view[6]);
  // 原版在固定曝光期间仍写历史。是否应用自动倍率由当前色调映射单独决定。
  measure = opt.automatic;
  // 取景剔除与测光共用本帧相机，切镜和固定视角时一同更新。
  bx::mtxMul(view_projection, view, proj);
  Prepare(kOpaque, "HDR opaque + normals", w, h, true);
  Prepare(kTransparent, "HDR transparent", w, h);
  bgfx::setViewTransform(kOpaque, view, proj);
  bgfx::setViewTransform(kTransparent, view, proj);
  PrepareFaceMeter(actors, view, proj);
  dof = opt.dof == 1 || (opt.dof == 0 && params.dof_ratio > 0);
  if (shadows)
    LightSpace(*actors, view, proj, time);
  else
    shadow_anchor.count = 0;
  if (sss) {
    Prepare(kScatter, "SSS irradiance", w, h, true);
    bgfx::setViewTransform(kScatter, view, proj);
    Image(kScatterCopy, "SSS copy", kScatter, 640, 360, 3, 0, 0);
    auto weights = SkinWeights(skin_scale);
    Prepare(kScatterDown, "SSS downsample", 320, 180);
    bgfx::setUniform(skin_kernel.handle, weights.data(), 36);
    Quad(kScatterDown, diffusion, target[kScatterCopy].tex,
         {1.f / 640, 1.f / 360, 0, 0});
    Prepare(kScatterBlur, "SSS diffusion", 320, 180);
    bgfx::setUniform(skin_kernel.handle, weights.data(), 36);
    Quad(kScatterBlur, diffusion, target[kScatterDown].tex,
         {1.f / 320, 1.f / 180, 1, 0});
  }
  if (reflections) {
    // 档位控制镜面目标尺寸，模糊与采样使用同一像素网格。
    constexpr int widths[] = {64, 128, 256, 512, 1024};
    const int width = widths[std::clamp(opt.quality.reflection, 0, 4)];
    Prepare(kMirror, "Planar reflection", width, width / 2, true);
    bgfx::setViewMode(kMirror, bgfx::ViewMode::Sequential);
    bgfx::setViewTransform(kMirror, view, proj);
    Image(kMirrorBlur, "Reflection blur", kMirror, width, width / 2, 2, 1, 1);
  }
}

void Pipeline::Impl::SetProbe() {
  auto next = params.probe ? params.probe : IblProbe::Neutral();
  if (resident == next)
    return;
  std::array<TextureId, 5> fresh;
  for (auto& t : fresh)
    t = BGFX_INVALID_HANDLE;
  for (size_t i = 0; i < fresh.size(); ++i) {
    auto& src = next->cubes[i];
    bgfx::TextureInfo info{};
    bgfx::calcTextureSize(info, src.size, src.size, 1, true, true, 1,
                          Format::RGBA16F);
    if (info.storageSize == src.rgba16f.size() && src.size)
      fresh[i] = bgfx::createTextureCube(
          src.size, true, 1, Format::RGBA16F, kClampUv | BGFX_SAMPLER_W_CLAMP,
          bgfx::copy(src.rgba16f.data(), info.storageSize));
    if (!bgfx::isValid(fresh[i])) {
      for (auto t : fresh)
        if (bgfx::isValid(t))
          bgfx::destroy(t);
      throw std::runtime_error("Invalid IBL cubemap");
    }
  }
  if (resident)
    for (auto t : environment)
      bgfx::destroy(t);
  resident = next;
  environment = fresh;
}

}  // namespace anydiva
