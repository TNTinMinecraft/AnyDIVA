#include "player/playback_pacer.h"

#include <chrono>
#include <iostream>
#include <stdexcept>

namespace anydiva::player {
using namespace std::chrono_literals;

struct PlaybackPacerFixture {
  /// 确定性检查 165 Hz 显示器上的提前呈现、阻塞、长帧与暂停恢复。
  static void Verify() {
    PlaybackPacer pacer;
    const auto first = PlaybackPacer::Clock::time_point{};
    if (!pacer.TryAdvance(first) || pacer.TryAdvance(first + 6061us) ||
        pacer.TryAdvance(first + 12122us) ||
        pacer.TryAdvance(first + 16666us) || !pacer.TryAdvance(first + 16667us))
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
