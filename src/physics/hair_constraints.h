#ifndef ANYDIVA_SRC_PHYSICS_HAIR_CONSTRAINTS_H_
#define ANYDIVA_SRC_PHYSICS_HAIR_CONSTRAINTS_H_

#include <cstddef>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "animation/rig_math.h"
#include "physics/osage_motion.h"
#include "physics/solver_common.h"

namespace anydiva::rig::solver {
/// 一个 OSG 关节及它在原始资源中的长度、惯量和转角约束。
struct Node {
  std::string name, sibling_name;
  int sibling = -1;
  float span, spacing, radius, weight, mass;
  Mat rest, rotation, inv;
  Vec step;
  Limits limits;
};

struct Chain {
  std::string object, name, external, anchor, fallback;
  Mat reference, frame;
  bool head{}, end_parent{};
  OsageMotion::Follow::Group follow_group = OsageMotion::Follow::kOther;
  int first{}, parent = -1, depth{}, target = -1;
  Settings settings;
  Mat local{};
  OsageGroups::Group group{};
  Vec push{};
  float strength = 1, gain = 1;
  int track_offset{};
  std::size_t source{};
  bool recorded = false;
  bool skip_bound{};    // 0x4A 只跳过积分中的绑骨点与段，初姿和静态舞台仍有效。
  bool has_children{};  // B+5A，后续 OSG 依赖本链提前写入的骨矩阵。
  float parent_end_span{};  // 父链尾骨的静止长度，与碰撞后的粒子距离分开。
  std::vector<Node> nodes;
  std::vector<std::pair<int, int>> links;

  // index 为本链局部节点，other 为同层相邻链的全局节点。
  struct Width {
    int index, other;
    float spacing;
  };

  std::vector<Width> widths;

  // ROM 绑定在 Resolve 时确定尾骨长度。直接构造且无绑定表的链沿用调用者给定的长度。
  float ParentEndSpan(float fallback) const {
    return parent_end_span > 0.f ? parent_end_span : fallback;
  }

  // 绑定 OSG 的局部根变换、逐节惯性和关节限位。动作覆盖会重用已有绑定姿态。
  void Prepare(const Mat& root_frame, const Parameters& params);
};

// OSG 端点与累计速度均在世界空间，span 是沿关节局部 X 轴推进的长度。
struct Particle {
  Vec tip, velocity, direction;
  float span{};
};

// 同一节点的临时预测值、插值起点与显示关节。绘制可重用 world，但不能覆盖 Particle。
struct Scratch {
  Vec predicted, previous;
  float prior_span{}, span{};
  Mat world{};
  bool hit{};
  float friction = 1;
  Vec local_angles{};  // 47C690 的局部转角缓存。普通限角只更新 Y/Z。
  // 运行时对照取恢复后的积分输入，避免把求解结果误当作下一步的初值。
  Vec input_tip{}, input_velocity{};
  Vec dv{};  // 47DC80 累积的单步速度增量。积分前所有节点仍读取上一步速度。
};

struct Tie {
  int source;
  std::string name;
  Mat bind, inv;
  Limits limits;
};

// 发根软限位的起始角，单位为弧度。短链严重受挤时也用它限制单步修正。
constexpr float kRootTurn = .57f;

// 47C580 对近零段先修正 Y，再计算与方向有关的重力分量，竖直向下时为两倍。
Vec GravityDirection(Vec d);

// 比较候选方向时使用同一套原始半径。返回最大穿入的世界空间修正向量。
Vec DeepestContact(const Settings& cfg, Vec end, float radius,
                   const Collider** hit = nullptr);

// 保持段长，在以父节点为球心的球面上滑动。最多尝试三轮，仅接受最深穿入量下降
// 的方向。多个接触不一定有可行交点，返回实际剩余的穿入量平方。
float ProjectLinkContact(const Mat& parent, const Settings& cfg,
                         const Node& node, Scratch& s, Vec delta);

/// ROM 指定的上游主链。两个视图只在当前固定步内借用，不包含本次求解的子链。
struct TailTarget {
  std::span<const Node> nodes;
  std::span<const Particle> particles;

  /// 返回与主链各节点球的最大穿入量平方。命中时可选地写出最深的球体。
  float DepthSquared(Vec tip, float radius, Collider* hit = nullptr) const;
};

/// 在实际段长球面上求方向。默认以原位置和原方向同权，反向限长后可指定
/// 目标点。只有满足铰链、身体和上游发束约束时，输出矩阵才可采用。
bool NearestTailLink(const Mat& base, const Settings& cfg, const Node& node,
                     const Particle& particle, const Scratch& solved,
                     Mat& result, const Vec* guide = nullptr,
                     TailTarget target = {});

/// 仅检查长主链保护区以外的静态盒接触。scratch 与求解器共享全局节点下标。
bool TailOverlapsBox(const Stage& stage, const Chain& chain,
                     std::span<const Scratch> scratch);

/// 整体搬移时保持当前段长，在盒面、原铰链与身体约束中找最近方向。
/// previous 是已搬入新参考系的上一固定步方向。无可行解时保持 solved 不变。
bool FitTailBox(const Stage& stage, const Mat& base, const Settings& cfg,
                const Node& node, Vec previous, Scratch& solved);

/// 仅微调显示候选，不写入固定步速度。调用端仍需检查整链和下层挂点。
void FitDisplayTailBox(const Stage& stage, const Mat& base, const Settings& cfg,
                       const Node& node, const Scratch& source,
                       Scratch& display);

// 只有带轴向恢复力的长主链使用发根保护。动作覆盖可能改变 force，按当前配置判断。
bool GuardedTail(const Chain& c);

// 发根保护会使端点重新进入上臂。非根段在多个接触之间也可能折回上一节。
// 这是补充的几何约束。保留原铰链和段长，仅接受通过角度及实际碰撞复核的候选。
void FitHairBend(const Mat& base, const Settings& cfg, const Node& node, int j,
                 Vec previous, bool guarded, Scratch& s);

// 限长会把已离开胶囊的端点拉回体内。短链先沿预测方向修正，再试上一物理步的
// 方向与链根恢复力方向。长主链只试上一步方向，避免抬臂时逐节沿手臂绕到身前。
void FitHairContact(const Mat& parent, const Settings& cfg, const Node& node,
                    Vec desired, Vec previous_direction, Vec root_axis,
                    bool long_tail, Scratch& s);

}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_HAIR_CONSTRAINTS_H_
