#include "physics/solver_force.h"

#include <cmath>

#include "physics/osage_rotation.h"
#include "physics/solver_internal.h"

namespace anydiva::rig::solver {
namespace {
// 47C580 先按实际长度判断短段。退化段仅替换 Y，随后再归一化。
// 水平段给出一份下拉，竖直段给出两份。两个相邻方向都使用当前节点的重量。
Vec Downward(Vec offset, float weight) {
  float length = Length(offset);
  if (length <= kGravity) {
    offset.y = kGravity;
    length = Length(offset);
  }
  const Vec q = offset / length;
  const float load = kGravity * weight;
  const float vertical = q.y * load;
  return {-(vertical * q.x), -load - (q.y * q.y) * load, -(q.z * vertical)};
}
}  // namespace

void DispatchChainForce(Chain& chain, const OsageMotion::Playback& playback) {
  const auto force = playback.Get(chain.group.part);
  chain.strength = force.strength;
  chain.gain = force.gain;
  // 损坏的装备表可能提供数百节的偏移。保留正常的放大系数，只在末节倍率
  // 可能使向量长度平方溢出时退回无增益，避免非有限值写入物理检查点。
  if (chain.gain > 1.f &&
      (chain.group.start + chain.nodes.size()) * std::log2(chain.gain) > 48.f)
    chain.gain = 1.f;
  // exf 是首个自由点之前的递乘次数。按原版逐次单精度相乘，q=0 且 exf=0
  // 时保留首点输入。后续各点由求力循环继续递乘，独立于装备自身的轴向恢复力。
  chain.push = force.force;
  for (int n = 0; n < chain.group.start; ++n)
    chain.push *= chain.gain;
}

Vec LimitHairDistance(Vec point, Vec center, float length) {
  const Vec delta = point - center;
  const float squared = Length2(delta);
  if (squared > length * length)
    return center + delta * (length / std::sqrt(squared));
  return point;
}

Vec ScaleHairDisplacement(Vec prior, Vec predicted, float h) {
  if (h == 1.f)
    return predicted;
  Vec delta = predicted - prior;
  const float length = Length(delta);
  if (length > 0)
    delta /= length;
  return prior + delta * (length * h);
}

void AccumulateHairForces(const Chain& chain, const Mat& base, Vec world_wind,
                          const OsageMotion::Effector& gravity_override,
                          std::span<const Particle> particles,
                          std::span<Scratch> scratch) {
  const auto& settings = chain.settings;
  const int end = chain.first + int(chain.nodes.size());
  // Wind::At 为调用方放大了 60 倍，先还原每步输入，再乘 R+1C。无风入口传零向量。
  const Vec wind = (world_wind / kStepsPerSecond) * settings.wind;
  const Vec axis = Axis(base);
  // 481314 的八字节写入同时清零风 Z 和 S+1EBC 的 b。未证实后续非零来源，
  // 沿用重置值 b=0。相邻速度差项始终独立于 b。
  const float drag = 1.f - settings.air;
  Vec previous = Pos(base);
  Vec previous_velocity{};
  Vec push = chain.push;
  for (int i = chain.first; i < end; ++i) {
    // 17127EB0 先写后乘。P[i]+00 由 SKP 决定，和组事件的 m、q 分别应用。
    const float force = settings.Axial(i - chain.first);
    const auto& node = chain.nodes[i - chain.first];
    const auto& p = particles[i];
    Vec gravity;
    if (gravity_override.active) {
      gravity = gravity_override.force / node.weight;
    } else {
      gravity = Downward(p.tip - previous, node.weight);
      if (i + 1 < end)
        gravity =
            (gravity + Downward(p.tip - particles[i + 1].tip, node.weight)) *
            .5f;
    }

    // 47E022–47E20A 的运算顺序。风不乘重量，分组外力乘重量，替代重力除重量。
    // 只要刚度为正便启用相邻速度差项，此处不能再乘刚度。
    Vec total = (force * axis) * chain.strength + gravity;
    total -= p.velocity * drag;
    total += push * node.weight;
    total += wind;
    if (settings.stiffness > 0)
      total -= (p.velocity - previous_velocity) * drag;
    auto& link = scratch[i];
    link.dv = total / node.mass;
    link.hit = false;
    link.friction = 1;
    previous = p.tip;
    previous_velocity = p.velocity;
    push *= chain.gain;
  }
}

void RestoreHairShape(const Chain& chain, Mat frame,
                      std::span<const Particle> particles,
                      std::span<Scratch> scratch) {
  Vec previous = Pos(frame);
  const int end = chain.first + int(chain.nodes.size());
  for (int i = chain.first; i < end; ++i) {
    const auto& node = chain.nodes[i - chain.first];
    const auto& p = particles[i];
    auto& dv = scratch[i].dv;
    const Vec target = TransformPoint(frame, node.step);
    const Vec trial = p.velocity + dv;
    const Vec limited = LimitHairDistance(p.tip + trial, previous, node.span);
    const Vec correction =
        ((target - limited) * chain.settings.stiffness) / node.mass;
    dv += correction;

    // 47E415 与 47E448 使用 trial + correction。限长点只参与算差，
    // 下一段的参考系沿局部 X 轴推进，位置与临时端点分别保留。
    const Vec next = p.tip + (trial + correction);
    frame = RotateOsage(frame, next - Pos(frame), chain.settings.order).bone;
    frame = Shifted(frame, Length(previous - next));
    previous = next;
  }
}

void IntegrateHair(const Chain& chain, std::span<const Particle> particles,
                   std::span<Scratch> scratch) {
  const int end = chain.first + int(chain.nodes.size());
  for (int i = chain.first; i < end; ++i) {
    const auto& p = particles[i];
    scratch[i].predicted = p.tip + (p.velocity + scratch[i].dv);
  }
}
}  // namespace anydiva::rig::solver

namespace anydiva::rig {
using namespace solver;

// 47DC80 按三个阶段处理全部 OSG 节点。衣物和身体使用各自的配置及外力组。
void Physics::Impl::PredictForces(const Chain& c, const Mat& base,
                                  Vec world_wind) {
  AccumulateHairForces(c, base, world_wind,
                       current.external.gravity_override.current,
                       current.particles, scratch);
  if (c.settings.stiffness <= 0)
    IntegrateHair(c, current.particles, scratch);
}

// 刚度为正的链需先恢复整条形状，再统一应用本轮速度增量。
void Physics::Impl::RestoreShape(const Chain& c, Mat frame) {
  RestoreHairShape(c, frame, current.particles, scratch);
  IntegrateHair(c, current.particles, scratch);
}
}  // namespace anydiva::rig
