#ifndef ANYDIVA_SRC_PLAYER_ACTOR_CLOCK_H_
#define ANYDIVA_SRC_PLAYER_ACTOR_CLOCK_H_

#include <algorithm>
#include <chrono>
#include <cmath>

#include "physics/step_units.h"

namespace anydiva::player {

/// 只在主画面推进计时。切歌、暂停、换装、定位的等待时间不属于下一次积分。
class ActorClock {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr double kUnseen = -999.;

  /// 暂停保留粒子，定位则要求第一次重新构造确定性姿态。
  void Reset(bool seek = false) { seek_ = seek_ || seek; }

  /// 返回一次合并积分的倍率，零表示离线重建。正常播放使用音频秒差，
  /// 这样骨骼、外层变换、发链和衣料共享同一时间基准。now 仅保留在
  /// 接口中供调用方传入稳定时钟，不能参与物理倍率计算。
  void Begin(double seconds, bool playing, double capture_fps,
             Clock::time_point now = Clock::now()) {
    constexpr double kClockJitter = 1.0 / 30.0;
    (void)now;
    ratio_ = 0.f;
    interactive_ = false;
    if (seconds == seconds_ && !seek_)
      return;
    // 音频设备偶尔会在同一呈现周期内回报较早的样本。和 ActorRig 的
    // 连续采样保护保持同一边界，丢弃这个回退并保留最后接受的音频时刻，
    // 使下一次前进只计算真正未消费的时间。
    if (!seek_ && seconds < seconds_ && seconds_ - seconds <= kClockJitter)
      return;
    const bool rebuild = seek_ || seconds < seconds_;
    previous_ = seconds_;
    seconds_ = seconds;
    seek_ = false;
    if (capture_fps > 0) {
      if (!rebuild)
        ratio_ = static_cast<float>(rig::solver::kStepsPerSecond / capture_fps);
      return;
    }
    interactive_ = !rebuild;
    if (!playing) {
      // 暂停键与下一次音轨取样之间可能还有尾差。若确实前进，按音频
      // 增量完成这一小段实时积分，不能用固定的完整一步放大尾差。
      if (!rebuild) {
        const double delta = seconds - previous_;
        if (std::isfinite(delta) && delta > 0. && delta <= kClockJitter)
          ratio_ = static_cast<float>(
              std::clamp(delta * rig::solver::kStepsPerSecond, 0., 4.));
      }
      return;
    }
    if (!rebuild) {
      // 不在这里截去超出四步的时间。动作和粒子共用倍率，截断会让动作
      // 一直慢到下一次派发。是否漏采姿态由 AdvancePose 单独判断。
      const double delta = seconds - previous_;
      if (std::isfinite(delta) && delta > 0.)
        ratio_ = static_cast<float>(delta * rig::solver::kStepsPerSecond);
    }
  }

  /// 非均匀回放只使用相邻两次观测的脚本秒数。它不代表原游戏进程的墙钟计时。
  void BeginRecorded(double seconds) {
    const double delta = seconds - seconds_;
    Begin(seconds, false, delta > 0. ? 1. / delta : 0.);
  }

  /// 回放实测倍率时，首拍也有积分。重复的截图预热和暂停刷新不能再次消费。
  void BeginMeasured(double seconds, float ratio) {
    const bool first = seek_ || seconds > seconds_;
    BeginRecorded(seconds);
    if (first && seconds_ == seconds)
      ratio_ = ratio;
  }

  /// 同一拍的场景、相机、测光和演员必须使用同一个已接受的时刻。
  double Time() const { return seconds_; }

  /// 历史拍照不允许在主视口的实播更新前改写演员历史。
  bool IsCurrent(double seconds) const { return seconds == seconds_; }

  /// 连续呈现每拍对应一次演员更新。缺失已呈现的姿态时补算中间步，
  /// 最后一步由调用方连同蒙皮提交。录制序列始终保留原始倍率。
  template <class Advance>
  float AdvancePose(double sampled, Advance advance) const {
    if (!interactive_ || sampled == kUnseen || sampled >= seconds_)
      return ratio_;
    constexpr int kMaxSubsteps = 60;
    // 590560 每拍派发一次，分阶段的链不跟随合并倍率。把一个长拍拆成
    // 多拍会重复调用约束和碰撞。只在本机长时间挂起时保留稳定性保护，
    // 四分之一秒是本机保护边界，并非 ROM 中的步长上限。
    constexpr double kResumeGap = .25;
    constexpr double kMaxCatchupStep = 4.;
    const double gap = seconds_ - sampled;
    if (sampled == previous_ && ratio_ > 0.f && gap <= kResumeGap)
      return ratio_;
    const double elapsed = gap * rig::solver::kStepsPerSecond;
    if (!std::isfinite(elapsed) || elapsed > kMaxSubsteps * kMaxCatchupStep)
      return 0.f;
    const int count =
        std::clamp(static_cast<int>(std::round(elapsed)), 1, kMaxSubsteps);
    const auto step = static_cast<float>(elapsed / count);
    for (int i = 1; i < count; ++i)
      advance(std::lerp(sampled, seconds_, double(i) / count), step);
    return step;
  }

  /// 舞台监视器若与主画面同帧，只采样一次。
  float Ratio(double seconds) const {
    return seconds == seconds_ ? ratio_ : 0.f;
  }

 private:
  double seconds_ = kUnseen;
  double previous_ = kUnseen;
  bool interactive_{};
  float ratio_{};
  bool seek_ = true;
};

}  // namespace anydiva::player

#endif  // ANYDIVA_SRC_PLAYER_ACTOR_CLOCK_H_
