#include "media/audio_output.h"

#include <memory>
#include <mutex>
#include <utility>

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>

#include "media/audio_clock.h"

namespace anydiva {
namespace {
// 加载线程可能在后台创建新的播放流，不能借用菜单草稿内的字符串。
struct Output {
  std::mutex mutex;
  std::string name;
};

// 菜单与后台歌曲共用同一个输出首选项，生命周期覆盖所有播放器实例。
Output& Route() {
  static Output output;
  return output;
}

// 物理编号只在本次枚举有效。默认路由直接交给 SDL，允许系统切换耳机或扬声器。
using DeviceList = std::unique_ptr<SDL_AudioDeviceID, decltype(&SDL_free)>;

SDL_AudioDeviceID ResolveDevice(const std::string& name) {
  if (name.empty())
    return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
  int count = 0;
  DeviceList devices(SDL_GetAudioPlaybackDevices(&count), SDL_free);
  for (int i = 0; devices && i < count; ++i) {
    const auto id = devices.get()[i];
    if (const char* actual = SDL_GetAudioDeviceName(id);
        actual && name == actual)
      return id;
  }
  return 0;
}

}  // namespace

SDL_AudioStream* OpenNamedAudioOutput(int rate,
                                      SDL_AudioStreamCallback callback,
                                      void* userdata, const std::string& name) {
  const auto device = ResolveDevice(name);
  if (!device)
    return nullptr;
  const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, rate};
  return SDL_OpenAudioDeviceStream(device, &spec, callback, userdata);
}

bool EnsureAudioOutput() noexcept {
  if (SDL_WasInit(SDL_INIT_AUDIO))
    return true;
  if (!SDL_IsMainThread())
    return false;
  char size[16];
  SDL_SetHintWithPriority(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES,
                          SDL_itoa(kAudioBlockFrames, size, 10),
                          SDL_HINT_DEFAULT);
  return SDL_InitSubSystem(SDL_INIT_AUDIO);
}

std::vector<std::string> AudioOutputNames() {
  std::vector<std::string> names;
  if (!EnsureAudioOutput())
    return names;
  int count = 0;
  DeviceList devices(SDL_GetAudioPlaybackDevices(&count), SDL_free);
  for (int i = 0; devices && i < count; ++i)
    if (const auto* name = SDL_GetAudioDeviceName(devices.get()[i]);
        name && *name)
      names.emplace_back(name);
  return names;
}

void SetAudioOutput(std::string name) {
  auto& output = Route();
  std::lock_guard lock(output.mutex);
  output.name = std::move(name);
}

SDL_AudioStream* OpenAudioOutput(int rate, SDL_AudioStreamCallback callback,
                                 void* userdata) {
  auto& output = Route();
  std::lock_guard lock(output.mutex);
  auto* stream = OpenNamedAudioOutput(rate, callback, userdata, output.name);
  if (!stream && !output.name.empty())
    stream = OpenNamedAudioOutput(rate, callback, userdata, {});
  return stream;
}
}  // namespace anydiva
