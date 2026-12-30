#include "media/media.h"

#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <thread>

#include <SDL.h>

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
  std::cout << SDL_GetCurrentAudioDriver() << " rate=" << a.SampleRate()
            << '\n';
  const auto start = Clock::now();
  a.Pause(false);
  for (int i = 0; i < count; ++i) {
    const auto due =
        start + std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<double>(double(i) / fps));
    while (Clock::now() < due) {
      const auto delay = due - Clock::now();
      if (delay > std::chrono::milliseconds(2))
        std::this_thread::sleep_for(delay - std::chrono::milliseconds(1));
      else
        std::this_thread::yield();
    }
    const auto wall =
        std::chrono::duration<double>(Clock::now() - start).count();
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
    Run(argv[1], argv[2], std::stoi(argv[3]), std::stoi(argv[4]));
    SDL_Quit();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    SDL_Quit();
    return 1;
  }
}
