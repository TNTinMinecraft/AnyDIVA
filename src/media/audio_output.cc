#include "media/audio_output.h"

#include <mutex>
#include <utility>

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

// SDL 接收零结尾字符串。拒绝截断后会指向另一台设备的名称。
SDL_AudioDeviceID OpenNamed(const SDL_AudioSpec& spec,
                            const std::string& name) {
  if (name.find('\0') != std::string::npos)
    return 0;
  return SDL_OpenAudioDevice(name.empty() ? nullptr : name.c_str(), 0, &spec,
                             nullptr, 0);
}
}  // namespace

void SetAudioOutput(std::string name) {
  auto& output = Route();
  std::lock_guard lock(output.mutex);
  output.name = std::move(name);
}

SDL_AudioDeviceID OpenAudioOutput(const SDL_AudioSpec& spec, bool fallback) {
  auto& output = Route();
  std::lock_guard lock(output.mutex);
  auto id = OpenNamed(spec, output.name);
  if (!id && !output.name.empty() && fallback)
    id = OpenNamed(spec, {});
  return id;
}

SDL_AudioDeviceID SelectAudioOutput(const SDL_AudioSpec& spec,
                                    std::string name) {
  auto& output = Route();
  std::lock_guard lock(output.mutex);
  auto id = OpenNamed(spec, name);
  if (id)
    output.name = std::move(name);
  return id;
}
}  // namespace anydiva
