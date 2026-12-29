#ifndef ANYDIVA_SRC_EFFECTS_WATER_H_
#define ANYDIVA_SRC_EFFECTS_WATER_H_

#include <map>
#include <memory>
#include <string>

#include "effects/fx.h"
#include "scene/scene.h"

namespace anydiva {

/// 舞台水面高度场。将 (世界 XZ − 原点 xz) × scale 从 [-1,1] 映射至纹理 UV。
struct WaterSurface {
  /// RG 为折射偏移，B 为当前波高，静水平面三个通道均为 128。
  SceneImage map;
  float scale{}, x{}, z{};
  /// 最近一次 60 Hz 更新中，落在接触范围内的脚趾挂点数。
  int contacts{};
};

/// 由降雨、固定源和角色的 18 个接触球驱动波纹。另取左右脚趾、左右手和腰部的速度发射水花。
class Water {
  struct Data;
  std::unique_ptr<Data> data_;

 public:
  /// 绑定本曲的舞台、水面参数及演出槽位。ROM、曲目与时间轴须在实例存活期间保持有效。
  Water(const Rom&, const Song&, const ChartTimeline&,
        const std::map<int, std::string>& cast);
  /// 释放波高缓冲、飞溅和挂点动作采样器。
  ~Water();
  /// 替换演出阵容，使下次采样重建水面，避免继承旧角色的挂点速度和浸水余量。
  void SetCast(const std::map<int, std::string>&);
  /// 输入相对 MUSIC_PLAY 的秒数，追加飞溅并返回内部水面。无水面时返回空指针。
  /// 返回值由当前实例持有，下一次采样会更新内容。跳转时从本场快照或起点重算。
  /// 场内超过 240 秒且无邻近状态时只预热最后两秒，以限制异常输入耗时。
  const WaterSurface* Sample(double seconds, const FxCamera&, FxFrame&);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_EFFECTS_WATER_H_
