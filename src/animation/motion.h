#ifndef ANYDIVA_SRC_ANIMATION_MOTION_H_
#define ANYDIVA_SRC_ANIMATION_MOTION_H_

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "animation/rig_math.h"

namespace anydiva {
class EditCameraClock;

namespace rig {
/// 调试用的 IK 目标。tip 为完整骨架的端点编号，world 为舞台世界坐标（米）。
struct IkGoal {
  int tip{};
  Vec world{};
};

/// 单层 MOT 的采样记录。frame 从零起算，允许小数，weight 是相对于旧层组合的权重。
struct MotionLayer {
  std::string name;
  double frame{};
  float weight{1};
  int frames{}, motion_id{-1};
  std::string set;
  bool held{};  ///< 离散换位前保留左端动作键，物理显示也不能提前插值到新场景。
  int skin_frame{
      -1};  ///< 当前层首次启用时的片段局部帧。用于选择本段的装备参数。
  bool
      head_jump{};  ///< 右端固定步已确认跨过孤立的挂点跳变。只搬移发链，保留连续的腰部运动。
  float rate{
      1.f};  ///< 局部帧 / 60 Hz 固定步。物理步长指令的负值恢复当前动作倍率。
  /// 77、91 对本次动作打开 508440 的循环模式。装载期静态元数据不带该位。
  bool edit_loop{};
};
}  // namespace rig

/// 一个演出位置的动作播放器。先在 CMN 骨架解算各层，再把局部姿态绑定到替换角色。
/// 时间以 MUSIC_PLAY 为零点。对象可移动，采样结果由对象持有，下一次采样可覆盖。
class MotionPlayer {
 public:
  /// 按演出位置 0..5、角色代码和谱面分支装入动作、表情、手势与镜头轨。
  MotionPlayer(const Rom& rom, const Song& song, const ChartTimeline& timeline,
               int performer, std::string_view character);
  /// 释放角色的动作引用及姿态缓存。
  ~MotionPlayer();
  /// 接管已载入的动作及最近一次采样结果。
  MotionPlayer(MotionPlayer&&) noexcept;
  /// 释放本对象的旧动作并接管另一播放器。
  MotionPlayer& operator=(MotionPlayer&&) noexcept;
  MotionPlayer(const MotionPlayer&) = delete;
  MotionPlayer& operator=(const MotionPlayer&) = delete;

  /// 在指定秒数直接求姿态，支持回跳。返回 false 时角色隐藏，调用方不可使用残留矩阵。
  /// 正的 merged_ratio 按实际间隔累加 MOT 局部帧并允许隐藏期求值。
  /// 返回值表示姿态可用，实际绘制仍须检查 visible。
  /// 可借用主视口已推进的编辑镜头时钟。仅当前目线使用，结束采样即释放借用。
  bool Sample(double seconds, float merged_ratio = 0.f,
              const EditCameraClock* camera_clock = nullptr);
  /// 最近一次成功采样的物理根。保留同帧的朝向和身高，排除独立的显示偏移。
  const rig::Mat& MotionModel() const;
  /// 判定发生在该时刻的脚本之后。仅切换后续口型，不修改主 MOT。
  void SetSinging(double seconds, bool enabled);
  /// 清除连续播放的局部时钟和失误口型。下次从实际脚本时刻初始化，不跨重播继承。
  void ResetPhase();
  /// 按 DSC 本地槽号读取已装载的 MOT 描述，不存在时返回 motion_id 为 -1 的空层。
  rig::MotionLayer PhysicsLayer(int index) const;
  /// 绝对时间的腹部世界位置。按当前角色尺寸和动作混合求值，忽略显隐，
  /// 不推进任何播放器状态。首条动作之前、缺片段或非有限时间返回空值。
  std::optional<rig::Vec> CameraAnchorAt(double seconds) const;
  /// 物理预演仅读取本演员已加载的指定 MOT。frame 为片段局部帧，seconds 仅决定
  /// 舞台位置、朝向和身高。忽略显隐与混合，不读写播放姿态、表情或眼球历史。
  /// joints 与 world 同为模型空间绝对关节。片段缺失、时间非法或越界时不改输出。
  bool SamplePhysicsClip(int motion_id, double frame, double seconds,
                         std::array<rig::Mat, 201>& joints,
                         rig::Mat& model) const;
  /// 按骨骼名查完整节点号，忽略 ASCII 大小写，缺失时返回 -1。
  int Find(std::string_view bone) const;
  /// 返回节点名的借用视图，越界返回空串。
  std::string_view Name(int node) const;
  /// 写入 201 个节点的解算父级。根为 -1，腕踝按紧凑表挂在前臂或小腿上。
  void Hierarchy(std::array<int, 201>& parents) const;
  /// 提取当前主动作的原始四肢目标，应用舞台变换，隐藏时清空输出。
  void IkGoals(std::vector<rig::IkGoal>& output) const;
  /// rest 是绑定姿态，world 含 MOT 外层变换，二者均在角色模型空间。
  std::array<rig::Mat, 201> rest{}, world{};
  /// 从角色模型到舞台的变换。蒙皮矩阵为 model * world[node] * inverse_bind。
  rig::Mat model = rig::Identity();
  /// 由新到旧列出动作层，递归混合时从最旧一层向前合成。
  std::vector<rig::MotionLayer> layers;
  bool visible{};
  float opacity{1};

 private:
  struct Data;
  std::unique_ptr<Data> data_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_ANIMATION_MOTION_H_
