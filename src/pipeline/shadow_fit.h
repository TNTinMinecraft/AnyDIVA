#ifndef ANYDIVA_SRC_PIPELINE_SHADOW_FIT_H_
#define ANYDIVA_SRC_PIPELINE_SHADOW_FIT_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#include <bx/bounds.h>
#include <bx/math.h>

namespace anydiva::pipeline_detail {

inline constexpr float kFtShadowNear = .1f, kFtShadowFar = 20.f,
                       kFtActorRadius = 1.2f;

// 原版两种画风的投射视点到历史中心均为 9.95 米，即正交深度跨度的一半。
// 投射与接收共用同一视图，不能用只作用于接收端的深度偏置代替。
inline constexpr float kShadowViewDistance =
    (kFtShadowFar - kFtShadowNear) * .5f;

/// 光轴指向光源。死区判定和实际生成投影矩阵时必须使用相同的眼点。
inline bx::Vec3 ShadowViewEye(bx::Vec3 center, bx::Vec3 axis) {
  return bx::add(center, bx::mul(axis, kShadowViewDistance));
}

/// 阴影取景范围以角色骨盆附近的稳定中心计算，避免四肢运动改变每个阴影像素的尺寸。
struct ShadowBounds {
  bx::Vec3 lo{1e6f}, hi{-1e6f};

  /// 将可参与取景的世界坐标加入包围盒。空盒以 lo.x > hi.x 表示。
  void Add(const bx::Vec3& p) {
    lo = bx::min(lo, p);
    hi = bx::max(hi, p);
  }
};

/// 0x58D590 同时缓存每一组的光源位置和目标。目标静止时转动主光也会触发更新。
struct ShadowAnchor {
  struct Frame {
    bx::Vec3 target{0.f}, eye{0.f};
  };

  std::array<Frame, 2> groups{};
  double seconds{};
  size_t count{};
  unsigned slots{};

  /// 在世界空间独立应用 10 cm 死区。失去连续性或换槽后丢弃历史，
  /// 避免跳转、试穿以及换场时把另一人的投影中心带入当前画面。
  void Update(std::span<const bx::Vec3> points, bx::Vec3 axis, double time,
              unsigned mask) {
    constexpr float tolerance = .1f;
    const bool reset = count != points.size() || slots != mask ||
                       time < seconds || time - seconds > .25;
    for (size_t i = 0; i < points.size(); ++i) {
      const auto target = points[i], eye = ShadowViewEye(target, axis);
      auto& prior = groups[i];
      if (reset || bx::distance(eye, prior.eye) > tolerance ||
          bx::distance(target, prior.target) > tolerance)
        prior = {target, eye};
    }
    seconds = time;
    count = points.size();
    slots = mask;
  }
};

/// 左右分区共用同一正交光轴。第二组的投射顶点在世界空间平移，接收点使用等价的裁剪空间平移。
struct ShadowLayout {
  bx::Vec3 origin{0.f}, translation{0.f}, axis{0, 0, 1};
  bx::Vec3 atlas_right{0.f};
  float radius = kFtActorRadius;
  bool split = false;

