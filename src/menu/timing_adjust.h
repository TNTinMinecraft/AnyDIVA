#ifndef ANYDIVA_SRC_MENU_TIMING_ADJUST_H_
#define ANYDIVA_SRC_MENU_TIMING_ADJUST_H_

#include <cmath>
#include <cstdint>

#include "app/preferences.h"

namespace anydiva::menu_settings {

/// 普通控制器的三轮简易校准。时间与游戏目标的固定 16 ms 修正无关。
/// 只维护一次测量，不写存档。调用方在结果页接受后才改写普通全曲值。
class TimingAdjust {
 public:
  static constexpr int kRounds = 3;
  static constexpr int kTargetUs = 2'000'000;
  static constexpr int kEndUs = 2'400'000;

  /// 输入相邻更新间隔（微秒）和本轮确认边沿，返回是否该播放提示音。
  /// 超过该轮时限才换轮，不结转尾差。空轮消耗轮次但不计入平均值。
  bool Advance(int delta_us, bool confirm) {
    if (Finished() || delta_us < 0)
      return false;
    elapsed_us_ += delta_us;
    tone_us_ += delta_us;
    const bool tone = tone_us_ >= kTargetUs / 4 - kBiasUs;
    if (tone)
      tone_us_ = 0;
    if (elapsed_us_ > kEndUs) {
      ++round_;
      elapsed_us_ = 0;
      tone_us_ = -66'000;
      taken_ = false;
    } else if (confirm && !taken_ && elapsed_us_ >= 1'850'000 &&
               elapsed_us_ <= 2'150'000) {
      // 64EF8A..64EFEE 采样窗以 2000 ms 为中心，只有样本误差再减 18 ms。
      sum_us_ += int(elapsed_us_) - kTargetUs - kBiasUs;
      ++valid_;
      taken_ = true;
    }
    return tone || confirm;
  }

  /// 64F163..64F1C4 先单精度求均值，再换算毫秒并向远离零的方向舍入半数。
  int ResultMs() const {
    if (!valid_)
      return 0;
    const float mean_ms = float((float(sum_us_) / valid_) * .001);
    return ClampTimingMs(int(std::lround(mean_ms)));
  }

  /// 界面在第三轮结束后只显示草稿及确认提示。
  bool Finished() const { return round_ == kRounds; }

  int Round() const { return round_ + 1; }

  int Valid() const { return valid_; }

  int ElapsedUs() const { return int(elapsed_us_); }

  bool Taken() const { return taken_; }

 private:
  static constexpr int kBiasUs = 18'000;
  int round_{}, valid_{}, sum_us_{};
  std::int64_t elapsed_us_{}, tone_us_{-66'000};
  bool taken_{};
};

}  // namespace anydiva::menu_settings

#endif  // ANYDIVA_SRC_MENU_TIMING_ADJUST_H_
