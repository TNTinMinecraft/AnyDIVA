#ifndef ANYDIVA_TESTS_MEDIA_DUMMY_AUDIO_H_
#define ANYDIVA_TESTS_MEDIA_DUMMY_AUDIO_H_

#include <stdexcept>
#include <string>
#include <string_view>

#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "media/audio_output.h"

namespace anydiva::test {
// 覆盖外部驱动偏好，且须确认 SDL 实际选中 dummy 才允许测试打开播放流。
class DummyAudio {
 public:
  DummyAudio() {
    SDL_SetMainReady();
    if (!SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy",
                                 SDL_HINT_OVERRIDE) ||
        !EnsureAudioOutput()) {
      const std::string error = SDL_GetError();
      SDL_Quit();
      throw std::runtime_error("Cannot start SDL dummy audio: " + error);
    }
    const char* driver = SDL_GetCurrentAudioDriver();
    if (!driver || std::string_view(driver) != "dummy") {
      SDL_Quit();
      throw std::runtime_error("Refusing to open a physical audio device");
    }
  }

  ~DummyAudio() { SDL_Quit(); }

  DummyAudio(const DummyAudio&) = delete;
  DummyAudio& operator=(const DummyAudio&) = delete;
};
}  // namespace anydiva::test

#endif  // ANYDIVA_TESTS_MEDIA_DUMMY_AUDIO_H_
