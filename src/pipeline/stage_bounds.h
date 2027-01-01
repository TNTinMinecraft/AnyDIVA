#ifndef ANYDIVA_SRC_PIPELINE_STAGE_BOUNDS_H_
#define ANYDIVA_SRC_PIPELINE_STAGE_BOUNDS_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "scene/scene.h"

namespace anydiva::pipeline_detail {

/// 舞台刚体的局部包围盒。顶点释放后仍可按本帧每个 A3DA 实例的变换独立筛选。
struct StageBounds {
  std::array<float, 3> center{}, extent{};
  bool valid{};

  /// 只统计本批索引引用的顶点。形变网格、镜像代理及不完整数据仍交给 GPU 裁剪。
  void Init(const SceneBatch& batch) {
    valid = false;
    if (batch.vertex_revision || batch.reflection_only || batch.indices.empty())
      return;
    constexpr float inf = std::numeric_limits<float>::infinity();
    std::array<float, 3> lo{inf, inf, inf}, hi{-inf, -inf, -inf};
    for (auto index : batch.indices) {
      if (index >= batch.vertices.size())
        return;
      const auto& v = batch.vertices[index];
      const float p[]{v.x, v.y, v.z};
      for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(p[i]))
          return;
        lo[i] = std::min(lo[i], p[i]);
        hi[i] = std::max(hi[i], p[i]);
      }
    }
    for (int i = 0; i < 3; ++i) {
      center[i] = (hi[i] + lo[i]) * .5f;
      extent[i] = (hi[i] - lo[i]) * .5f;
      if (!std::isfinite(center[i]) || !std::isfinite(extent[i]))
        return;
    }
    valid = true;
  }

  /// m 为局部到裁剪空间的矩阵。只检测各后端共用的四个侧平面，保留跨越近平面的物体。
  /// 将 w ± x、w ± y 映射回局部空间并求盒上最大值，无需透视除法，允许非均匀缩放。
  bool Outside(const float* m) const {
    if (!valid)
      return false;
    for (int axis = 0; axis < 2; ++axis)
      for (float sign : {1.f, -1.f}) {
        const float a = m[3] + sign * m[axis], b = m[7] + sign * m[4 + axis];
        const float c = m[11] + sign * m[8 + axis],
                    d = m[15] + sign * m[12 + axis];
        const float dist = center[0] * a + center[1] * b + center[2] * c + d;
        const float radius = extent[0] * std::abs(a) + extent[1] * std::abs(b) +
                             extent[2] * std::abs(c);
        // 容差随各项的幅值增长，避免 CPU 与 GPU 的浮点舍入差异裁掉贴边三角形。
        const float tolerance =
            1e-4f * (1.f + std::abs(d) + radius + std::abs(center[0] * a) +
                     std::abs(center[1] * b) + std::abs(center[2] * c));
        if (dist + radius < -tolerance)
          return true;
      }
    return false;
  }
};

/// GPU 接管索引后蒙皮网格仍会变形。仅为透明批次保留实际用到的顶点编号，
/// 避免同一对象中的其他子网格把眉睫等小部件的深度拉到身体中心。
class BlendVertices {
  std::vector<uint32_t> used_;
  size_t vertex_count_{};

 public:
  /// CHARA_ALPHA 和 ITEM_ALPHA 可以在上传后的任意时刻开混合。常见的整网格仅记数量，
  /// 稀疏子网格才保留去重索引。构建为线性时间，避免首次上屏对长三角形列表排序。
  void Init(const SceneBatch& batch, bool compact = false) {
    vertex_count_ = 0;
    used_.clear();
    if (batch.indices.empty() || batch.vertices.empty())
      return;
    if (compact) {
      vertex_count_ = batch.vertices.size();
      return;
    }
    std::vector<unsigned char> seen(batch.vertices.size());
    size_t count = 0;
    for (auto index : batch.indices) {
      if (index >= seen.size())
        return;
      if (!seen[index]) {
        seen[index] = 1;
        ++count;
      }
    }
    vertex_count_ = batch.vertices.size();
    if (count == vertex_count_)
      return;
    used_.reserve(count);
    for (size_t i = 0; i < seen.size(); ++i)
      if (seen[i])
        used_.push_back(uint32_t(i));
  }

