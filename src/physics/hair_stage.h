#ifndef ANYDIVA_SRC_PHYSICS_HAIR_STAGE_H_
#define ANYDIVA_SRC_PHYSICS_HAIR_STAGE_H_

#include <span>

#include "animation/rig_math.h"
#include "physics/hair_constraints.h"
#include "physics/solver_common.h"

namespace anydiva::rig::solver {
/// 在已完成插值的世界空间端点上检测静态球与胶囊。只检查发束，忽略一毫米内接触。
bool OverlapsRoundStage(const Stage* stage, const Chain& chain,
                        std::span<const Scratch> scratch);

/// 父端不动，保持段长和铰链，联合约束身体与舞台。成功只修改 fit 的方向和接触标志。
/// 长主链采用显示修正以免引入额外速度，子链允许在限长后立即复核。
bool FitRoundStage(const Stage& stage, const Mat& base, const Settings& cfg,
                   const Node& node, Scratch& fit);
}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_HAIR_STAGE_H_
