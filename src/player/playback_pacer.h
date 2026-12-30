#ifndef ANYDIVA_SRC_PLAYER_PLAYBACK_PACER_H_
#define ANYDIVA_SRC_PLAYER_PLAYBACK_PACER_H_

#include <chrono>
#include <optional>

#include "platform/runtime.h"

namespace anydiva::player {

/// 交互演出的主线程节拍。限制采样频率，不改写音频、脚本时间或物理步长。
class PlaybackPacer {
 public:
  /// 一个播放器复用一个等待对象。平台无高精度计时器时使用标准库。
  PlaybackPacer() = default;
  PlaybackPacer(const PlaybackPacer&) = delete;
  PlaybackPacer& operator=(const PlaybackPacer&) = delete;

  /// 主视口每次取样前调用一次。首次直接通过，迟到时不追补已经错过的拍。
  void Wait();

  /// 暂停、隐藏或离开演出时丢弃旧期限。恢复首拍不等待。
  void Reset() { deadline_.reset(); }

 private:
  friend struct PlaybackPacerFixture;
  using Clock = std::chrono::steady_clock;

  /// 只在本拍可开始时更新期限，提前唤醒不能累积下一拍的等待时间。
  bool TryAdvance(Clock::time_point now);

  std::optional<Clock::time_point> deadline_;
  platform::WaitTimer timer_;
};

}  // namespace anydiva::player

#endif  // ANYDIVA_SRC_PLAYER_PLAYBACK_PACER_H_
