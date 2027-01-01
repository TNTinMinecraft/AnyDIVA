#ifndef ANYDIVA_SRC_DEBUG_RIG_DEBUG_H_
#define ANYDIVA_SRC_DEBUG_RIG_DEBUG_H_

#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "actors/item_animation.h"
#include "animation/motion.h"
#include "animation/rig_math.h"

namespace anydiva {
class Actors;

namespace rig {
/// 单次物理采样报告。start/count 为同一报告中扁平数组的下标范围。
/// 位置、半径和约束误差的单位为米，tick 按 60 Hz 计数。
struct PhysicsReport {
  struct Link {
    Vec a, b;
    bool contact;
  };

  struct Strand {
    std::string_view name;
    int start, count, contacts;
    bool hair, recorded;
  };

  struct Sheet {
    std::string_view name;
    int start, width, height;
    bool seam, recorded;
    float error;
  };

  struct Shape {
    Vec a, b;
    float radius;
    int type;
    bool stage;
  };

  std::vector<Link> links;
  std::vector<Strand> strands;
  std::vector<Sheet> sheets;
  std::vector<Vec> points;
  std::vector<Shape> bodies;
  int tick{-1}, checkpoints{}, recorded{}, contacts{};
  /// 装备使用动作起始帧专用参数时给出该局部帧，以及覆盖的链和布片数。
  int skin_frame{-1}, skin_overrides{};
};

/// 最近一次显示姿态的逐节诊断。只含实时 OSG 发束，名称借用到下次换装或卸载。
/// 在固定步时刻采样时，显示端点与用于复核的物理碰撞体对应同一时刻。
struct HairReport {
  struct Link {
    std::string_view strand;
    int index{}, count{};  ///< 链内序号从零开始。
    Vec end, axis,
        previous;  ///< 世界坐标端点（米）、当前轴、搬移后的上一固定步轴。
    float body{}, stage{},
        speed{};  ///< 最大身体及舞台接触修正（米）、保存的速度（米/步）。
    int body_index{-1},
        stage_type{};  ///< 当前链碰撞表下标及舞台形状类型，无接触时为 -1、0。
    float radius{};    ///< 装备或动作覆盖提供的碰撞半径，单位为米。
  };

  std::vector<Link> links;
  int tick{-1};
  bool
      snapshot{};  ///< 本步至少一条发链成功消费了按动作和局部帧匹配的预演快照。
  bool remapped{};  ///< 当前固定步整体搬移了发束，与纯相机切换相互独立。
};

/// 在 Actors::sample 汇合所有姿态任务后读取。名称、层与目标仅借用到下一次采样或换装。
struct RigFrame {
  /// 已绑定的 61 时钟快照。所属演员由 slot 给出，不保留指向可变时钟的引用。
  struct ItemClock {
    int key, uid;
    ItemAnimationState state;
  };

  int slot{};
  std::string_view outfit;
  std::span<const MotionLayer> layers;
  std::span<const IkGoal> goals;
  std::array<Mat, 201> world;
  std::array<std::string_view, 201> names;
  std::array<int, 201> parents;
  Vec stage_wind{};
  float wind_scale = 1.f;
  PhysicsReport physics;
  std::optional<InstrumentState> instrument;
  std::vector<ItemClock> item_clocks;
};
}  // namespace rig

class RigDebug {
  int slot_{}, node_ = 110;
  bool body_{}, fingers_{}, face_{}, names_{}, targets_{}, axes_{}, all_{};
  bool hair_{}, trim_{}, cloth_{}, bodies_{}, stage_{}, contacts_{};
  float axis_length_ = .08f;
  rig::RigFrame frame_;
  // 选中演员暂时隐藏时退回第一个可见位置，未开启物理检查时省去碰撞体遍历。
  bool Select(const Actors&, bool with_physics);

 public:
  /// 应用命令行和调试页共用的骨骼与物理叠加预设，false 会关闭所有投影。
  void SetPreset(bool enabled);
  /// 检查是否需要采样骨骼，避免在没有任何叠加项时请求调试数据。
  bool Enabled() const;
  /// 检查单个角色的骨架、局部坐标轴和 IK 偏差，世界坐标以米显示。
  void Skeleton(const Actors&);
  /// 选择要投影的链、网格和接触点，区分实时解算与 OPD 回放。
  void Physics(const Actors&);
  /// 使用主相机列主序视图投影矩阵绘制到 ImGui 背景层，显示矩形需排除黑边。
  /// homogeneous_depth 与相机投影一致，为真时 NDC 深度区间为 [-1,1]，否则为 [0,1]。
  void Overlay(const Actors&, const float* vp, float x, float y, float w,
               float h, bool homogeneous_depth);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_DEBUG_RIG_DEBUG_H_
