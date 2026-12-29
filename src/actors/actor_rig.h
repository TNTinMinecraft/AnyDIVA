#ifndef ANYDIVA_SRC_ACTORS_ACTOR_RIG_H_
#define ANYDIVA_SRC_ACTORS_ACTOR_RIG_H_

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "actors/garment.h"
#include "animation/motion.h"
#include "animation/rig_math.h"
#include "physics/physics.h"

namespace anydiva {
class ModelLoader;
struct Part;

namespace rig {
class WindTrack;
struct RigFrame;
}  // namespace rig

/// 一位演员独占的 MOT、服装驱动和固定步物理。时间轴及风场只读借用，必须比本对象长寿。
/// 一个槽的 sample 不能并发。不同槽的关节、求解器和历史区互相独立，可以并行采样。
class ActorRig {
 public:
  /// 装载一套原始服装，向 parts 交出用于显示的网格。纯骨骼检查可在构造后释放网格。
  ActorRig(int slot, const std::string& outfit, ModelLoader& loader,
           std::vector<Part>& parts, const Rom& rom, const Song& song,
           const ChartTimeline& timeline, const rig::WindTrack& wind);

  /// 按音频秒数求值。返回 false 表示本时刻不可见，调用方应隐藏绘制。
  /// merged_ratio 为一次实际更新的 60 Hz 时间单位数。传零使用可回放的固定步。
  /// camera_clock 只用于显示帧的目线，不传给物理补步。
  bool Sample(double seconds, float merged_ratio = 0.f,
              const EditCameraClock* camera_clock = nullptr);

  /// 隐藏演员在实机仍可有有效姿态，调试读取时不能把旧帧当作本帧。
  bool PoseValid() const { return pose_valid_; }

  /// 对相机的历史采样直接读取 MOT，不覆盖显示姿态或动态挂点。
  std::optional<rig::Vec> CameraAnchorAt(double seconds) const {
    return motion_.CameraAnchorAt(seconds);
  }

  /// 主线程两次姿态采样之间更新，保留当前嘴部姿态和发束历史。
  void SetSinging(double seconds, bool enabled) {
    motion_.SetSinging(seconds, enabled);
  }

  /// 仅用于脸部遮挡检测。数值来自实际穿戴的装备，随整套演员状态切换和回滚。
  float FaceDepth() const { return face_depth_; }

  /// 同时清除动力学历史与动作时钟。用于检查冷启动和跳转。
  void ResetPhysics() {
    runtime_sample_.reset();
    motion_.ResetPhase();
    physics_.Reset();
  }

  /// 离线探针可对单个演员关闭本地发束补偿，不影响同场其他槽位。
  void SetRawOsage(bool enabled) {
    runtime_sample_.reset();
    physics_.SetRawOsage(enabled);
  }

  /// 最近一次有效的显示姿态。历史补步不会用工作姿态覆盖该对象。
  const rig::PhysicsFrame& Pose() const { return pose_; }

  /// 将完整骨架节点号映射到蒙皮和物理共享的小写名称。
  const std::string& BoneKey(std::size_t index) const {
    return keys_.at(index);
  }

  /// 供场景统计和离线检查访问装载的物理链与回放状态。
  const rig::Physics& Physics() const { return physics_; }

  /// 提取世界关节和借用的层、目标。须在采样完成后读取，不能跨下一帧保存借用项。
  void Inspect(rig::RigFrame& frame, bool with_physics) const;

 private:
  /// 对指定秒数求原始关节与蒙皮矩阵。显示帧和物理历史共用同一条动作求值路径。
  bool Evaluate(double seconds, rig::PhysicsFrame& frame,
                float merged_ratio = 0.f,
                const EditCameraClock* camera_clock = nullptr);

  /// 预演和播放共用装备的逆绑定与 EXP 挂点，不在此处推进动作或物理时钟。
  void BindPose(const std::array<rig::Mat, 201>& joints,
                rig::PhysicsFrame& frame);

  bool pose_valid_{};
  float face_depth_{};
  std::optional<double>
      runtime_sample_;  // 与 pose_、goals_ 同步的实时采样秒数。

  int slot_;
  const ChartTimeline& timeline_;
  const rig::WindTrack& wind_;
  MotionPlayer motion_;
  rig::Physics physics_;
  GarmentDrivers garments_;
  std::array<std::string, 201> keys_;
  std::array<rig::Mat, 201> inverse_bind_;
  rig::PhysicsFrame pose_;
  // 已显示帧相对物理挂点的世界平移，仅用于调试叠加。
  rig::Vec display_offset_{};
  std::vector<rig::IkGoal> goals_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_ACTOR_RIG_H_
