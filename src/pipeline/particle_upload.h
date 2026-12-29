#ifndef ANYDIVA_SRC_PIPELINE_PARTICLE_UPLOAD_H_
#define ANYDIVA_SRC_PIPELINE_PARTICLE_UPLOAD_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "effects/particles.h"
#include "scene/scene.h"

namespace anydiva {

/// 单次演出的粒子纹理预取表。加载线程仅生成 CPU 数据，发布后只由渲染线程消耗。
class ParticleUpload {
 public:
  /// 按第一次使用的顺序准备 mip，预算只计额外副本。取消后不再生成下一张图。
  explicit ParticleUpload(const Particles&,
                          const std::atomic_bool* cancelled = nullptr,
                          std::size_t budget = 64u << 20);

  /// 返回未来指定秒数内的图像。直接按时间二分，暂停、切换分支和倒退时无需维护游标。
  std::span<const Particles::TextureCue> Upcoming(double now,
                                                  double lookahead) const;

  /// 返回可交给 bgfx 消耗的完整 mip 链。超预算或已取走的图像仍可从原图同步生成。
  std::vector<std::uint8_t>* Buffer(const SceneImage& image);

 private:
  std::vector<Particles::TextureCue> uses_;
  std::unordered_map<const SceneImage*, std::vector<std::uint8_t>> mips_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_PARTICLE_UPLOAD_H_
