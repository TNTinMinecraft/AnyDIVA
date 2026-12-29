#include "player/playback_pacer.h"

#include <ratio>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace anydiva::player {

PlaybackPacer::PlaybackPacer() {
#ifdef _WIN32
  // 旧版 Windows 可拒绝高精度标志。失败时不改变系统全局计时精度。
  timer_ = CreateWaitableTimerExW(nullptr, nullptr,
                                  CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                  TIMER_MODIFY_STATE | SYNCHRONIZE);
#endif
}

PlaybackPacer::~PlaybackPacer() {
#ifdef _WIN32
  if (timer_)
    CloseHandle(timer_);
#endif
}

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
  if (now < wake) {
#ifdef _WIN32
    // Windows 负值表示相对时间，单位为 100 ns。周期为零，句柄可供下一拍复用。
    using Unit = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
    LARGE_INTEGER due{};
    due.QuadPart = -std::chrono::ceil<Unit>(wake - now).count();
    if (!timer_ ||
        !SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) ||
        WaitForSingleObject(timer_, INFINITE) != WAIT_OBJECT_0)
#endif
      std::this_thread::sleep_until(wake);
  }
  while (!TryAdvance(Clock::now()))
    std::this_thread::yield();
}

}  // namespace anydiva::player