  /// 原版在 N−2 像素视口中分别绘制左右分区。相对完整贴图的接收矩阵，
  /// 仅投射端需要向中线移动半个纹素，换算到世界空间是半径除以整张贴图宽度。
  bx::Vec3 CasterOffset(bool second, int texture_width) const {
    if (!split)
      return bx::Vec3{0.f};
    const auto inward = bx::mul(atlas_right, radius / float(texture_width));
    return second ? bx::sub(translation, inward) : inward;
  }
};

/// 0x58D9E0 使用本帧第一组到历史均值的垂直光轴距离。两人沿光轴前后错开不会放大投影。
/// 多人和无骨架道具暂时保留包围盒覆盖，避免把未经确认的分组规则套到群舞上。
inline ShadowLayout LayoutShadows(std::span<const std::array<float, 3>> centers,
                                  const ShadowBounds& bounds,
                                  ShadowAnchor& history, double time,
                                  unsigned slots, bx::Vec3 axis, bx::Vec3 up,
                                  float minimum) {
  ShadowLayout result;
  result.axis = axis;
  result.origin = bx::mul(bx::add(bounds.lo, bounds.hi), .5f);
  const float span = bx::distance(bounds.lo, bounds.hi);
  result.radius = std::max(minimum, kFtActorRadius);
  if (centers.empty() || centers.size() > 2) {
    history.count = 0;
    result.radius = std::max(result.radius, .95f + .5f * span);
    return result;
  }

  // 远离镜头的候场演员被剔除时，只保留可见中心，不让另一位参与死区或半径计算。
  const bool pair = centers.size() == 2 && span > 0;
  const auto point = [](const auto& p) { return bx::Vec3{p[0], p[1], p[2]}; };
  const std::array points{pair ? point(centers[0]) : result.origin,
                          point(centers.back())};
  history.Update(std::span(points).first(pair ? 2 : 1), axis, time, slots);
  const auto& [first, second] = history.groups;
  result.origin = first.target;
  result.axis = bx::normalize(bx::sub(first.eye, first.target));
  if (!pair)
    return result;

  const auto average = bx::mul(bx::add(first.target, second.target), .5f);
  const auto offset = bx::sub(points[0], average);
  const float projected = bx::length(bx::cross(offset, axis));
  const float radius = kFtActorRadius + std::max(0.f, projected - .25f);
  if (radius <= 2.f * kFtActorRadius &&
      span < kFtShadowFar - kFtShadowNear - 2.f * kFtActorRadius) {
    result.origin = average;
    const auto eye = bx::mul(bx::add(first.eye, second.eye), .5f);
    result.axis = bx::normalize(bx::sub(eye, average));
    result.radius = std::max(result.radius, radius);
    return result;
  }
  result.split = true;
  result.radius = std::max(result.radius, 2.f * kFtActorRadius);
  // 右手 lookAt 的横轴为 up × (eye - target)。从左侧中心到右侧中心正好跨越半幅。
  result.atlas_right = bx::normalize(bx::cross(up, result.axis));
  result.translation = bx::add(bx::sub(first.target, second.target),
                               bx::mul(result.atlas_right, result.radius));
  return result;
}

/// 两种画风共用单张投影图。离屏角色仍可给画面内的角色投影。
/// 只有明显远离所有可见角色的待场位置才排除在取景之外。没有演员入镜时保留全组的舞台投影。
inline ShadowBounds FitShadowCenters(
    std::span<const std::array<float, 3>> centers, const float* view,
    const float* projection, bool homogeneous) {
  ShadowBounds all;
  for (const auto& p : centers)
    all.Add({p[0], p[1], p[2]});
  constexpr float reach = kFtShadowFar - kFtShadowNear + 2.f * kFtActorRadius;
  if (centers.size() < 2 || bx::distance(all.lo, all.hi) <= reach)
    return all;

  // 待场角色可能位于地下数十米。以两人中点投影会让二者都越过深度边界。
  float vp[16];
  bx::mtxMul(vp, view, projection);
  bx::Plane planes[]{bx::InitNone, bx::InitNone, bx::InitNone,
                     bx::InitNone, bx::InitNone, bx::InitNone};
  bx::buildFrustumPlanes(planes, vp, homogeneous);
  ShadowBounds visible;
  for (const auto& p : centers) {
    const bx::Vec3 center{p[0], p[1], p[2]};
    bool outside = false;
    for (const auto& plane : planes)
      if (bx::distance(plane, center) < -kFtActorRadius) {
        outside = true;
        break;
      }
    if (!outside)
      visible.Add(center);
  }
  if (visible.lo.x > visible.hi.x)
    return all;

  // 最近点始终相对原始可见包围盒计算，不让遍历次序导致连续纳入越来越远的演员。
  auto fit = visible;
  for (const auto& p : centers) {
    const bx::Vec3 center{p[0], p[1], p[2]};
    const auto nearest = bx::max(visible.lo, bx::min(center, visible.hi));
    if (bx::distance(center, nearest) <= reach)
      fit.Add(center);
  }
  return fit;
}

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_SHADOW_FIT_H_
