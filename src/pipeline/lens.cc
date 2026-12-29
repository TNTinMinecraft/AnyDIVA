#include <algorithm>
#include <cmath>

#include <bx/math.h>

#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

void Pipeline::Impl::ConfigureLens(const float* view, const float* proj,
                                   const StageScene* stage,
                                   const Geometry* geometry) {
  focal_scale = std::abs(proj[5]);
  sun_center = {};
  const auto& sun = params.sun;
  if (!stage || !opt.lens || sun.diffuse == RGB{} || sun.direction == RGB{} ||
      (stage->sun_image < 0 && stage->halo_image < 0))
    return;
  float vp[16];
  bx::mtxMul(vp, view, proj);
  V position = Vec(sun.direction, 1), clip_point{};
  bx::vec4MulMtx(clip_point.data(), position.data(), vp);
  float distance = clip_point[3];
  if (distance <= .05f)
    return;
  float dx = clip_point[0] / distance, dy = clip_point[1] / distance;
  float edge = std::max(std::abs(dx), std::abs(dy));
  if (edge > 3 || (edge > 1 && stage->halo_image < 0))
    return;
  float d = 0;
  for (int i = 0; i < 3; ++i)
    d += std::pow(eye_position[i] - position[i], 2.f);
  // 7011 Draw 217、7813 Draw 186、7943 Draw 156 的实际太阳半径为大范围可见性探测的 55%。
  const float radius = .55f * .0273174f * std::sqrt(d) / distance;
  sun_center = {dx, dy, distance, eye_position[3]};
  sun_radius = {radius * std::abs(proj[0]), radius * focal_scale, float(h) / w,
                1.7f / focal_scale};
  auto image = [&](int id) {
    return id >= 0 && size_t(id) < geometry->images_.size() &&
                   geometry->images_[id]
               ? geometry->images_[id].Get()
               : black.Get();
  };
  lens_maps[0] = image(stage->sun_image);
  lens_maps[1] = image(stage->halo_image);
  lens_maps[2] = image(stage->streak_image);
  lens_maps[3] = image(stage->ghost_image);
  for (int i = 0; i < 3; ++i)
    sun_light[i] = sun.diffuse[i] * 729.66623f;
  sun_light[3] = float(stage->sun_image >= 0 && edge <= 1);
  float light = std::max(0.f, 1.1f - .5f * std::hypot(dx, dy));
  flare = {
      2 * params.flare[0] * std::clamp(1.f - (edge - 1.f) * .48f, 0.f, 1.f),
      edge <= 1 ? 2 * params.flare[1] : 0.f,
      edge <= 1 && stage->ghost_image >= 0 ? params.flare[2] * light : 0.f, 0};
  constexpr float offset[] = {-.7f, -.3f, .35f,  .5f,  -.45f, -.8f,
                              .2f,  .41f, -.17f, -.1f, .06f,  .1f,
                              .14f, .04f, -.13f, -.22f};
  constexpr float size[] = {1.3f, 1.5f, 1.f,  1.1f, 2.5f, .8f, .5f, .5f,
                            .7f,  .4f,  .35f, .5f,  .4f,  .3f, .6f, .4f};
  constexpr float transmission[] = {.8f, 1,   1,   1,   .4f, .5f, .8f, .8f,
                                    .6f, .7f, .8f, .7f, .8f, .7f, .6f, .8f};
  for (int k = 0; k < 16; ++k)
    ghost_shapes[k] = {offset[k], (.02f + .03f * light * light) * size[k],
                       transmission[k], float(k % 4)};
}

void Pipeline::Impl::LensPass(View src) {
  auto draw_lens = [&](View id, TextureId visible, float op) {
    aux.Bind(1, target[kOpaque].aux, kClampUv | BGFX_SAMPLER_POINT);
    sun_map.Bind(2, lens_maps[0]);
    ghost_map.Bind(5, lens_maps[3]);
    sun_mask.Bind(6, visible);
    center.Set(sun_center);
    extent.Set(sun_radius);
    sun_color.Set(sun_light);
    flares.Set(flare);
    bgfx::setUniform(ghost_shape.handle, ghost_shapes, 16);
    Quad(id, lens, target[src].tex, {0, 0, op, 0});
  };
  Prepare(kVisibility, "Sun visibility", 1, 1);
  draw_lens(kVisibility, white, 0);
  Prepare(kLens, "Sun + lens ghosts", w, h);
  draw_lens(kLens, target[kVisibility].tex, 1);
}

}  // namespace anydiva
