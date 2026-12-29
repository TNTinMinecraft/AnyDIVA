#ifndef ANYDIVA_SRC_SCENE_STAGES_H_
#define ANYDIVA_SRC_SCENE_STAGES_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>

#include "pipeline/mip_chain.h"
#include "scene/capture_sizes.h"
#include "scene/scene.h"

namespace anydiva {

class Geometry;
class GeometryUpload;
class CastEffects;

/// 一个可复用的舞台。后台只产生 CPU 场景，显存由渲染线程在第一次绘制时分配。
struct StageFrame {
  StageScene scene;
  std::shared_ptr<Geometry> gpu;
  double sampled_at = std::numeric_limits<double>::quiet_NaN();
  // 工作线程只填 mips。缓存定址之后才能建立借用 scene 的 upload，销毁顺序与此相反。
  material::MipBuffers mips;
  std::shared_ptr<GeometryUpload> upload;
};

/// 缓存仅属于当前曲目。挂载、曲目与时间轴由演出持有，必须晚于本对象析构。
class Stages {
 public:
  /// 复制阵容变体与原生纹理能力，后台预取和同步定位共用相同的预算规则。
  Stages(const Rom& rom, const Song& song, const ChartTimeline& timeline,
         const CastEffects* effects = nullptr, StageFormats formats = {},
         const std::atomic_bool* stop = nullptr);
  /// 等待后台解码退出，再由持有显存的线程释放缓存。
  ~Stages();

  /// 返回曲目预载的六个目标尺寸，切换场次不会改变已拍摄的目标规格。
  const FrameSizes& CaptureSizes() const;

  /// 主视口推进共用的场次时钟，先于任何同帧历史取景。
  void AdvancePlayback(double seconds, float measured_step = 0);
  /// 定位总会使已绘制的画面失效。仅在同一演出内跳转时保留实测派发记录。
  void ResetPlayback(bool keep_history = false) noexcept;

  /// seconds 为歌曲秒数，返回值只借用到下次采样。首次请求等待解码，后续异步切场可沿用旧帧。
  /// 同步定位不会替换成其他舞台，解码失败时返回空值并保留错误原因。
  /// stop 只控制本次同步装载，不交由可能比请求方活得更久的异步预取线程。
  StageFrame* Sample(double seconds, bool sync = false,
                     const std::atomic_bool* stop = nullptr);
  /// 只查询实际显示中的场次和显存，不引用上次 Sample 返回的旧地址。
  /// 无 3D 场次时无需等待。异步回读中暂用的上一场不能作为就绪信号。
  bool ReadyAt(double seconds) const;
  /// 查询显式目标或已缓存的共享目标。不触发读取、采样或缓存切换。
  int MonitorAt(double seconds) const;
  /// 取景之前按需接管解码结果，直接跳入未显式声明的场景时也能识别共享目标。
  /// sync 与主画面定位策略一致。返回 -1 表示没有目标，空值表示本帧仍需显示
  /// 旧舞台，应保留上次读面。只准备资源，不推进舞台动画或更换当前场次。
  std::optional<int> PrepareMonitorAt(double seconds, bool sync);
  /// 连续播放时启用后台纹理预处理。预算来自渲染后端，未知时维持 512 MiB。
  /// GPU 句柄仍有独立上限。纯 CPU 审计与独立抽帧不启用此模式。
  void Stream(std::size_t budget);

  /// 预取紧邻的不同舞台。opening 时只关心开演后五秒内的切换，返回 false 表示还在读取。
  /// wait 供无实时帧循环的离线预热使用。可接管的常驻候选通过 next 借出到下次缓存更新前。
  bool Prefetch(double seconds, StageFrame*& next, bool opening = false,
                bool wait = false);

  /// 未知显存不扩大预算。在已知可用字节中最多使用四分之一，单场演出上限 1 GiB。
  static std::size_t BudgetFor(std::int64_t capacity, std::int64_t used);
  /// 当前演出的驻留上限，便于结合 GPU 实测检查缓存驱逐行为。
  std::size_t Budget() const;
  /// 已纳入驻留预算的场景数，不计仍在预取的场景。
  std::size_t Cached() const;
  /// 依据上传前的网格、纹理及动画预留槽估算缓存字节数，不代表驱动实测值。
  std::size_t Bytes() const;
  /// error 指向请求失败的舞台，name 指向实际返回的画面，两者可能不同。
  std::string error, name;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_STAGES_H_
