#ifndef ANYDIVA_SRC_EFFECTS_PARTICLE_MOTION_H_
#define ANYDIVA_SRC_EFFECTS_PARTICLE_MOTION_H_

#include <algorithm>
#include <cstddef>

#include "animation/rig_math.h"

namespace anydiva::glitter {

/// DVE 模板的运动参数。初速度和阻力由加载器换成每秒尺度，
/// 加速度已经是世界坐标的米每秒平方。碰撞只使用世界水平面。
struct MotionForces {
  rig::Vec gravity;
  float speed;
  float drag;
  float floor;
  bool collide;
};

/// 原版每次呈现只积分一次。保留实际上一拍的粒子位置，供反弹和朝向使用。
struct Motion {
  rig::Vec previous{}, position{}, direction{};
  float elapsed{}, impact{};
  std::size_t consumed{};
  unsigned int contacts{};

  /// 417CF0 使用曲线更新前的年龄和本次步长，不能先把整段时间均分。
  /// 传入的步长单位为 1/60 秒。只有从上方下穿时才消耗一次碰撞随机数。
  template <class Scatter>
  void Advance(const MotionForces& f, float step, Scatter scatter) {
    constexpr float kHz = 60.f;
    const float dt = step / kHz;
    const float age = elapsed / kHz;
    const float start = age - impact - dt;
    const float drag = f.drag * dt;
    const float speed = std::max(0.f, f.speed - drag * start + .5f * drag * dt);
    rig::Vec delta = f.gravity * (dt * (start + .5f * dt));
    if (speed >= .01f)
      delta += direction * (speed * dt);
    previous = position;
    position += delta;
    if (f.collide && previous.y > f.floor && position.y <= f.floor) {
      // 417E72 保存碰撞前的高度。反射方向取实际位移，水平分量不归一化。
      direction = (position - previous) * scatter(contacts++) * kHz;
      direction.y = -direction.y;
      position.y = previous.y;
      impact = age;
    }
    elapsed += step;
    ++consumed;
  }
};

}  // namespace anydiva::glitter
#endif  // ANYDIVA_SRC_EFFECTS_PARTICLE_MOTION_H_
