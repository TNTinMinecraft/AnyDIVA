#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_ROTATION_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_ROTATION_H_

#include <array>

#include "animation/rig_math.h"

namespace anydiva::rig {

/// 47C690 输出段首关节矩阵和实际写入角缓存的两个弧度值。
struct OsageRotation {
  Mat bone;
  float y, z;
  bool clipped;
};

/// direction 是世界空间位移，不含父平移。order 为 1 时先 Y 后 Z，
/// 其他情况先 Z 后 Y。实时铰链传 Y 下上界、Z 下上界，OPD 求向不传界限。
OsageRotation RotateOsage(const Mat& frame, Vec direction, int order,
                          const std::array<float, 4>* limits = nullptr);

/// 段末粒子与下一关节的矩阵原点可能不同，后继段分别使用这两项。
struct OsageSegment {
  OsageRotation rotation;
  Mat next;
  Vec tip;
  float step;
  bool short_segment;
};

/// 47FE4E 接收已完成本阶段碰撞及距离约束的端点。parent 是上一实际端点，
/// length 是已乘 X 缩放的模型段长，均用世界空间米制。axis_scale 是
/// 骨轴已包含的正身高倍率，返回的 step 为局部推进量。
OsageSegment FinishOsageSegment(const Mat& frame, Vec parent, Vec tip,
                                float length, int order,
                                const std::array<float, 4>& limits,
                                float axis_scale = 1.f);

/// h 为以 60 Hz 固定步为单位的时间增量，速度上限单位为米每固定步。
float OsageSpeedLimit(float h);

/// 分别保存接触衰减前、衰减后和最终限幅后的速度，便于区分实际位移和反馈。
struct OsageSpeeds {
  Vec raw, damped, limited;
};

/// friction 为已合成的接触系数，无碰撞时传 1。恢复步 h<=0 返回零速度。
OsageSpeeds OsageVelocity(Vec tip, Vec previous, float h, float friction);

}  // namespace anydiva::rig

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_ROTATION_H_
