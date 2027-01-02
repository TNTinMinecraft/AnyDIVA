#ifndef ANYDIVA_SRC_MEDIA_AUDIO_OUTPUT_H_
#define ANYDIVA_SRC_MEDIA_AUDIO_OUTPUT_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <SDL3/SDL_audio.h>

namespace anydiva {
/// 主线程在启动后台加载前初始化。已打开时调用不增加 SDL 子系统引用计数。
bool EnsureAudioOutput() noexcept;
/// 仅返回当前可选的物理播放设备。默认输出用空名称单独表示。
std::vector<std::string> AudioOutputNames();
/// 只影响本播放器之后打开的输出流。名称为空时由 SDL 选默认设备。
void SetAudioOutput(std::string name);
/// 各路输入均为交错 S16 立体声。返回暂停的流，由调用者以 SDL_DestroyAudioStream 释放。
SDL_AudioStream* OpenAudioOutput(int rate, SDL_AudioStreamCallback callback,
                                 void* userdata);
/// 测试指定输出，保持暂停。调用者确认可以播放后再发布新路由。
SDL_AudioStream* OpenNamedAudioOutput(int rate,
                                      SDL_AudioStreamCallback callback,
                                      void* userdata, const std::string& name);

/// SDL 在持有流锁时按输入格式请求缺少的字节。重采样可能改变每次请求量。
/// 分块使用固定栈空间，避免重复提交已在队列内的帧。
template <class T, void (T::*Mix)(std::span<std::int16_t>) noexcept>
void SDLCALL FeedStereo(void* userdata, SDL_AudioStream* stream,
                        int additional_bytes, int) noexcept {
  std::array<std::int16_t, 2048> samples;
  constexpr int frame_bytes = 2 * sizeof(std::int16_t);
  while (additional_bytes > 0) {
    const int bytes = std::min(additional_bytes, int(sizeof(samples)));
    const int frames = (bytes + frame_bytes - 1) / frame_bytes;
    (static_cast<T*>(userdata)->*Mix)(std::span(samples).first(frames * 2));
    if (!SDL_PutAudioStreamData(stream, samples.data(), frames * frame_bytes))
      break;
    additional_bytes -= frames * frame_bytes;
  }
}
}  // namespace anydiva
#endif  // ANYDIVA_SRC_MEDIA_AUDIO_OUTPUT_H_
