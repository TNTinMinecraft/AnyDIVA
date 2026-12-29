#ifndef ANYDIVA_SRC_ACTORS_PROPS_H_
#define ANYDIVA_SRC_ACTORS_PROPS_H_

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "scene/scene.h"

namespace anydiva {
class InstrumentTrack;
class ItemAnimationClock;
/// 同一剪辑下的层级共用一个时钟。只有演员集合推进，其他使用者按时刻查询。
using ItemAnimationClocks = std::vector<std::shared_ptr<ItemAnimationClock>>;
/// 归演员集合持有，独立乐器和 ImGui 读取同一份不可变事件，换装时随道具一起迁移。
using InstrumentTracks = std::array<std::shared_ptr<const InstrumentTrack>, 6>;

/// 握姿与网格使用同一条 hand_item_data 记录。空字符串表示该侧不装备，不用占位名 __DIVSKN。
struct HandItemInfo {
  std::string gesture;
  std::array<std::string, 2> mesh;
  float scale = 1;
  int uid = -1;
};

using HandItemTable = std::map<std::string, HandItemInfo>;
/// 返回按 item_str 索引的只读快照。缺表时返回空表，切换 ROM 不影响旧任务持有的快照。
std::shared_ptr<const HandItemTable> LoadHandItemTable(const Rom& rom);

/// 先解当前难度的手持槽，再按角色取整条记录。空缺一侧不借用通用物件。
HandItemInfo ResolveHandItem(const Rom& rom, const HandItemTable& table,
                             const Song& song, int key,
                             std::string_view character);

/// 演出实际使用的动画与物件变体。索引按值持有，供舞台和道具在同一阵容下共同解析。
class CastEffects {
 public:
  /// outfits 可传入角色代号或完整造型键。空表保留默认人物，音轨仍按 song.audio_path 选择。
  CastEffects(const Rom& rom, const Song& song,
              const std::map<int, std::string>& outfits);
  /// 比较已验证的替代资源。仅换衣服或没有对应变体时不必重建舞台。
  bool operator==(const CastEffects&) const = default;
  /// 根据曲目选中的演唱音轨与 AUTH3D 声明解析 A3DA 名称，缺失时沿用原值。
  std::string Animation(std::string_view requested) const;
  /// AUTH3D_OBJ 只修改物件集前缀，实际 UID 必须属于候选库，否则使用原物件。
  std::string Object(const Rom& rom, std::string uid) const;

 private:
  std::map<std::string, std::string> animations_, banks_;
};

/// 道具按演出位置绑定。hand 为 0/1 表示左/右腕，-1 表示独立 A3DA 层级。
struct PropTrack {
  using Nodes = std::unordered_map<std::string, SceneMatrix>;

  struct Visibility {
    bool visible{};
    bool
        casts_shadow{};  ///< 当前层级允许投射。人物开关与淡出阈值由提交方叠加。
    /// 多实例骨架共用局部蒙皮。此视图借用采样器缓存，到同一轨道下次采样为止，普通道具为空。
    std::span<const SceneMatrix> instances{};
    /// 85 仅改变独立道具的额外变换。解除后仍使用原槽的透明度和投影开关。
    bool follows_actor = true;
  };

  std::string uid;
  int performer = -1, hand = -1;
  /// 同步求出音频时刻（秒）对应的矩阵、可见性和投影标志。隐藏时不得沿用缓存矩阵。
  std::function<Visibility(double, Nodes&, SceneMatrix&)> evaluate;
  bool
      instanced{};  ///< m_objhrc 共用局部蒙皮，允许合并该物件内同状态的不透明子网格。

  /// 粒子挂点等仅需世界变换的调用方不受投影开关影响。多实例取首个可见实例。
  bool Sample(double seconds, Nodes& nodes, SceneMatrix& main) const;
};

/// 构建指定阵容下可见的手持物和独立层级。返回的采样器持有自己的事件与变换缓存。
std::vector<PropTrack> PropTracks(const Rom&, const Song&, const ChartTimeline&,
                                  const std::map<int, std::string>& cast,
                                  InstrumentTracks* instruments = nullptr,
                                  ItemAnimationClocks* clocks = nullptr);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_PROPS_H_
