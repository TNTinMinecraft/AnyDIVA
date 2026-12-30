#include "player/playback_pacer.h"

#include <ratio>
#include <thread>

namespace anydiva::player {

bool PlaybackPacer::TryAdvance(Clock::time_point now) {
  using Frame = std::chrono::duration<int, std::ratio<1, 60>>;
  if (deadline_ && now < *deadline_)
    return false;
  // 以实际唤醒时刻为起点。迟到后立即补一短拍会让分阶段的发链额外积分一次。
  deadline_ = now + std::chrono::ceil<Clock::duration>(Frame{1});
  return true;
}

void PlaybackPacer::Wait() {
  const auto now = Clock::now();
  if (TryAdvance(now))
    return;
  // 2B7340 的 60 Hz 上限独立于交换链。macOS 使用低合并延迟定时器，
  // 缩短最后让出线程的时段。其他平台沿用 2B6E0C 的 1100 微秒余量。
#ifdef __APPLE__
  constexpr auto margin = std::chrono::microseconds(300);
#else
  constexpr auto margin = std::chrono::microseconds(1100);
#endif
  const auto wake = *deadline_ - margin;
  if (now < wake)
    timer_.SleepUntil(wake);
  while (!TryAdvance(Clock::now()))
    std::this_thread::yield();
}

}  // namespace anydiva::player
