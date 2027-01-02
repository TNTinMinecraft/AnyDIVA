#include "media/media.h"

#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "media/audio_output.h"
#include "platform/playback_ticks.h"

namespace {
using namespace anydiva;

/// 使用实际输出设备和零振幅 PCM，固定显示周期仅用于模拟主视口采样时刻。
void Run(const fs::path& path, const fs::path& csv, int fps, int count) {
  if (fps < 1 || fps > 360 || count < 2 || count > 36000)
    throw std::invalid_argument("Invalid observation duration");
  Audio a(path);
  a.SetVolume(0.f);
  if (!a.Audible() || a.HasBacking())
    throw std::runtime_error("No queued audio device available");
  std::ofstream out(csv);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out << std::setprecision(15) << "frame,wall,queued,player\n";
  const auto timing = a.OutputTiming();
  std::cout << SDL_GetCurrentAudioDriver() << " rate=" << a.SampleRate()
            << " output_rate=" << timing.rate
            << " output_frames=" << timing.frames
            << " block_ms=" << timing.Seconds() * 1000 << '\n';
  const Uint64 start = platform::PlaybackTicksNS();
  a.Pause(false);
  for (int i = 0; i < count; ++i) {
    // 每帧相对同一起点定时。单次超时不累加到后续帧，也不让无符号差值回绕。
    const Uint64 due = SDL_SECONDS_TO_NS(i) / fps;
    Uint64 elapsed = platform::PlaybackTicksNS() - start;
    while (elapsed < due) {
      SDL_DelayPrecise(due - elapsed);
      elapsed = platform::PlaybackTicksNS() - start;
    }
    const double wall = elapsed / double(SDL_NS_PER_SECOND);
    const auto sample = a.Time();
    out << i << ',' << wall << ',' << a.OutputPosition() << ',' << sample
        << '\n';
  }
  a.Pause(true);
}
}  // namespace

/// 输出格式由工具独立维护，测试不读取或更改用户音量与设置。
int main(int argc, char** argv) {
  try {
    if (argc != 5)
      throw std::invalid_argument(
          "audio_clock_probe song.ogg output.csv fps count");
    SDL_SetMainReady();
    if (!anydiva::EnsureAudioOutput())
      throw std::runtime_error(SDL_GetError());
    Run(argv[1], argv[2], std::stoi(argv[3]), std::stoi(argv[4]));
    SDL_Quit();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    SDL_Quit();
    return 1;
  }
}
