#ifndef ANYDIVA_SRC_PLATFORM_METAL_PACING_H_
#define ANYDIVA_SRC_PLATFORM_METAL_PACING_H_

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace anydiva::platform {

// 仅在实测呈现节拍接近 60 Hz 时调整取样相位，不改变音频或脚本时钟。
class MetalCadence {
 public:
  using Time = std::chrono::steady_clock::time_point;
  static constexpr auto kMaxWait = std::chrono::milliseconds(4);

  void Presented(Time time) {
    using namespace std::chrono_literals;
    if (time <= last_)
      return;
    const auto gap = time - last_;
    if (gap >= 15ms && gap <= 18ms) {
      consecutive_ = std::min(3, consecutive_ + 1);
    } else {
      consecutive_ = 0;
      // 短时间反复漏刷新时优先保帧率，缩短等待以增加渲染余量。
      if (last_ != Time{} && gap > 25ms) {
        if (miss_ != Time{} && time - miss_ < 1s)
          recover_until_ = time + 3s;
        miss_ = time;
      }
    }
    last_ = time;
  }

  Time Deadline(Time now, std::uint64_t queued, bool fullscreen) const {
    using namespace std::chrono_literals;
    if (queued >= 3)
      return now + kMaxWait;
    if (!queued || consecutive_ < 3 || last_ > now)
      return now;
    // 有一帧在途时，新画面最早在第二次刷新呈现。全屏下尽量在预测呈现
    // 前 29 ms 取样。排队过多时分几拍消化，呈现回调也可提前结束等待。
    if (fullscreen && now >= recover_until_) {
      const auto refresh = last_ + (queued == 1 ? 33333us : 50000us);
      return std::clamp(refresh - 29ms, now, now + kMaxWait);
    }
    // 窗口合成或连续漏刷时让出更多渲染时间，保留原来的三缓冲节拍。
    if (queued == 1)
      return now;
    return std::clamp(last_ + (now < recover_until_ ? 8ms : 12ms), now,
                      now + kMaxWait);
  }

 private:
  Time last_{}, miss_{}, recover_until_{};
  int consecutive_{};
};

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_METAL_PACING_H_
