#include "pipeline/shadow_fit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace anydiva::pipeline_detail;
using Point = std::array<float, 3>;

// 使用和播放器一致的右手系、反向深度投影。两种 NDC 范围分别覆盖 OpenGL 和 Direct3D。
void CheckProjection(bool homogeneous) {
  float view[16], proj[16];
  bx::mtxLookAt(view, {-.285202f, 1.6f, 3.34723f}, {0, 1.191327f, 0}, {0, 1, 0},
                bx::Handedness::Right);
  bx::mtxProj(proj, .338654f * 57.29578f, 16.f / 9.f, 6000.f, .05f, homogeneous,
              bx::Handedness::Right);
  auto fit = [&](const auto& points) {
    return FitShadowCenters(points, view, proj, homogeneous);
  };

  // PV268 第 120 秒的两个真实投影中心。后一位演员在镜头之外约 50 米。
  const Point lead{-.226393f, .620519f, .0514994f},
      queued{-.476333f, -49.5206f, -.147751f};
  std::array pair{lead, queued};
  for (int order = 0; order < 2; ++order) {
    auto bounds = fit(pair);
    if (bounds.lo.y != lead[1] || bounds.hi.y != lead[1] ||
        bx::distance(bounds.lo, bounds.hi) != 0)
      throw std::runtime_error("PV268 waiting actor expanded the projector");
    std::reverse(pair.begin(), pair.end());
  }

  // 近处离屏演员仍可向可见人物投影。远处和近处都入镜时，也不得丢弃远处演员。
  const Point neighbor{3, 1, 0}, distant{4, -5, -50};
  auto near = fit(std::array{lead, queued, neighbor});
  if (near.hi.x != neighbor[0] || near.lo.y != lead[1])
    throw std::runtime_error("nearby off-camera caster excluded");
  auto far = fit(std::array{lead, distant});
  if (far.lo.z != distant[2])
    throw std::runtime_error("distant visible actor excluded");

  // 摄影机只拍舞台时不应抹去本来可落在舞台上的离屏投影。
  auto stage = fit(std::array{Point{0, 50, 0}, queued});
  if (stage.hi.y != 50 || stage.lo.y != queued[1])
    throw std::runtime_error("off-camera cast lost its stage projection");
}

// 双人沿光轴错开不应占用额外横向空间。分区后两个投影中心分别指向 1/4、3/4。
void CheckLayout() {
  const bx::Vec3 light{0, 0, 1}, up{0, 1, 0};
  auto layout = [&](Point other, bool include = true) {
    std::array points{Point{0, 1, 0}, other};
    ShadowBounds bounds;
    bounds.Add({0, 1, 0});
    if (include)
      bounds.Add({other[0], other[1], other[2]});
    ShadowAnchor history;
    return LayoutShadows(points, bounds, history, 0, 3, light, up, 0);
  };
  auto shared = layout({0, 1, 6});
  if (shared.split || shared.radius != kFtActorRadius ||
      layout({0, -49, 0}, false).split)
    throw std::runtime_error(
        "Projector enlarged along light axis or used an excluded actor");
  auto split = layout({6, 2, 1});
  auto shifted = bx::sub(bx::add({6, 2, 1}, split.translation), split.origin);
  if (!split.split || split.radius != 2 * kFtActorRadius ||
      bx::distance(shifted, {split.radius, 0, 0}) > 1.e-5f)
    throw std::runtime_error(
        "Split projector lost relative depth or atlas center");
  for (const int size : {1024, 2048}) {
    const float texels = size / (2.f * split.radius);
    const auto left = bx::mul(split.CasterOffset(false, size), texels);
    const auto right = bx::mul(
        bx::sub(split.CasterOffset(true, size), split.translation), texels);
    if (bx::distance(left, {.5f, 0, 0}) > .0002f ||
        bx::distance(right, {-.5f, 0, 0}) > .0002f ||
        bx::length(shared.CasterOffset(false, size)) != 0.f)
      throw std::runtime_error(
          "Atlas viewport shifted caster depth or used the wrong half-texel");
  }
}