  /// 每次蒙皮后或按实例替换 Morph 顶点后重算局部中心和半长。坏索引沿用原始包围盒。
  StageBounds Measure(std::span<const SceneVertex> vertices,
                      const StageBounds& fallback) const {
    if (!vertex_count_ || vertex_count_ != vertices.size())
      return fallback;
    const auto& first = vertices[used_.empty() ? 0 : used_.front()];
    std::array<float, 3> lo{first.x, first.y, first.z}, hi = lo;
    const size_t count = used_.empty() ? vertex_count_ : used_.size();
    for (size_t i = 0; i < count; ++i) {
      const auto& v = vertices[used_.empty() ? i : used_[i]];
      const float p[]{v.x, v.y, v.z};
      for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(p[k]))
          return fallback;
        lo[k] = std::min(lo[k], p[k]);
        hi[k] = std::max(hi[k], p[k]);
      }
    }
    StageBounds box;
    for (int k = 0; k < 3; ++k) {
      box.center[k] = .5f * lo[k] + .5f * hi[k];
      box.extent[k] = .5f * hi[k] - .5f * lo[k];
    }
    box.valid = true;
    return box;
  }
};

/// 右手相机沿局部 -Z 观察。先做实例变换，再取视空间纵深，不受反向 Z 或宽高比影响。
inline float BlendDepth(const float* view, const SceneMatrix& model,
                        const std::array<float, 3>& center,
                        const std::array<float, 3>& extent = {},
                        bool actor_additive = false) {
  float z = view[14];
  for (int k = 0; k < 3; ++k) {
    const float world = model[k] * center[0] + model[4 + k] * center[1] +
                        model[8 + k] * center[2] + model[12 + k];
    z += view[4 * k + 2] * world;
  }
  // 各本地轴投到视线方向的半长之和，考虑实例的缩放和旋转。
  float radius = 0;
  for (int k = 0; k < 3; ++k) {
    const float dz = view[2] * model[k * 4] + view[6] * model[k * 4 + 1] +
                     view[10] * model[k * 4 + 2];
    radius += std::abs(dz) * extent[k];
  }
  // 有原始球心的舞台批次传入零半长，保留有符号视深。其余网格保留包围盒回退。
  const float depth = (-z <= radius)   ? -z + radius
                      : actor_additive ? -z - radius
                                       : -z;
  // 非有限数会破坏排序的严格弱序。无法定位的批次作为背景先提交。
  return std::isfinite(depth) ? depth : std::numeric_limits<float>::max();
}

/// 同一队列的键值相等时维持资源提交顺序，避免共面的材质层交换。
struct BlendOrder {
  float depth;  ///< 前置队列使用原始网格半径，普通队列使用视空间纵深。
  size_t index;
  bool by_radius{};
  int alpha_key = AlphaOrder{}.Key();

  enum class Source { kSubmission, kSphere, kVertices };

  /// 4DA470 只对三组的混合队列 22、25、28 排视深。4D9DA0 重扫同一个
  /// 透明度桶时，不透明和镂空子队列沿用提交顺序，无需遍历变形顶点。
  static Source SortSource(bool actor, const SceneBatch& batch) {
    if (batch.alpha_order.queue && !batch.alpha_order.Blended())
      return Source::kSubmission;
    return !actor && batch.stage_blend ? Source::kSphere : Source::kVertices;
  }

  /// 原版 45D1E5 按网格属性分组。45EEC0 直接比较父网格半径，45DD90
  /// 只变换子网格球心，不能因为植被跨越眼平面就把它移到玻璃后方。
  static BlendOrder ForInstance(const float* view, const SceneMatrix& model,
                                const StageBounds& box, bool actor,
                                const SceneBatch& batch, size_t index) {
    const auto source = SortSource(actor, batch);
    const int key = batch.alpha_order.Key();
    if (source == Source::kSubmission)
      return {0.f, index, false, key};
    if (source == Source::kSphere) {
      const auto& sphere = *batch.stage_blend;
      if (sphere.sort_by_radius && !batch.alpha_order.queue)
        return {sphere.mesh_radius, index, true};
      return {BlendDepth(view, model, sphere.center), index, false, key};
    }
    // 45EE87 比较视图 Z。用变形后的中心估算时也不加包围盒的半径偏置。
    if (batch.alpha_order.queue)
      return {BlendDepth(view, model, box.center), index, false, key};
    return {BlendDepth(view, model, box.center, box.extent,
                       actor && batch.additive),
            index, false, key};
  }

  /// 4DA804 先提交半径队列，4DA830 再提交普通队列。两类键值不能直接比较。
  bool operator<(const BlendOrder& other) const {
    if (alpha_key != other.alpha_key)
      return alpha_key < other.alpha_key;
    if (by_radius != other.by_radius)
      return by_radius;
    return depth == other.depth ? index < other.index : depth > other.depth;
  }
};

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_STAGE_BOUNDS_H_
