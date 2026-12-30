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
  // 2B7340 的 60 Hz 上限独立于交换链。2B6E0C 在长等待后留 1100 微秒余量。
  const auto wake = *deadline_ - std::chrono::microseconds(1100);
  if (now < wake)
    timer_.SleepUntil(wake);
  while (!TryAdvance(Clock::now()))
    std::this_thread::yield();
}

}  // namespace anydiva::player
