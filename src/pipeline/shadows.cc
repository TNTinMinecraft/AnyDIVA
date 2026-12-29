#include <algorithm>
#include <cmath>

#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

// 部分独立道具没有角色骨架，只在这种情况下用实际投影批次估计范围。
static ShadowBounds MeshBounds(const StageScene& actors) {
  ShadowBounds result;
  for (const auto& b : actors.batches) {
    if (!b.cast_shadow || b.additive)
      continue;
    for (const auto& m : b.transforms) {
      for (size_t i = 0; i < b.vertices.size(); i += 16) {
        const auto& v = b.vertices[i];
        result.Add(bx::mul(bx::Vec3{v.x, v.y, v.z}, m.data()));
      }
    }
  }
  return result;
}

// 原版 cb1[46..48] 的正交投影覆盖 2.4 米，深度为 0.1 到 20 米。
// 投影原点到光源的距离不因角色、镜头或渲染风格而改变。
void Pipeline::Impl::LightSpace(const StageScene& actors,
                                const float* camera_view,
                                const float* camera_projection, double time) {
  const auto& centers = actors.shadow_centers;
  const auto bounds = centers.empty()
                          ? MeshBounds(actors)
                          : FitShadowCenters(centers, camera_view,
                                             camera_projection, homogeneous);
  const auto& [lo, hi] = bounds;
  if (lo.x > hi.x) {
    shadows = false;
    shadow_anchor.count = 0;
    return;
  }
  const auto& d = params.shadow_direction;
  const bx::Vec3 axis{d[0], d[1], d[2]};
  const auto up =
      std::abs(d[1]) > .998f ? bx::Vec3{0, 0, 1} : bx::Vec3{0, 1, 0};
  shadow_layout =
      LayoutShadows(centers, bounds, shadow_anchor, time, actors.shadow_slots,
                    axis, up, params.shadow_range.value_or(0.f));
  const auto center = shadow_layout.origin;
  const auto radius = shadow_layout.radius;
  const auto light = ShadowViewEye(center, shadow_layout.axis);
  float view[16], proj[16];
  bx::mtxLookAt(view, light, center, up, bx::Handedness::Right);
  bx::mtxOrtho(proj, -radius, radius, -radius, radius, kFtShadowNear,
               kFtShadowFar, 0.f, homogeneous, bx::Handedness::Right);
  if (shadow_layout.split)
    proj[12] -= .5f;
  bx::mtxMul(shadow_vp, view, proj);
  const auto v = shadow_layout.translation;
  for (int i = 0; i < 3; ++i)
    shadow_clip_delta[i] =
        v.x * shadow_vp[i] + v.y * shadow_vp[4 + i] + v.z * shadow_vp[8 + i];
  const bool compact = toon && !opt.Skin(toon);
  // 高档保留原有 MM 紧凑分支。最高档仍受设备尺寸上限约束。
  constexpr int sizes[] = {256, 512, 1024, 2048, 4096};
  int requested_size = sizes[std::clamp(opt.quality.shadow, 0, 4)];
  if (compact && opt.quality.shadow == 3)
    requested_size = 1024;
  shadow_size =
      std::min(requested_size, int(bgfx::getCaps()->limits.maxTextureSize));
  // 全图清白，绘制时在四边各留一个像素。取样矩阵保持完整纹理的坐标系。
  Prepare(kShadow, "Shadow depth and coverage", shadow_size, shadow_size, true,
          shadow_format);
  bgfx::setViewTransform(kShadow, view, proj);
  FilterShadows();
}

// 与原版 pass_shadow 一致，角色读取高斯滤波后的线性深度，舞台读取最小值和腐蚀后的深度。
// 遮罩始终独立在 512² 过滤。最后将其与深度打包，避免增加材质纹理槽。
void Pipeline::Impl::FilterShadows() {
  const auto caps = bgfx::getCaps();
  const auto depth =
      (caps->formats[Format::R32F] & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER)
          ? Format::R32F
          : shadow_format;
  const auto mask =
      (caps->formats[Format::R8] & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER)
          ? Format::R8
          : Format::RGBA8;
  const int n = shadow_size;
  const float pitch = 1.f / n;
  constexpr int side = 512;
  constexpr float half_pixel = .5f / side;
  auto pass = [&](View dst, const char* label, View src, int size,
                  Format::Enum fmt, V op) {
    Prepare(dst, label, size, size, false, fmt);
    aux.Bind(1, target[dst == kShadowStage ? kShadowBox : kShadow].tex);
    Quad(dst, esm, target[src].tex, op);
  };
  // 原版非 SSS 的 NPR 路径只在水平滤波时执行 esm_gauss_ogl 的深度变换。
  pass(kShadowH, "Shadow H", kShadow, n, depth,
       {pitch, 0, 0, float(toon && !opt.Skin(toon))});
  pass(kShadowV, "Shadow V", kShadowH, n, depth, {0, pitch, 0, 0});
  pass(kShadowMin, "Shadow minimum", kShadowV, n / 4, depth,
       {pitch, pitch, 1, 0});
  pass(kShadowErode, "Shadow erosion", kShadowMin, n / 4, depth,
       {3 * pitch, 3 * pitch, 2, 0});
  pass(kShadowMask, "Ground mask", kShadow, side, mask, {0, 0, 3, 0});
  pass(kShadowBox, "Ground mask box", kShadowMask, side, mask,
       {half_pixel, half_pixel, 4, 0});
  pass(kShadowStage, "Stage shadow", kShadowErode, side, shadow_format,
       {0, 0, 5, 0});
}
}  // namespace anydiva
