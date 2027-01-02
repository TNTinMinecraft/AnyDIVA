#include "player/playback_pacer.h"

#include <chrono>
#include <iostream>
#include <stdexcept>

#include "platform/metal_pacing.h"

namespace anydiva::player {
using namespace std::chrono_literals;

// 只使用构造的显示时间，覆盖 60 Hz、不同刷新率、乱序回调及负载回退。
void VerifyMetalCadence() {
  platform::MetalCadence cadence;
  auto shown = platform::MetalCadence::Time{} + 1s;
  cadence.Presented(shown);
  auto advance = [&](auto delta) {
    shown += delta;
    cadence.Presented(shown);
  };
  if (cadence.Deadline(shown, 2, false) != shown ||
      cadence.Deadline(shown, 3, false) != shown + 4ms)
    throw std::runtime_error("Unbounded wait without a display interval");
  for (int i = 0; i < 4; ++i)
    advance(8333us);
  if (cadence.Deadline(shown, 2, false) != shown ||
      cadence.Deadline(shown, 1, true) != shown)
    throw std::runtime_error("Fast display incorrectly locked to 60 Hz");
  for (int i = 0; i < 3; ++i)
    advance(16667us);
  cadence.Presented(shown - 100ms);
  if (cadence.Deadline(shown, 1, false) != shown ||
      cadence.Deadline(shown, 2, false) != shown + 4ms ||
      cadence.Deadline(shown + 10ms, 2, false) != shown + 12ms ||
      cadence.Deadline(shown + 15ms, 2, false) != shown + 15ms)
    throw std::runtime_error("Incorrect Metal sampling phase");
  if (cadence.Deadline(shown, 0, true) != shown ||
      cadence.Deadline(shown + 1ms, 1, true) != shown + 4333us ||
      cadence.Deadline(shown + 7ms, 1, true) != shown + 7ms ||
      cadence.Deadline(shown + 10ms, 2, true) != shown + 14ms ||
      cadence.Deadline(shown + 19ms, 2, true) != shown + 21ms)
    throw std::runtime_error("Fullscreen failed to target the next free refresh");
  for (int i = 0; i < 2; ++i) {
    advance(33333us);
    if (cadence.Deadline(shown, 2, false) != shown)
      throw std::runtime_error("Missed refresh kept the previous phase");
    for (int j = 0; j < 3; ++j)
      advance(16667us);
  }
  if (cadence.Deadline(shown + 7ms, 2, false) != shown + 8ms ||
      cadence.Deadline(shown, 1, true) != shown ||
      cadence.Deadline(shown + 7ms, 2, true) != shown + 8ms)
    throw std::runtime_error("Repeated misses did not leave more GPU time");
  for (int i = 0; i < 180; ++i)
    advance(16667us);
  if (cadence.Deadline(shown + 10ms, 2, false) != shown + 12ms ||
      cadence.Deadline(shown + 1ms, 1, true) != shown + 4333us)
    throw std::runtime_error("Stable playback failed to recover");
}

struct PlaybackPacerFixture {
  /// 确定性检查 165 Hz 显示器上的提前呈现、阻塞、长帧与暂停恢复。
  static void Verify() {
    PlaybackPacer pacer;
    const auto first = PlaybackPacer::Tick{};
    if (!pacer.TryAdvance(first) || pacer.TryAdvance(first + 6061us) ||
        pacer.TryAdvance(first + 12122us) ||
        pacer.TryAdvance(first + 16666666ns) ||
        !pacer.TryAdvance(first + 16666667ns))
      throw std::runtime_error("Unexpected 60 Hz sampling deadline");

    const auto late = first + 83ms;
    if (!pacer.TryAdvance(late) || pacer.TryAdvance(late + 1ms) ||
        !pacer.TryAdvance(late + 16667us))
      throw std::runtime_error("Late frame triggered catch-up sampling");

    pacer.Reset();
    if (!pacer.TryAdvance(late + 17ms) || pacer.TryAdvance(late + 17ms))
      throw std::runtime_error("Resume retained the old deadline");
  }
};

}  // namespace anydiva::player

/// 真实等待只验证下界，不对操作系统调度延迟设上界。
int main() {
  try {
    anydiva::player::VerifyMetalCadence();
    anydiva::player::PlaybackPacerFixture::Verify();
    anydiva::player::PlaybackPacer pacer;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 4; ++i)
      pacer.Wait();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (elapsed < std::chrono::milliseconds(50))
      throw std::runtime_error("Timer returned before three frame intervals");
    std::cout << "Playback pacing passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
