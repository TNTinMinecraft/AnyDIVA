#ifndef ANYDIVA_SRC_EFFECTS_WEATHER_H_
#define ANYDIVA_SRC_EFFECTS_WEATHER_H_

#include <map>
#include <memory>
#include <string>

#include "effects/fx.h"

namespace anydiva {
namespace weather_detail {
class FogTrack;
}

/// 本帧 FT 环雾的离屏输入。底值从 density_offset 读取，雾点只写入密度图，不进入主颜色缓冲。
struct FogRingFrame {
  static constexpr int kSide = 256;
  float bias{};
  FxFrame points;

  /// 保留容器容量，换场、倒退或缺失预设时不得复用上一帧的底值和雾点。
  void Clear() {
    bias = 0;
    points.Clear();
  }
};

/// 读取舞台天气和星空。相邻场次仅在舞台名相同时共用起始时刻，即使模型相同也按舞台区分。
class Weather {
  struct Data;
  std::shared_ptr<const Data> data_;
  std::shared_ptr<weather_detail::FogTrack> contacts_;

 public:
  /// 根据 DSC 的 FIELD 序列收集舞台参数、纹理、星表和固定随机种子。
  Weather(const Rom&, const Song&, const ChartTimeline&);
  /// 仅有环雾的曲目载入前两个演出位置的 MOT。此重载借用 ROM、曲目和时间轴，须比实例生存更久。
  Weather(const Rom&, const Song&, const ChartTimeline&,
          const std::map<int, std::string>& cast);
  /// 在独占修改时替换四参构造的动作采样器，清除旧阵容的局部风场。三参实例始终只模拟环境风。
  void SetCast(const std::map<int, std::string>& cast);
  /// 从 MUSIC_PLAY 起算的秒数定位场次，按相机裁剪并追加可见批次。
  /// 雪花与叶片按 60 Hz 回放，同一预设共享快照。异常的超长场次只预热 2–4 秒。
  /// ring 由调用者持有，每次调用覆盖。传空时沿用 MM 地面精灵，其余天气仍追加至第三个参数。
  void Sample(double seconds, const FxCamera&, FxFrame&,
              FogRingFrame* ring = nullptr) const;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_EFFECTS_WEATHER_H_
