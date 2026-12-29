#include <algorithm>

#include "physics/osage_rotation.h"
#include "physics/osage_scale.h"
#include "physics/solver_force.h"
#include "physics/solver_internal.h"

namespace anydiva::rig {
using namespace solver;

namespace {
// 47C690 实时姿态只写入 Y/Z，保留恢复时读回的 X。角度与本次写骨保持一致。
void SaveAngles(Scratch& s, const OsageRotation& rotation) {
  s.local_angles.y = rotation.y;
  s.local_angles.z = rotation.z;
}

// 本地穿入复核只接受原版碰撞测试命中的点，轴心或球心处不虚构推出方向。
Vec RemainingContact(const Settings& settings, Vec point, float radius) {
  Vec deepest{}, delta{};
  for (const auto& shape : settings.shapes) {
    if (shape.ContactDelta(point, radius, delta) &&
        Length2(delta) > Length2(deepest))
      deepest = delta;
  }
  return deepest;
}

// 二次限长可能把刚推出的端点拉回胶囊内。只对能够独立调整的链补偿。
// 无法得到更安全的方向时，保留原始段末，避免用骨轴反算点导致无碰撞帧漂移。
bool ResolveResidual(const Chain& chain, int j, const Mat& frame, Vec root_axis,
                     Vec desired, const Particle& prior, Scratch& s) {
  const auto& cfg = chain.settings;
  const auto& node = chain.nodes[j];
  const bool tail = GuardedTail(chain);
  const Vec push = RemainingContact(cfg, s.predicted, node.radius);
  const Mat original = s.world;
  const bool at_root = tail && j < 4;
  if (Length2(push) > (tail ? kDisplayGap2 : kContactTolerance2)) {
    s.hit = true;
    if (at_root ||
        (tail && Length2(prior.velocity) > node.radius * node.radius)) {
      ProjectLinkContact(frame, cfg, node, s, push);
    } else {
      FitHairContact(frame, cfg, node, desired, prior.direction, root_axis,
                     tail, s);
    }
  }
  if (j > 0 && Dot(Axis(frame), Axis(s.world)) < 0)
    FitHairBend(frame, cfg, node, j, prior.direction, at_root, s);
  return s.world != original;
}
}  // namespace

// 47F15E / 47EA4D 供依附链读取临时骨矩阵。只修正过短或超过限角的端点，
// 不保存正式段长和速度。碰撞结束后由阶段 5 再用最终位置写骨。
void Physics::Impl::WriteEarlyPose(int index, EarlyPose phase) {
  const auto& chain = chains[index];
  Mat frame = Mul(current.parents[index], chain.frame);
  const float height = physics_detail::HairScale(frame, hair_height);
  Vec parent = Pos(frame);
  int k = chain.first;
  for (const auto& node : chain.nodes) {
    auto& point = phase == EarlyPose::kTransported ? current.particles[k].tip
                                                   : scratch[k].predicted;
    const auto end =
        FinishOsageSegment(frame, parent, point, node.span * height,
                           chain.settings.order, node.limits, height);
    scratch[k].world = end.rotation.bone;
    point = end.tip;
    parent = point;
    frame = end.next;
    ++k;
  }
}

// 47F770 先处理目标链，再分别走分阶段的二次限长或合并入口的逐节接触。
// 骨矩阵原点是段首，实际粒子在段末。只有短段和铰链越界时两者才强制对齐。
void Physics::Impl::FitHairPose(int index, float scale, bool warm) {
  const auto& c = chains[index];
  const auto& cfg = c.settings;
  Mat frame = Mul(current.parents[index], c.frame);
  const float height = physics_detail::HairScale(frame, hair_height);
  Vec parent = Pos(frame);
  const Vec root_axis = Axis(frame);
  const bool merged = cfg.route.Combined();
  const bool restoring =
      c.head && !warm && !raw_osage && scale > 0 && HairRebased();
  // 47FC5B–47FF7B 合并槽先限长再推出。运行时必须让接触后的段长和位移
  // 进入写骨与速度反馈。即使类型为 0，未进阶段表的链也会走这条路径。
  // 完整快照开始的换位片段采用同一接触顺序。只在入口步跳过二次投影
  // 会在下一拍把父链的修正放大到子链，导致逐帧与连续播放不一致。
  const bool merged_contact =
      merged && scale > 0 && (runtime_step || current.relocated_hair);
  // 步长为零时原版跳过点和段通道。恢复时若缺少快照，须一次性处理已嵌入身体的根段，
  // 否则位置会一直冻结在碰撞体内部。连续的替代重力段仍只走原始积分。
  const bool protect = c.head && !merged_contact && !warm && !raw_osage &&
                       !c.skip_bound && cfg.route.calc_type != 1 &&
                       !cfg.shapes.empty() && !PinnedStrand(c) &&
                       (!current.external.gravity_override.current.active ||
                        (scale == 0 && HairRebased()));
  if (c.target >= 0) {
    for (int j = 0; j < int(c.nodes.size()); ++j) {
      auto& tip = scratch[c.first + j].predicted;
      tip = AvoidTarget(tip, c.nodes[j].radius, chains[c.target], c);
    }
  }
  for (int j = 0; j < int(c.nodes.size()); ++j) {
    const auto& node = c.nodes[j];
    auto& s = scratch[c.first + j];
    if (merged)
      ProjectMerged(index, j, parent, scale);
    // 分阶段解算在写骨前再限一次父段。合并槽仅在固定步兼容路径或
    // 零步长恢复时对命中点和依附链额外限长，避免肘部反折传给子链。
    // 47FE4E 比较世界长度。骨轴自身已经包含模型身高，最终写骨时再
    // 换回沿该轴的局部步长，不能让每次短段修正都产生额外的粒子速度。
    const float length = node.span * height;
    if (!merged || (protect && (s.hit || c.parent >= 0)))
      s.predicted = LimitHairDistance(s.predicted, parent, length);
    const Vec desired = s.predicted - Pos(frame);
    const auto end = FinishOsageSegment(frame, parent, s.predicted, length,
                                        cfg.order, node.limits, height);
    s.world = end.rotation.bone;
    s.span = end.step;
    s.predicted = end.tip;
    // 47E590 结束后直接写骨和反馈速度。实播若再次推出，下一拍会沿用
    // 一个原版不存在的接触冲量。只在无实测时钟的离线定位保留穿插保护。
    if (protect && !runtime_step &&
        ResolveResidual(c, j, frame, root_axis, desired,
                        current.particles[c.first + j], s)) {
      SaveAngles(s, RotateOsage(frame, Axis(s.world), cfg.order));
      frame = Shifted(s.world, s.span);
      s.predicted = Pos(frame);
    } else {
      SaveAngles(s, end.rotation);
      frame = end.next;
    }
    parent = s.predicted;
  }
  // 原版快照缺失时，搬移后的旧姿态可能落在新身体内部。仅对深接触的
  // 恢复步尝试整束回收，后续速度差分仍使用搬移后的起点。
  const bool refit = restoring && !c.skip_bound && scale == 1 && !merged &&
                     FitTransportedTail(index);
  if (refit) {
    frame = Mul(current.parents[index], c.frame);
    for (int j = 0; j < int(c.nodes.size()); ++j) {
      auto& s = scratch[c.first + j];
      SaveAngles(s, RotateOsage(frame, Axis(s.world), cfg.order));
      frame = Shifted(s.world, s.span);
      s.predicted = Pos(frame);
    }
  }
}

// 只有正式积分更新速度。入段时的接触预处理也使用同一份约束，但不消耗时间。
void Physics::Impl::FinishHair(int index, float scale, bool warm) {
  FitHairPose(index, scale, warm);
  const auto& c = chains[index];
  const auto& cfg = c.settings;
  for (int j = 0; j < int(c.nodes.size()); ++j) {
    auto& p = current.particles[c.first + j];
    auto& s = scratch[c.first + j];
    // 47FFAB 起点为挂点补偿后的粒子。接触和限角位移也进入反馈，不能用入射速度覆盖。
    const float keep = s.hit ? std::min(s.friction, cfg.friction) : 1.f;
    const auto speed = OsageVelocity(s.predicted, p.tip, scale, keep);
    p.velocity = speed.limited;
    p.tip = s.predicted;
    p.span = s.span;
    p.direction = Unit(Axis(s.world), p.direction);
  }
}

// h<=0 且没有恢复请求时，跳过预测、接触和速度回写。子链仍需要正确的挂点，
// 因此从已有方向重建只读矩阵，不能使用上个显示子帧留下的 scratch。
void Physics::Impl::HoldHair(int index, const Frame& input) {
  const auto& c = chains[index];
  Mat parent = ParentFrame(c, input);
  Transport(index, parent);
  current.parents[index] = parent;
  Mat frame = Mul(parent, c.frame);
  for (int j = 0; j < int(c.nodes.size()); ++j) {
    const auto& p = current.particles[c.first + j];
    auto& s = scratch[c.first + j];
    s.world =
        RotateOsage(frame, p.direction, c.settings.order, &c.nodes[j].limits)
            .bone;
    s.predicted = p.tip;
    s.span = p.span;
    s.hit = false;
    s.friction = 1;
    frame = Shifted(s.world, s.span);
  }
}
}  // namespace anydiva::rig
