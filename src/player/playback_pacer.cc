#include "player/playback_pacer.h"

#include <ratio>
#include <thread>

#ifdef ANYDIVA_SDL3_PACING
#include "platform/playback_ticks.h"
#endif

namespace anydiva::player {

bool PlaybackPacer::TryAdvance(Tick now) {
  using Frame = std::chrono::duration<int, std::ratio<1, 60>>;
  if (deadline_ && now < *deadline_)
    return false;
  // 以实际唤醒时刻为起点。迟到后立即补一短拍会让分阶段的发链额外积分一次。
  deadline_ = now + std::chrono::ceil<Tick>(Frame{1});
  return true;
}

void PlaybackPacer::Wait() {
  const auto read = [] {
#ifdef ANYDIVA_SDL3_PACING
    return Tick(platform::PlaybackTicksNS());
#else
    return std::chrono::duration_cast<Tick>(
        std::chrono::steady_clock::now().time_since_epoch());
#endif
  };
  const auto now = read();
  if (TryAdvance(now))
    return;
  // 一次长等待交给系统。不直接比较 SDL 与 steady_clock 的绝对时间。
  const auto remaining = *deadline_ - now;
#ifdef __APPLE__
  constexpr auto margin = std::chrono::microseconds(300);
  if (remaining > margin)
    timer_.SleepUntil(std::chrono::steady_clock::now() + (remaining - margin));
#else
  constexpr auto margin = std::chrono::microseconds(1100);
  if (remaining > margin) {
#ifdef ANYDIVA_SDL3_PACING
    SDL_DelayNS((remaining - margin).count());
#else
    std::this_thread::sleep_for(remaining - margin);
#endif
  }
#endif
  for (auto t = read(); !TryAdvance(t); t = read()) {
#if defined(ANYDIVA_SDL3_PACING) && !defined(__APPLE__)
    SDL_DelayPrecise((*deadline_ - t).count());
#else
    // macOS 在最后 300 µs 只让出线程，避免再次进入可被合并的 nanosleep。
    std::this_thread::yield();
#endif
  }
}

}  // namespace anydiva::player
