#ifndef ANYDIVA_SRC_ACTORS_AGEAGE_H_
#define ANYDIVA_SRC_ACTORS_AGEAGE_H_

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace anydiva {

class ChartTimeline;
class ModelLoader;
class StageScene;
struct Part;

namespace rig {
struct PhysicsFrame;
}

/// 只记录本条指令改动的字段。通道 0 同时作用于两侧，1 为左侧，2 为右侧。
struct AgeAgeCue {
  double time{};
  int channel{};
  std::optional<bool> opaque, visible;
  std::optional<float> drift, step;
  bool prewarm{};
};

/// 按脚本顺序合并发型指令、角色显隐、全套服装显隐与物理步长，保留同帧写入顺序。
std::vector<AgeAgeCue> AgeAgeCues(const ChartTimeline& timeline, int slot);

/// MIKITM649 的两侧交叉发片。只保存绑定矩阵与时间索引，不保存上一次 Live 场景的指针。
class AgeAgeEffect {
 public:
  /// 常规造型只记录服装部件数量，不分配特效状态。
  AgeAgeEffect();
  /// 动画数据由本对象持有，原始网格和纹理由角色的 StageScene 管理。
  ~AgeAgeEffect();
  AgeAgeEffect(const AgeAgeEffect&) = delete;
  AgeAgeEffect& operator=(const AgeAgeEffect&) = delete;

  /// 在服装载入后按 OBJ 名称核对发型和两侧锚点。专用网格追加进 parts，随同服装复用或释放。
  void Bind(ModelLoader& loader, StageScene& scene, std::vector<Part>& parts,
            const ChartTimeline& timeline, int slot);

  /// 普通蒙皮只处理该数量的前缀。隐藏或转移整套装备时仍遍历完整的 parts。
  std::size_t CostumeCount() const { return costume_count_; }

  /// 在物理求解后采样两侧马尾，seconds 相对 MUSIC_PLAY，缺失锚点时清空对应侧的绘制。
  void Sample(StageScene& scene, std::span<Part> parts,
              const rig::PhysicsFrame& pose, double seconds,
              float opacity) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
  std::size_t costume_count_{};
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_AGEAGE_H_
