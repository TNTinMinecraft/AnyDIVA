#ifndef ANYDIVA_SRC_PLAYER_CAMERA_TIMER_H_
#define ANYDIVA_SRC_PLAYER_CAMERA_TIMER_H_

#include <chrono>
#include <cmath>
#include <optional>

namespace anydiva::player {

/// 原版任务同时采累计脚本时间和单拍时长。只有后者喂给已派发的编辑镜头。
class CameraTimer {
 public:
  using Clock = std::chrono::steady_clock;

  void Reset() { previous_.reset(); }

  /// 与主画面取音频游标同时调用一次。首次、暂停和时钟不连续时返回零，
  /// 让镜头按脚本重建，避免把等待设备、拖动或暂停的时间误计入镜头。
  float Sample(double seconds, bool playing,
               Clock::time_point now = Clock::now()) {
    if (!playing) {
      Reset();
      return 0.f;
    }
    const auto last = previous_;
    // 音频缓冲区短暂欠载时，主画面可能重复提交同一时刻。镜头此时
    // 不积分，下一拍应从上一次有效推进计时，不能丢掉中间的墙钟间隔。
    if (last && seconds == last->seconds)
      return 0.f;
    previous_ = Tick{seconds, now};
    if (!last || seconds < last->seconds || now <= last->time)
      return 0.f;
    const auto us =
        std::chrono::duration_cast<std::chrono::microseconds>(now - last->time)
            .count();
    // 61F78D、266516 先量化至微秒，再将纳秒转单精度秒。
    const float step = static_cast<float>(us * 1000) * 1.e-9f;
    constexpr double kMaxSkew = 1. / 30.;
    if (std::abs(step - (seconds - last->seconds)) > kMaxSkew)
      return 0.f;
    return step;
  }

 private:
  struct Tick {
    double seconds;
    Clock::time_point time;
  };

  std::optional<Tick> previous_;
};

}  // namespace anydiva::player

#endif  // ANYDIVA_SRC_PLAYER_CAMERA_TIMER_H_
