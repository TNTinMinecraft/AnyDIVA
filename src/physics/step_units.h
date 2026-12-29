#ifndef ANYDIVA_SRC_PHYSICS_STEP_UNITS_H_
#define ANYDIVA_SRC_PHYSICS_STEP_UNITS_H_

#include <algorithm>
#include <cmath>

namespace anydiva::rig::solver {
/// 舞台坐标以米计。OSG 和 CLS 的速度以米/固定步计，外力和重力以米/固定步²计。
inline constexpr float kStepsPerSecond = 60.f;
/// 对应原始 197200。解算器向下施加，MOTHEAD 的重力补偿向世界 Y 正向施加。
inline constexpr float kGravity = .00299444492f;

/// 2B7370 / 2B73B0 的已生效计时输入。正式播放每次更新采一次间隔，固定步默认为 1。
/// script_delta_s 只接受显式脚本校时，不可写入相邻歌曲时刻的差值。
struct OsageClock {
  float base = 1.f;
  float merged_ratio = 1.f;
  float script_delta_s = 0.f;

  /// 2B7370 比率开关关闭时由调用方保留原始 base；开启时比值不能让模拟减速。
  static float ScaledBase(float value, float numerator, float denominator) {
    return denominator > 0 ? value * std::max(numerator / denominator, 1.f)
                           : value;
  }

  /// 2B6F20 仅常规合并槽 4 需要计时修正。CCCC50 比十进制 0.00006f 高一个 ULP。
  static float MergedRatio(float elapsed_us, float correction_us) {
    const float duration =
        correction_us > 0 ? (elapsed_us - correction_us) * .5f : elapsed_us;
    return std::max(.01f, duration * 6.000000212225132e-5f);
  }

  /// 594748 / 59497E 脚本校时替换基础步长，首层混合最后覆盖角色倍率。
  float Step(float actor, bool merged, bool blending) const {
    if (blending)
      return 1.f;
    if (script_delta_s > 0)
      return (std::trunc(script_delta_s * kStepsPerSecond + .1f) + 1.f) * actor;
    return (merged ? base * merged_ratio : base) * actor;
  }
};
}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_STEP_UNITS_H_
