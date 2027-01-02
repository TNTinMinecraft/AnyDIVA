#ifndef ANYDIVA_SRC_PLATFORM_PLAYBACK_TICKS_H_
#define ANYDIVA_SRC_PLATFORM_PLAYBACK_TICKS_H_

#include <chrono>

#include <SDL3/SDL_timer.h>

namespace anydiva::platform {

/// 播放节拍与音频探针共用的纳秒时间轴。输入事件始终保留 SDL 自身的时间戳。
inline Uint64 PlaybackTicksNS() {
#if defined(__linux__) && !defined(__ANDROID__)
  // Linux 上 SDL 可能使用 CLOCK_MONOTONIC_RAW，在虚拟机上与音频时钟
  // 存在可观的速率差。用与 Audio 相同的 steady_clock 确定播放期限。
  using namespace std::chrono;
  return static_cast<Uint64>(
      duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
#else
  return SDL_GetTicksNS();
#endif
}

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_PLAYBACK_TICKS_H_
