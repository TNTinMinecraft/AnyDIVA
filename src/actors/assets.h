#ifndef ANYDIVA_SRC_ACTORS_ASSETS_H_
#define ANYDIVA_SRC_ACTORS_ASSETS_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <future>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "scene/scene.h"

namespace anydiva {
class EditCameraClock;
class DscAlphaClock;

namespace rig {
struct RigFrame;
struct HairReport;
}  // namespace rig

struct CostumeDirectory;
struct ShirtDesign;

/// 展示列表只枚举整套造型。独立装备索引与加载它的 ROM 目录共享寿命，
/// 后台验证旧阵容时不会读取另一次挂载的物品编号。
class Wardrobe {
 public:
  using value_type = std::pair<std::string, std::string>;
  using MissingBanks = std::map<std::string, std::string, std::less<>>;
  Wardrobe() = default;

  Wardrobe(std::initializer_list<value_type> entries) : entries_(entries) {}

  Wardrobe(std::vector<value_type> entries,
           std::shared_ptr<const CostumeDirectory> directory,
           MissingBanks unavailable = {})
      : entries_(std::move(entries)),
        directory_(std::move(directory)),
        unavailable_(std::move(unavailable)) {}

  auto begin() const { return entries_.begin(); }

  auto end() const { return entries_.end(); }

  bool empty() const { return entries_.empty(); }

  std::size_t size() const { return entries_.size(); }

  const value_type& operator[](std::size_t i) const { return entries_[i]; }

  const value_type& at(std::size_t i) const { return entries_.at(i); }

  const CostumeDirectory* Equipment() const { return directory_.get(); }

  /// 有模组定义但缺少必需衣身模型的造型，按造型键列出首个缺件。
  const MissingBanks& Unavailable() const { return unavailable_; }

 private:
  std::vector<value_type> entries_;
  std::shared_ptr<const CostumeDirectory> directory_;
  MissingBanks unavailable_;
};

/// 交互与演出使用完整曲库的物件索引排除无法装配的衣身。诊断仍可查原始目录。
Wardrobe LoadWardrobe(const Rom& rom);
/// 仅有资源路径的离线工具保留所有原始造型记录。
Wardrobe LoadWardrobe(const std::filesystem::path& home,
                      const std::filesystem::path& rom);
/// 按可编辑位置生成各原角色的标准造型串，不改谱面指定的推荐服装。
std::string StandardCast(const Song& song);
/// 将逐位置替换串合并到曲目默认阵容。缺少指定造型时抛出，不改曲库。
std::map<int, std::string> ResolveCast(const Song&, const Wardrobe&,
                                       const std::string& changes);

class Covers {
  int requested_ = -1;
  const Rom& rom_;
  std::future<SceneImage> pending_;

 public:
  /// 借用当前曲库，生命周期由菜单保证。异步工作只复制当次解析出的路径。
  explicit Covers(const Rom& rom);
  /// 取指定曲目的封面。wait 为假时不阻塞当前绘制帧，未就绪返回空值。
  std::optional<SceneImage> Get(int pv, bool wait = false);
};

/// 由旧资源下标映射到新阵容的目标位置，SIZE_MAX 表示旧资源未复用。
/// CPU 与 GPU 必须用同一张表，且只在所有分配成功后由渲染线程转移。
struct CastReuse {
  std::vector<std::size_t> batches, images;
  unsigned slots{};
  bool props{};
  /// 在试穿提交前构建逆映射，越界或同一槽接收多个源时拒绝操作。
  CastReuse Reverse(const StageScene& destination) const;
  /// 统计保留下来的 GPU 绘制批次，不计新角色的空占位。
  unsigned KeptBatches() const noexcept;
  /// 同一张 ROM 贴图被多个角色引用时只计一次。
  unsigned KeptImages() const noexcept;
};

class Actors {
  struct State;
  std::unique_ptr<State> state_;
  explicit Actors(std::unique_ptr<State> next);

 public:
  /// 新增角色和资源的待提交集合。直接析构即可丢弃，源阵容仍可绘制。
  class Change {
    friend class Actors;
    std::unique_ptr<Actors> pending_;
    CastReuse mapping_;
    Actors* source_{};
    explicit Change(Actors& previous);

