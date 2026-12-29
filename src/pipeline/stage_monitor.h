#ifndef ANYDIVA_SRC_PIPELINE_STAGE_MONITOR_H_
#define ANYDIVA_SRC_PIPELINE_STAGE_MONITOR_H_

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "scene/monitor_binding.h"
#include "scene/scene.h"

namespace anydiva::pipeline_detail {

/// 舞台表指定的监视器读取前一帧。双缓冲只记索引，纹理仍由管线的 Target 持有。
struct StageMonitor {
  int texture_id = -1, read = -1, latest = -1;
  int width{}, height{};
  bool pending{};
  double time{};

  /// 每次主画面调用一次。显式定位即使只跨一帧也要先取景，暂停时保持读写面不变。
  bool Select(int id, double seconds, bool reset = false) {
    if (id < 0 || !std::isfinite(seconds)) {
      *this = {};
      return false;
    }
    const bool prime =
        reset || texture_id != id || seconds < time || seconds - time > .35;
    if (prime)
      *this = {};
    if (prime || seconds != time) {
      texture_id = id;
      time = seconds;
      read = latest;
      pending = true;
    }
    return prime;
  }

  /// 异步切场可能仍在绘制上一舞台。只允许目标 ID 匹配且尺寸可信的二维贴图。
  void Bind(const StageScene* stage) {
    width = height = 0;
    if (texture_id < 0 || !stage || stage->stage_monitor_image < 0 ||
        std::size_t(stage->stage_monitor_image) >= stage->images.size())
      return;
    const auto& image = stage->images[stage->stage_monitor_image];
    if (image.rom_texture_id != std::uint32_t(texture_id) ||
        !scene_detail::ValidMonitorImage(image))
      return;
    width = image.width;
    height = image.height;
  }

  /// 每个时刻最多写一次。预取后可立即读取首张画面，后续由下一时刻的 select 发布。
  int AcquireWrite() {
    if (!pending || !width)
      return -1;
    latest = latest == 0 ? 1 : 0;
    if (read < 0)
      read = latest;
    pending = false;
    return latest;
  }
};

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_STAGE_MONITOR_H_
