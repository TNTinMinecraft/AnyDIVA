#ifndef ANYDIVA_SRC_PHYSICS_SOLVER_FORCE_H_
#define ANYDIVA_SRC_PHYSICS_SOLVER_FORCE_H_

#include <span>

#include "physics/hair_constraints.h"

namespace anydiva::rig::solver {
/// 4815F0 和 4818D0 每轮重写链首外力和轴向倍率，角色事件仍保留在 playback。
void DispatchChainForce(Chain& chain, const OsageMotion::Playback& playback);

/// 47C8D0 只在超长时向圆心收缩，未超长时保留原始端点，避免额外的减加舍入。
Vec LimitHairDistance(Vec point, Vec center, float length);

/// 47E770 在反向限长后缩放预测位移。h 是步长倍率，不能直接乘入风、重力或旧速度。
Vec ScaleHairDisplacement(Vec prior, Vec predicted, float h);

/// 47DF00 第一遍只计算发束速度增量。两个数组均从角色的第一个节点开始，
/// chain.first 指向本链的首个自由点。锚点的速度在更新挂点后重新差分，等于零。
void AccumulateHairForces(const Chain& chain, const Mat& base, Vec world_wind,
                          const OsageMotion::Effector& gravity_override,
                          std::span<const Particle> particles,
                          std::span<Scratch> scratch);

/// 47E24D 在临时父姿态中修正速度增量，不对真实端点应用铰链限位。
void RestoreHairShape(const Chain& chain, Mat frame,
                      std::span<const Particle> particles,
                      std::span<Scratch> scratch);

/// 47E590 用修正后的速度增量生成预测位置。旧位置保留至碰撞完成，供最终速度差分。
void IntegrateHair(const Chain& chain, std::span<const Particle> particles,
                   std::span<Scratch> scratch);
}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_SOLVER_FORCE_H_