/// 低幅待机动作不能每帧漂移投影。跳转、阵容变化和大幅位移必须立即跟随。
static void CheckAnchor() {
  ShadowAnchor anchor;
  auto track = [&](float x, double time, unsigned mask = 1,
                   bx::Vec3 light = {0, 0, 1}) {
    std::array one{bx::Vec3{x, 0, 0}};
    anchor.Update(one, light, time, mask);
    return anchor.groups.front().target.x;
  };
  if (track(1, 0) != 1 || track(1.08f, .016) != 1 ||
      track(1.12f, .032) != 1.12f || track(1.11f, .0) != 1.11f ||
      track(1.12f, 4) != 1.12f || track(1.13f, 4, 2) != 1.13f ||
      track(1.14f, 4.016) != 1.14f ||
      track(1.15f, 4.032, 1, {1, 0, 0}) != 1.15f)
    throw std::runtime_error(
        "shadow anchor history leaked across time or cast changes");
}

/// 用同一历史中心验证两帧 GPU 常量。分别移动演员，确保半径响应第一组而非包围盒对角线。
void CheckPairHistory() {
  ShadowAnchor history;
  const bx::Vec3 light{.41250196f, .57472098f, .70678002f};
  auto sample = [&](Point a, Point b, double time) {
    ShadowBounds bounds;
    for (auto p : {a, b})
      bounds.Add({p[0], p[1], p[2]});
    return LayoutShadows(std::array{a, b}, bounds, history, time, 3, light,
                         {0, 1, 0}, 0);
  };
  const bx::Vec3 center{-.0472f, .8091f, .3106f};
  sample({1.5028f, .8291f, 1.2806f}, {-1.5972f, .7891f, -.6594f}, 0);
  auto first = sample({1.472802f, .828416f, 1.246776f},
                      {-1.570923f, .805726f, -.677167f}, .016);
  auto next = sample({1.483748f, .827783f, 1.247933f},
                     {-1.660401f, .811069f, -.706584f}, .032);
  if (first.split || next.split ||
      bx::distance(first.origin, center) > 1.e-5f ||
      bx::distance(next.origin, center) > 1.e-5f ||
      std::abs(first.radius - 2.174707f) > .001f ||
      std::abs(next.radius - 2.183009f) > .001f)
    throw std::runtime_error(
        "The two-group radius no longer matches the GPU receivers");
  auto moved =
      sample({1.483748f, .827783f, 1.247933f}, {-2.1f, .8f, -.7f}, .048);
  if (bx::distance(history.groups[0].target, {1.5028f, .8291f, 1.2806f}) >
          1.e-5f ||
      history.groups[1].target.x != -2.1f || moved.origin.x == next.origin.x)
    throw std::runtime_error("One group moved the other group's anchor");
}

/// 对照 Scene 的眼点与投影中心，统一到 [0, 1] 的实际纹理深度。
void CheckShadowDepth(bool homogeneous) {
  const bx::Vec3 center{-.06915638f, .8179695f, .02957689f};
  const auto eye =
      ShadowViewEye(center, bx::normalize(bx::Vec3{1.f, 1.f, 2.f}));
  float view[16], proj[16], vp[16];
  bx::mtxLookAt(view, eye, center, {0, 1, 0}, bx::Handedness::Right);
  bx::mtxOrtho(proj, -1.2f, 1.2f, -1.2f, 1.2f, kFtShadowNear, kFtShadowFar, 0.f,
               homogeneous, bx::Handedness::Right);
  bx::mtxMul(vp, view, proj);
  const float z =
      center.x * vp[2] + center.y * vp[6] + center.z * vp[10] + vp[14];
  const float depth = homogeneous ? .5f * (1.f + z) : z;
  if (std::abs(bx::distance(eye, center) - 9.95f) > 2.e-6f ||
      std::abs(depth - .4949749f) > 1.e-6f)
    throw std::runtime_error("Shadow centre differs from original projection");
}
}  // namespace

int main() {
  try {
    CheckShadowDepth(false);
    CheckShadowDepth(true);
    CheckAnchor();
    CheckPairHistory();
    CheckLayout();
    CheckProjection(false);
    CheckProjection(true);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
