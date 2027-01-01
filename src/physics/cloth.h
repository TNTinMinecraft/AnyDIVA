#ifndef ANYDIVA_SRC_PHYSICS_CLOTH_H_
#define ANYDIVA_SRC_PHYSICS_CLOTH_H_

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "animation/motion.h"
#include "animation/rig_math.h"
#include "physics/opd.h"
#include "physics/osage_motion.h"
#include "physics/physics.h"
#include "physics/solver_common.h"

namespace anydiva::rig::solver {
// 位置和速度以世界空间保存。每列参考矩阵和自由点的局部状态随物理检查点一起恢复。
struct GridState {
  std::vector<Vec> p, velocity;
  std::vector<Mat> anchors;
  // 自由点从第 1 行开始，缓存下标为布点下标减去列数。显示插值不能把补偿量当成速度。
  std::vector<Vec> local_position, local_velocity, prior_edge;
  Mat carrier = Identity();
  bool transported{};

  /// OPD 只提供位置。重回实时求解时不得复用上次实时步的参考系或局部位置。
  void InvalidateAnchors() {
    anchors.clear();
    local_position.clear();
    local_velocity.clear();
    prior_edge.clear();
    transported = false;
  }
};

/// CLS 布片的拓扑、固定步计算和显示插值。运行时状态由 GridState 单独持有。
struct Grid {
  struct Joint {
    std::string name;
    float weight;
    Mat inv{};
    Mat bind = Inverse(inv);  // 静止矩阵只需在装载时反解一次。
  };

  struct Point {
    Vec rest, direction;
    std::string name;
    Mat inverse_frame, aim;
    float length{}, width{};
  };

  int width{};
  int track_offset{};
  std::size_t source{};
  std::string name;
  OsageMotion::Follow::Group follow_group = OsageMotion::Follow::kOther;
  bool seam{};
  Settings settings;
  std::vector<Point> points;
  std::vector<std::vector<Joint>> anchors;
  std::vector<Vec> side, previous, drawn, column;
  std::vector<Mat> frames;
  std::vector<Opd::SpanPose> angles;

  // 解析正反面顶点到布点的映射，随后由正面网格重建行优先的静止网格。
  std::pair<ClothBinding, ClothBinding> Read(const SkinReader& r,
                                             std::size_t block,
                                             const std::string& object,
                                             const Parameters& params);

  // 长和服的末五排也以网格为准。UV 接缝处映射到同一布点的顶点须位置一致。
  void ReadPositions(const SkinReader& r, const ClothBinding& primary,
                     std::size_t mesh, std::size_t n);

  // 首行每列最多绑定四个关节。索引指向紧凑矩阵表，不含未参与绑定的骨骼。
  void ReadAnchors(const SkinReader& r, std::size_t pins, std::size_t matrices);

  // 由左右相邻点和前后两行重建布面基底。闭合布片的首尾列互为邻点。
  Mat Tangent(const std::vector<Vec>& p, int i) const;
  // 预计算静止网格的局部基底、竖向段长和水平邻距，长度以米计。
  void Prepare(const std::string& prefix);

  // 挂点依权重混合多根骨骼的蒙皮矩阵，保留实际缩放。
  Mat AnchorFrame(const Frame& input, int c) const;

  // 把所有固定点转换到当前步的世界空间。
  void Attach(const Frame& input, std::vector<Vec>& p);
  // 先从下向上限长，再分别从左右两侧约束每行，取平均以减小求解方向的偏差。
  void Constrain(std::vector<Vec>& p);

  // OPD 不含固定的首行。按列将一层局部轨迹还原到挂点空间，再混合铰链角。
  // 推进解码坐标系时要用录制段长，最终绘制时才使用静止网格段长。
  void BlendColumn(int column, const Mat& anchor, const Mat& root,
                   const Recording& recording, int layer,
                   const MotionLayer& motion);

  // 通道按行存储，求解沿列进行。末层给出初值，较早的层按权重依次覆盖。
  void Replay(std::vector<Vec>& p, const Frame& input,
              const Recording& recording);
  // 原地依次处理静态舞台、随动舞台、角色和地面，后一项基于前一项修正的位置。
  void Collide(Vec& tip, const Stage* stage, float ground) const;
  // CLS 的整步预测。风速从米/秒换成每步位移，恢复力逐行衰减。
  void Predict(GridState& grid, Vec wind, Vec acceleration, bool relax);
  // 自上而下限制边长与转角，再用实际位移回算速度。ticks 是步数，暂停时保留速度。
  void Project(GridState& grid, const Stage* stage, float ground,
               float ticks = 1.f) const;
  // 当列挂点已更新时，按缓存的局部位置做普通跟随。缺少跟随信息时保留旧有离散换位保护。
  void Transport(GridState& grid, const Mat& pelvis, bool initial, bool resumed,
                 float follow) const;
  // 实时投影完成后按列反变换位置和速度。松弛内部、零步长及 OPD 回放不回写。
  void CacheLocal(GridState& grid) const;
  // 在补偿之前保存显示用竖边，避免从速度反推时把跟随位移漏掉。
  void RememberEdges(GridState& grid) const;

  // 初始化时先摆好所有行，随后才施加预测力，避免逐行重复累加父节点的加速度。
  void SeedRows(GridState& grid, const Stage* stage, float ground) const;

  // scale 是物理步长倍率，follow 独立控制挂点跟随，零步长仍可跟随。
  // 首个可见步保留原有的 16 轮松弛近似，原版全局次数未确认。
  void Step(GridState& grid, const Frame& input, bool initial, bool resumed,
            const Stage* stage, float scale = 1.f,
            Vec acceleration = -kUp * kGravity, float follow = 0.f);
  // 在实际显示时刻重新固定首行，再按列插值相邻边。直接插值世界坐标会在切场时拉长布片。
  void Interpolate(const GridState& grid, const Frame& input, float fraction);

  // 仅允许原始 Y、Z 铰链角范围。挂点可能混合多根骨，检查时需反解缩放。
  bool AllowsEdge(int index, Vec edge) const;

  // 本列左右都可能已经受拉，双向检查以免接触修正扩大原有横向间隙。
  bool KeepsWidth(int i, Vec end) const;

  // 首行固定。从第一个穿入点往下试算整列，避免单独挪动某个点后拉长下一段。
  // 任何一段出现新的穿入、过度拉伸或反折都放弃整列，保留原始姿态。
  void FitColumn(int c, const Stage* stage, float ground,
                 const physics_detail::ClothContact& contact);
  // 按显示时刻恢复布点并转换回模型空间。子帧 OPD 直接采样，不覆盖固定步状态。
  void Draw(const GridState& grid, const Frame& input, PhysicsPose& skin,
            const Mat& inv, float fraction, const Recording& recording,
            const Stage* stage = nullptr);
};
}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_CLOTH_H_
