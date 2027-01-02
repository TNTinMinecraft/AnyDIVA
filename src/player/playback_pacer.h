#ifndef ANYDIVA_SRC_PLAYER_PLAYBACK_PACER_H_
#define ANYDIVA_SRC_PLAYER_PLAYBACK_PACER_H_

#include <chrono>
#include <optional>

#include "platform/runtime.h"

namespace anydiva::player {

/// 交互演出的主线程节拍。限制采样频率，不改写音频、脚本时间或物理步长。
class PlaybackPacer {
 public:
  /// 交互演出按纳秒计时。无窗口核心测试保留标准库路径。
  PlaybackPacer() = default;
  PlaybackPacer(const PlaybackPacer&) = delete;
  PlaybackPacer& operator=(const PlaybackPacer&) = delete;

  /// 主视口每次取样前调用一次。首次直接通过，迟到时不追补已经错过的拍。
  void Wait();

  /// 暂停、隐藏或离开演出时丢弃旧期限。恢复首拍不等待。
  void Reset() { deadline_.reset(); }

 private:
  friend struct PlaybackPacerFixture;
  using Tick = std::chrono::nanoseconds;

  /// 只在本拍可开始时更新期限，提前唤醒不能累积下一拍的等待时间。
  bool TryAdvance(Tick now);

  std::optional<Tick> deadline_;
#ifdef __APPLE__
  platform::WaitTimer timer_;
#endif
};

}  // namespace anydiva::player

#endif  // ANYDIVA_SRC_PLAYER_PLAYBACK_PACER_H_
