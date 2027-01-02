#ifndef ANYDIVA_SRC_PLAYER_CAPTURE_H_
#define ANYDIVA_SRC_PLAYER_CAPTURE_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#ifdef ANYDIVA_METAL_PRESENT
#include <optional>

#include "platform/metal_present.h"
#endif

namespace anydiva {
class Renderer;
struct Options;

namespace player {
struct Show;

/// 统一管理 F8 截图、指定时间抽帧和等距或指定时刻的连续回放。普通播放不额外提交预热帧。
class FrameCapture {
  const Options& opts_;
  std::vector<double> samples_;
  std::size_t index_{};
  bool requested_{};
  bool warmup_{};
  std::chrono::steady_clock::time_point timer_;
  bool previous_mv_frame_{};
  std::vector<double> intervals_;

  struct LiveFrame {
    double elapsed, submitted, media;
    float ratio, pose_ratio;
    int pose_steps;
    double device, submit_device, draw;
    std::uint32_t frame_id;
    int output_rate{}, output_frames{};
  };

  std::vector<LiveFrame> live_;
  std::chrono::steady_clock::time_point started_{}, sampled_at_{};
  double device_at_sample_{};
#ifdef ANYDIVA_METAL_PRESENT
  std::optional<platform::MetalPresentTrace> present_;
#endif

  // 完成整段后一次写盘，避免记录器自身改变下一拍的间隔。
  bool TracePlayback(const Show& show, double draw, double submit_device,
                     std::uint32_t frame_id);
  void WriteTrace(const Show& show);

  // 读取后端回调的图像数，性能模式另输出帧间隔分位数，缺图或资源错误终止检查。
  void Verify(Renderer& renderer, const Show* show);

 public:
  /// 复制独立抽帧或连续回放时刻。等距序列由 start 和 capture_fps 生成。
  explicit FrameCapture(const Options& options);

  /// 离线检查按 60 Hz 重放。last_step 为最后一轮间隔秒数，可独立复现抓帧停顿。
  /// 调用者应先重置本局，不能在用户演奏中调用。
  static void ReplayRhythm(Show& show, double time,
                           double last_step = 1. / 60.);

  /// 请求当前窗口下一张可见帧，文件名取实际绘制的时刻。
  void Request() noexcept { requested_ = true; }

  /// 窗口不可绘制时断开采样，恢复后的第一帧只建立新基准。
  void BreakInterval() { previous_mv_frame_ = false; }

#ifdef ANYDIVA_METAL_PRESENT
  /// 队列与单次连续演出同寿命。暂停或切歌时旧通知不会再影响新演出。
  bool Pace(bool fullscreen) { return present_ && present_->Pace(fullscreen); }
  void StopPacing() { present_.reset(); }
#endif

  /// 正常播放取音频时间，离线检查跳到样本时间并为指定时刻复现判定。
  double Time(Show& show, bool starting);
  /// 在 Tick 确认 MV 自然结束后写出整曲数据，不补造一帧曲终画面。
  void FinishSync(const Show& show);
  /// 负责调用 Renderer::end。所有离线样本通过校验时才返回 true。
  bool Submit(Renderer& renderer, Show* show, int menu_pv, double time);
};
}  // namespace player
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLAYER_CAPTURE_H_
