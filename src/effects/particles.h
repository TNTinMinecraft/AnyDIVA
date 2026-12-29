#ifndef ANYDIVA_SRC_EFFECTS_PARTICLES_H_
#define ANYDIVA_SRC_EFFECTS_PARTICLES_H_

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "effects/fx.h"
#include "scene/scene.h"

namespace anydiva {
struct ShowEffects;

/// 按 DSC 场次驱动 Glitter 粒子。加载时排好发射时刻，采样时只重建存活粒子。
class Particles {
 public:
  /// 资源和事件解析统计。particles 为粒子模板数，当前帧绘制数见 FxFrame::emitted。
  struct Stats {
    int banks{}, effects{}, emitters{}, particles{}, curves{}, images{}, cues{};
    int errors{}, missing_textures{}, unresolved{}, remapped_stops{};
  };

  /// 单次场次事件中某张纹理最早可能被采样的歌曲秒数。image 持有原始 DRS 像素。
  struct TextureCue {
    double time;
    std::shared_ptr<const SceneImage> image;
  };

  /// 关联 DVE 效果与 DRS 纹理。ROM 必须比实例长寿，cast 按演出位置覆盖默认阵容。
  Particles(const Rom&, const Song&, const ChartTimeline&, const ShowEffects&,
            const std::map<int, std::string>& cast = {});
  /// 释放当前曲目的效果库和挂点姿态缓存。
  ~Particles();
  /// 一并转移效果库和引用其内容的时间轴，保持所有指针有效。
  Particles(Particles&&) noexcept;
  /// 释放旧曲目数据并接管另一实例的时间轴。
  Particles& operator=(Particles&&) noexcept;

  /// 按槽位更新角色和道具挂点。相同角色仅换服装时可复用动作采样器。
  void SetCast(const std::map<int, std::string>& cast);
  /// 主视口每次实际呈现只派发一次。measured_step 使用 60 Hz 单位，缺省取歌曲时钟差。
  void AdvancePlayback(double seconds, float measured_step = 0.f);
  /// 拖动、重试或切换分支后丢弃派发历史，保留启动预滚和不可变的预取表。
  void ResetPlayback() noexcept;
  /// 以 MUSIC_PLAY 为零点输入秒数，将世界空间批次追加到输出。允许暂停和任意跳转。
  void Sample(double seconds, const FxCamera&, FxFrame&);
  /// 从已排好的发射批次建立按时间排序的预取表，不推进模拟或访问角色挂点。
  std::vector<TextureCue> TextureSchedule() const;
  /// 返回当前实例持有的加载统计，实例销毁或被重新赋值后不可再引用。
  const Stats& GetStats() const;

 private:
  struct Data;
  std::unique_ptr<Data> data_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_EFFECTS_PARTICLES_H_
