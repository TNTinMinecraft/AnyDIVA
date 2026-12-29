#ifndef ANYDIVA_SRC_PLAYER_CAPTURE_H_
#define ANYDIVA_SRC_PLAYER_CAPTURE_H_

#include <chrono>
#include <cstddef>
#include <string_view>
#include <vector>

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
  std::vector<double> intervals_;

  struct LiveFrame {
    double elapsed, submitted, media;
    float ratio, pose_ratio;
    int pose_steps;
  };

  std::vector<LiveFrame> live_;
  std::chrono::steady_clock::time_point started_{}, sampled_at_{};

  // 完成整段后一次写盘，避免记录器自身改变下一拍的间隔。
  bool TracePlayback(const Show& show);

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

  /// 正常播放取音频时间，离线检查跳到样本时间并为指定时刻复现判定。
  double Time(Show& show, bool starting);
  /// 负责调用 Renderer::end。所有离线样本通过校验时才返回 true。
  bool Submit(Renderer& renderer, Show* show, int menu_pv, double time);
};
}  // namespace player
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLAYER_CAPTURE_H_
