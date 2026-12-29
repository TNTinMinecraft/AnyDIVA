#ifndef ANYDIVA_SRC_MEDIA_AUDIO_CLOCK_H_
#define ANYDIVA_SRC_MEDIA_AUDIO_CLOCK_H_

#include <algorithm>

namespace anydiva {

inline constexpr int kAudioBlockFrames = 512;

/// 在两次设备出队之间估算以秒为单位的播放位置。设备按整块更新，
/// 主画面与输入可以更频繁地读取。仅对同一次播放单调，定位由 Audio 重设起点。
inline double EstimateAudioCursor(double previous, double device,
                                  double elapsed, double duration,
                                  int sample_rate) {
  if (device >= duration)
    return duration;
  const double block = static_cast<double>(kAudioBlockFrames) / sample_rate;
  // 在约 16 个块的时间内修正持续的频率差。按真实间隔加权，重复读取不推进。
  const double delta = std::max(0., elapsed);
  const double predicted = previous + delta;
  const double weight = delta / (delta + 16. * block);
  const double corrected = predicted + weight * (device - predicted);
  // 设备停顿时最多预读一块。主线程卡顿或音频回调突然赶上时也只允许落后一块。
  const double bounded = std::clamp(corrected, device - block, device + block);
  return std::clamp(bounded, previous, duration);
}

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MEDIA_AUDIO_CLOCK_H_
