#ifndef ANYDIVA_SRC_PHYSICS_PHYSICS_DISPLAY_H_
#define ANYDIVA_SRC_PHYSICS_PHYSICS_DISPLAY_H_

#include <algorithm>
#include <cmath>
#include <span>

#include "animation/rig_math.h"
#include "physics/physics_collision.h"

namespace anydiva::rig::physics_detail {

// 接触解算在世界空间进行。残差低于 0.01 毫米时停止迭代。
// 显示时才补偿超过 1 毫米的穿入，略去不影响外观的浮点抖动。
constexpr float kContactTolerance2 = 1.e-10f;
constexpr float kDisplayGap = .001f;
constexpr float kDisplayGap2 = kDisplayGap * kDisplayGap;

/// 在定长球面上沿接触切平面滑动，返回相对父节点的偏移，单位为米。
/// 切向分量退化时无法判定向哪一侧脱离，保留原偏移并返回 false。
inline bool SlideEndpoint(Vec offset, Vec normal, float height, float radius,
                          Vec& result) {
  Vec tangent = offset - normal * Dot(offset, normal);
  if (Length2(tangent) < 1.e-12f)
    return false;
  height = std::clamp(height, -radius, radius);
  float side2 = std::max(0.f, radius * radius - height * height);
  result = normal * height + tangent * std::sqrt(side2 / Length2(tangent));
  return true;
}

/// 横向缝合只能在静止宽度附近微调。原姿态已被拉长时，不再明显加剧分离。
inline bool PreservesWidth(Vec original, Vec corrected, Vec neighbor,
                           float rest) {
  float allowed =
      std::max(Length(original - neighbor) + kDisplayGap, rest * 1.025f);
  return Length2(corrected - neighbor) <= allowed * allowed;
}

/// 接触重新定位只允许改善或保留现有舞台间隙，不能把衣物推入布景。
inline bool ClearsStage(std::span<const Collider> shapes, Vec original,
                        Vec corrected, float radius) {
  for (const auto& shape : shapes) {
    Vec after, before{};
    if (!shape.Correction(corrected, radius, after))
      continue;
    shape.Correction(original, radius, before);
    if (Length2(after) > std::max(kDisplayGap2, Length2(before)))
      return false;
  }
  return true;
}

/// CLS 在原始角度投影之后，布点可能再次进入身体。这里仅计算显示位置，
/// 不覆盖 60 Hz 积分、检查点或 OPD。直接借用本帧的三组碰撞体。
struct ClothContact {
  std::span<const Collider> shapes;
  float radius;
  std::span<const Collider> solids{}, attached{};

  bool Empty() const {
    return solids.empty() && attached.empty() && shapes.empty();
  }

  /// 返回最深接触的修正向量，保留 CLS 对胶囊轴心和非单位平面法向的特殊处理。
  Vec Depth(Vec p) const {
    Vec best{};
    // 同深度时沿用固定舞台、挂接舞台、角色的首次命中顺序。
    for (auto group : {solids, attached, shapes})
      for (const auto& body : group) {
        Vec next = p;
        if (body.PushCloth(next, radius) && Length2(next - p) > Length2(best))
          best = next - p;
      }
    return best;
  }

  /// 围绕已更新的上邻求解，保持本帧实际边长。每轮只接受更浅的候选。
  /// 投影前将偏移限制在四分之一段长和 12 毫米以内，避免深度夹击时跨到碰撞体另一侧。
  Vec Fit(Vec original, Vec above, Vec edge, Vec& delta) const {
    float span = Length(edge);
    if (span <= Collider::kEps)
      return original;
    float bound = std::min(.25f * span, .012f);
    Vec end = above + Unit(original - above, Unit(edge)) * span;
    delta = Depth(end);
    for (int pass = 0; pass < 3 && Length2(delta) > kContactTolerance2;
         ++pass) {
      Vec offset = end - above, normal = Unit(delta), slide;
      if (!SlideEndpoint(offset, normal, Dot(offset + delta, normal), span,
                         slide))
        break;
      Vec move = above + slide - original;
      float distance = Length(move);
      Vec next =
          original + (distance > bound ? move * (bound / distance) : move);
      next = above + Unit(next - above, Unit(edge)) * span;
      Vec after = Depth(next);
      if (Length2(after) >= Length2(delta))
        break;
      delta = after;
      end = next;
    }
    return end;
  }
};

}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_PHYSICS_DISPLAY_H_
