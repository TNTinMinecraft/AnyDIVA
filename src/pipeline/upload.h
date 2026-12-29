#ifndef ANYDIVA_SRC_PIPELINE_UPLOAD_H_
#define ANYDIVA_SRC_PIPELINE_UPLOAD_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <vector>

#include "pipeline/mip_chain.h"
#include "pipeline/render.h"
#include "scene/scene.h"

namespace anydiva {

/// 只接受可整体丢弃的候选场景。加载线程预计算纹理，主线程按帧提交，完成前外部不能采样或移动场景。
/// 取消时先销毁本任务再释放场景，已交给 bgfx 的字节由独立回调释放，不再借用候选对象。
class GeometryUpload {
 public:
  using Clock = std::chrono::steady_clock;
  /// 仅消耗静态材质像素。动态纹理和空置的 Live 复用槽不参与预计算，不访问 bgfx。
  GeometryUpload(StageScene& scene, bool dynamic,
                 const std::atomic_bool& cancelled);
  /// 接管预取线程准备好的材质。scene 已在缓存中定址，必须活到本任务结束。
  GeometryUpload(StageScene& scene, bool dynamic,
                 material::MipBuffers&& prepared);
  GeometryUpload(const GeometryUpload&) = delete;
  GeometryUpload& operator=(const GeometryUpload&) = delete;

  /// 仅限渲染线程调用。以单个材质或批次为最小单位，超过预算后交还控制权，全部就绪时移交一次。
  std::unique_ptr<Geometry> Advance(Clock::time_point deadline,
                                    std::size_t byte_budget = SIZE_MAX);

 private:
  StageScene& scene_;
  const bool dynamic_;
  material::MipBuffers materials_;
  std::unique_ptr<Geometry> gpu_;
  std::size_t image_{}, draw_{};
  bool complete_{};
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_UPLOAD_H_
