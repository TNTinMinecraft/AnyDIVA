#ifndef ANYDIVA_SRC_MEDIA_AUDIO_OUTPUT_H_
#define ANYDIVA_SRC_MEDIA_AUDIO_OUTPUT_H_

#include <string>

#include <SDL.h>

namespace anydiva {
/// 只影响本播放器之后打开的输出流。名称为空时由 SDL 选默认设备。
void SetAudioOutput(std::string name);
/// 菜单、演出和按键音共用路由。设备离线时可选择回退到默认输出。
SDL_AudioDeviceID OpenAudioOutput(const SDL_AudioSpec& spec,
                                  bool fallback = true);

/// 只尝试所选路由，成功才向后续播放流发布名称。返回的设备初始暂停，归调用方关闭。
SDL_AudioDeviceID SelectAudioOutput(const SDL_AudioSpec& spec,
                                    std::string name);
}  // namespace anydiva
#endif  // ANYDIVA_SRC_MEDIA_AUDIO_OUTPUT_H_
