#ifndef ANYDIVA_SRC_PHYSICS_HAIR_TRANSITION_H_
#define ANYDIVA_SRC_PHYSICS_HAIR_TRANSITION_H_

#include <algorithm>
#include <cmath>
#include <vector>

#include "animation/rig_math.h"
#include "physics/step_units.h"

namespace anydiva::rig::physics_detail {

/// 固定步定位时允许衔接相邻样本的方向。实时写骨始终使用本次物理解。
/// 快照使用头部局部空间，随检查点复制，绝不使用屏幕时间或上次绘制的临时矩阵。
struct HairTransition {
  double start{};
  float duration{};
  std::vector<Vec> local;

  /// 单位为 60 Hz 动作帧，允许亚帧。固定步可指定下一入口，限制过渡时长。
  void Begin(double tick, int next = -1) {
    start = tick;
    duration = .6f * solver::kStepsPerSecond;
    if (next > tick)
      duration = std::min(duration, float(next - tick) / 3.f);
  }

  /// 暂停或重复绘制不会改变权重。空状态可直接取当前解。
  float Weight(double tick) const {
    if (duration <= 0)
      return 1.f;
    const float t = float(std::clamp((tick - start) / duration, 0., 1.));
    return t * t * (3.f - 2.f * t);
  }

  /// 离线重放探针用相邻采样时刻复算旧版显示增量，供历史帧对照。
  /// 该比例只在已有旧方向时有意义，不参与实时积分与写骨。
  float Increment(double previous, double now) const {
    const float prior = Weight(previous);
    if (prior >= 1.f)
      return 1.f;
    return std::clamp((Weight(now) - prior) / (1.f - prior), 0.f, 1.f);
  }

  /// 在单位球面上转向当前物理解。接近反向时选取稳定的垂线，避免线性混合穿过零向量。
  static Vec Turn(Vec from, Vec to, float t) {
    if (t <= 0.f)
      return from;
    if (t >= 1.f)
      return to;
    const float cosine = std::clamp(Dot(from, to), -1.f, 1.f);
    if (cosine > .9995f)
      return Unit(Lerp(from, to, t), to);
    const Vec side = to - from * cosine;
    const Vec tangent =
        Unit(side, Unit(Cross(from, std::abs(from.x) < .8f ? Vec{1, 0, 0}
                                                           : Vec{0, 1, 0})));
    const float angle = std::acos(cosine) * t;
    return Unit(from * std::cos(angle) + tangent * std::sin(angle), to);
  }
};
}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_HAIR_TRANSITION_H_
