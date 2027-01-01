#ifndef ANYDIVA_SRC_DEBUG_FRAME_RATE_H_
#define ANYDIVA_SRC_DEBUG_FRAME_RATE_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <numeric>

namespace anydiva {

/// 主线程按实际提交间隔取样，独立于媒体时钟和调试 CSV 的录制状态。
class FrameRate {
 public:
  void Clear() { next_ = count_ = 0; }

  void Push(float milliseconds) {
    if (!std::isfinite(milliseconds) || milliseconds <= 0.f)
      return;
    samples_[next_] = milliseconds;
    next_ = (next_ + 1) % samples_.size();
    count_ = std::min(count_ + 1, samples_.size());
  }

  /// 最近至多 60 帧的总帧数除以总秒数，避免短帧的瞬时 FPS 拉高均值。
  float Fps() const {
    const auto n = std::min(count_, kRecent);
    double total = 0;
    for (std::size_t i = 0; i < n; ++i)
      total += samples_[(next_ + samples_.size() - 1 - i) % samples_.size()];
    return n ? float(1000. * n / total) : 0.f;
  }

  /// 最慢 1% 帧的平均帧时换算为 FPS。满 100 帧前返回 0 表示样本不足。
  float Low() const {
    if (count_ < 100)
      return 0.f;
    const auto n = (count_ + 99) / 100;
    // 只选出最长的至多 6 个间隔，保留环形缓冲区内的原始帧序。
    std::array<float, kCapacity / 100> slow;
    const auto end = std::partial_sort_copy(
        samples_.begin(), samples_.begin() + count_, slow.begin(),
        slow.begin() + n, std::greater<float>{});
    return float(1000. * n / std::accumulate(slow.begin(), end, 0.));
  }

 private:
  static constexpr std::size_t kRecent = 60, kCapacity = 600;
  std::array<float, kCapacity> samples_{};
  std::size_t next_{}, count_{};
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_DEBUG_FRAME_RATE_H_
