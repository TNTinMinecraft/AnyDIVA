#ifndef ANYDIVA_SRC_SCENE_MONITOR_BINDING_H_
#define ANYDIVA_SRC_SCENE_MONITOR_BINDING_H_

#include <cstdint>
#include <set>
#include <string_view>

#include "scene/scene.h"

namespace anydiva::scene_detail {

/// 当前谱面的舞台表允许多个场景共用一个回放目标。负值表示未声明。
std::set<std::uint32_t> DeclaredMonitors(const Rom& rom, const Song& song);

/// 解码时筛选候选，绘制时再次检查实际目标，避免把立方贴图或异常尺寸交给渲染器。
inline bool ValidMonitorImage(const SceneImage& image) {
  return !image.cube && image.width > 0 && image.height > 0 &&
         image.width <= 2048 && image.height <= 2048;
}

/// 只绑定材质引用的唯一已声明目标。遇到歧义时保留原贴图和所有已解析的脚本槽。
void BindSharedMonitor(StageScene& scene,
                       const std::set<std::uint32_t>& targets);

/// 模组只迁移了物件集与贴图表时，用原始视频 ID 和本场 FB04 名称共同核对。
void BindRelocatedMovie(StageScene& scene, std::string_view stage,
                        int declared_id);

}  // namespace anydiva::scene_detail

#endif  // ANYDIVA_SRC_SCENE_MONITOR_BINDING_H_
