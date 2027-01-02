#ifndef ANYDIVA_SRC_MEDIA_AUDIO_CLOCK_H_
#define ANYDIVA_SRC_MEDIA_AUDIO_CLOCK_H_

#include <algorithm>
#include <cstdint>

namespace anydiva {

inline constexpr int kAudioBlockFrames = 512;

/// 输出设备的块长以输出采样率计。重采样时它与解码音轨的采样率可以不同。
struct AudioOutputTiming {
  int rate{}, frames{};

  double Seconds() const { return double(frames) / rate; }
};

inline AudioOutputTiming ResolveAudioTiming(int source_rate,
                                            AudioOutputTiming output = {}) {
  if (output.rate > 0 && output.frames > 0)
    return output;
  return {source_rate > 0 ? source_rate : 44100, kAudioBlockFrames};
}

/// 以源立体声帧计时。分轨输出最后一个回调可包含补零，先扣除未消费帧再限至曲尾。
inline double ConsumedAudioTime(std::int64_t submitted_frames, int queued_bytes,
                                std::int64_t song_frames, int source_rate) {
  const auto consumed = submitted_frames - queued_bytes / 4;
  return double(std::min(consumed, song_frames)) / source_rate;
}

/// 在两次设备出队之间估算以秒为单位的播放位置。设备按整块更新，
/// 主画面与输入可以更频繁地读取。仅对同一次播放单调，定位由 Audio 重设起点。
inline double EstimateAudioCursor(double previous, double device,
                                  double elapsed, double duration,
                                  int sample_rate,
                                  AudioOutputTiming output = {}) {
  if (device >= duration)
    return duration;
  const double block = ResolveAudioTiming(sample_rate, output).Seconds();
  // 在约 16 个块的时间内修正持续的频率差。按真实间隔加权，重复读取不推进。
  const double delta = std::max(0., elapsed);
  const double predicted = previous + delta;
  const double weight = delta / (delta + 16. * block);
  const double corrected = predicted + weight * (device - predicted);
  // 设备停顿时最多预读一块。主线程卡顿或音频回调突然赶上时也只允许落后一块。
  const double bounded = std::clamp(corrected, device - block, device + block);
  // 仅实际出队到末帧才结束。提前触及曲尾的预测值不能截掉最后一段输出。
  if (bounded >= duration)
    return std::max(previous, device);
  return std::clamp(bounded, previous, duration);
}

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MEDIA_AUDIO_CLOCK_H_
