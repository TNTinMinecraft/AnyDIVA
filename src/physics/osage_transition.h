#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_TRANSITION_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_TRANSITION_H_

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

#include "animation/rig_math.h"

namespace anydiva::rig::physics_detail {

/// 对应 480F23 的两字键。先按 float 放大，半值远离零。超出可表示范围的帧
/// 不参与查找，不能把损坏的时间当作第零帧覆盖已准备好的状态。
using OsageKey = std::pair<std::uint32_t, std::uint32_t>;

inline std::optional<OsageKey> MakeOsageKey(int motion, float frame) {
  const float scaled = frame * 1000.f;
  const float key = scaled + std::copysign(.5f, scaled);
  if (!std::isfinite(key) || key < std::numeric_limits<std::int32_t>::min() ||
      key >= 2147483648.f)
    return std::nullopt;
  return OsageKey{static_cast<std::uint32_t>(motion),
                  static_cast<std::uint32_t>(static_cast<std::int32_t>(key))};
}

/// 1A6E20 使用挂点线性部分的转置。点先减平移，方向和速度直接投影。
inline Vec ProjectOsageVector(const Mat& anchor, Vec v) {
  return {Dot({anchor[0], anchor[1], anchor[2]}, v),
          Dot({anchor[4], anchor[5], anchor[6]}, v),
          Dot({anchor[8], anchor[9], anchor[10]}, v)};
}

/// 每个自由节点在 N+A0…C7 保留的数据。长度是沿骨轴的局部推进量，
/// 速度以米/固定步为单位。碰撞计数、外力、挂点本身均不在载荷内。
struct OsageLocal {
  Vec point, velocity, angles;
  float span{};

  /// 4800BC 在最终约束和速度反馈之后写入，不能从插值显示姿态回推。
  static OsageLocal Capture(const Mat& anchor, Vec tip, Vec speed, Vec angles,
                            float span) {
    return {ProjectOsageVector(anchor, tip - Pos(anchor)),
            ProjectOsageVector(anchor, speed), angles, span};
  }

  /// 47EC20 先恢复世界速度，再恢复位置。47ED6D 的单精度乘加按两对分组，
  /// 不能先算完整旋转再加平移，远离原点时的舍入差会进入下一步的速度差分。
  void Restore(const Mat& anchor, Vec& tip, Vec& speed) const {
    speed = TransformVector(anchor, velocity);
    const auto position = [&](int row) {
      return (anchor[row] * point.x + anchor[4 + row] * point.y) +
             (anchor[8 + row] * point.z + anchor[12 + row]);
    };
    tip = {position(0), position(1), position(2)};
  }
};

static_assert(sizeof(OsageLocal) == 40);

/// 47EF15 的普通跟随只写位置。上一参考和当前参考是独立输入，不能旋转已有速度。
inline Vec FollowOsagePoint(Vec tip, const Mat& prior, const Mat& next,
                            float factor) {
  if (!(factor > 0))
    return tip;
  const auto q = ProjectOsageVector(prior, tip - Pos(prior));
  return Lerp(tip, TransformPoint(next, q), factor);
}

/// 4C6999 普通候选使用演员指定的正数轮次。事件覆盖值可以为零，表示无需额外推进。
inline int WarmupIterations(int actor_count, int event_override) {
  return event_override >= 0 ? event_override
         : actor_count > 0   ? actor_count
                             : 60;
}

}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_TRANSITION_H_