   public:
    /// 仅为新增的网格和贴图分配显存，已驻留的条目此时仍为空。
    StageScene& Additions() { return pending_->scene; }

    /// 表的有效期到该 Change 被销毁为止，移动资源前可保存反向表。
    const CastReuse& Reuse() const { return mapping_; }

    /// 消费一次性变更，移入未改动的演员和求解器。调用方已完成 GPU 分配。
    std::unique_ptr<Actors> Commit() && noexcept;
  };

  StageScene scene;
  /// 从 ROM 建立所有演出位置，动作时间轴与风场由演员共享。
  Actors(const Rom&, const Song&, const ChartTimeline&,
         const std::string& cast);
  /// 等待本组采样线程退出后才销毁演员骨骼与服装。
  ~Actors();
  /// 只在单演员预览的首次上传前调用，替换其 CPU 印花，不更新用户存档。
  void PreviewShirt(const Rom& rom, const ShirtDesign& design);
  /// 在 time 秒预热替换演员。后台只读原组的稳定描述，原组必须活到提交或丢弃。
  /// reuse 为假时完整装载。取消令牌由调用方持有，取消时抛出并保留原阵容。
  Change PrepareCast(const Rom&, const Song&,
                     const std::map<int, std::string>& outfits, double time,
                     bool reuse = true,
                     const std::atomic_bool* cancelled = nullptr);
  /// 仅用于已配对的正向提交或试穿回滚。所有目标槽必须事先分配。
  void Retain(Actors& from, const CastReuse& mapping) noexcept;
  /// 将全部骨骼、物理和道具采样到同一秒数，opacity 可覆盖显隐时间轴。
  /// merged_ratio 由主线程统一采集，所有槽共享。零值用于离线定位和换装预览。
  /// camera_clock 仅借用到本帧各槽采样结束，供当前目线与主镜头同步。
  /// alpha_clock 是主视口已派发的透明度。离线检查留空，按目标秒数独立定位。
  void Sample(double seconds, const ChartTimeline* opacity = nullptr,
              float merged_ratio = 0.f,
              const EditCameraClock* camera_clock = nullptr,
              const DscAlphaClock* alpha_clock = nullptr);
  /// 仅补算未呈现的骨架与动力学，不蒙皮、不提交新几何。调用时各槽工作线程已汇合。
  void AdvanceRigs(double seconds, float ratio);
  /// 最近一次显示帧的 n_hara 世界位置，槽号不压紧。镜头模组启用时也取隐藏演员。
  std::array<std::optional<DscVector>, 6> CameraAnchors() const;
  /// 按歌曲秒数只读回看所有演员的位置，不推进实时动作、目线或物理历史。
  std::array<std::optional<DscVector>, 6> CameraAnchorsAt(double seconds) const;
  /// 应用本帧镜头组件派发的逐槽 72 开关。未覆盖的槽仍按原始时间轴求值。
  void SetColorOverrides(const std::array<std::optional<bool>, 6>& overrides,
                         const ChartTimeline& tl, double seconds);
  /// 给全部演员同步演奏人声开关。在上一帧任务汇合后、下一帧采样前调用。
  void SetSinging(double seconds, bool enabled);
  /// 清除所有演员的实时物理和动作相位。显式定位调用此函数，音频短时回退不调用。
  void ResetPhysics();
  /// 统计已分配的演出位置，包含当前被脚本隐藏的角色。
  size_t size() const;
  /// 汇总所有演员的 OSG 链。
  size_t Chains() const;
  /// 汇总所有演员的 CLS 布片。
  size_t Sheets() const;
  /// 仅统计当前可见演员上正在回放的预计算轨迹。
  size_t Recorded() const;
  /// 返回具有可绘制模型的手持道具数。
  size_t Props() const;
  /// 位 n 表示当前位置 n 可见且不透明度大于零。
  unsigned VisibleSlots() const;
  /// 向调试页复制指定位置的当前骨骼，可选收集碰撞体。位置缺失或不可见时返回 false。
  bool Inspect(int slot, rig::RigFrame&, bool with_physics) const;
  /// 读取可见演员当前固定步的发束诊断。隐藏或不存在时不修改输出。
  bool InspectHair(int slot, rig::HairReport& report) const;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_ASSETS_H_
