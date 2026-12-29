#ifndef ANYDIVA_SRC_SCENE_CAMERA_ANGLES_H_
#define ANYDIVA_SRC_SCENE_CAMERA_ANGLES_H_

#include <array>
#include <cstddef>
#include <optional>

#include "resources/camera_settings.h"
#include "scene/view_camera.h"

namespace anydiva {
struct RenderParams;

/// 相机模组的普通镜头状态。共用灯属于舞台，角色开关则跟随演员，二者生命周期不同。
class CameraAngles {
 public:
  using Anchors = std::array<std::optional<DscVector>, 6>;
  using Overrides = std::array<std::optional<bool>, 6>;

  explicit CameraAngles(CameraSettings settings = {}) : settings_(settings) {}

  bool Enabled() const { return settings_.enabled; }

  /// 清除一次演出的可变状态，保留挂载时读取的阈值。
  void Reset() { *this = CameraAngles(settings_); }

  /// 每次主相机派发完成后调用。同一采样时刻的监视器和主视口只推进一次。
  void Advance(double seconds, std::size_t revision, const ViewCamera& view,
               const Anchors& positions);
  /// 仅在原版会写共用角色灯时覆盖颜色，保留其他灯和前景图层。
  void Apply(RenderParams& lighting) const;
  /// 模组只在越过角度边界时发送 72。之后的谱面指令仍能改写单个槽位。
  Overrides Colors(const ChartTimeline& timeline, double seconds) const;

  std::optional<double> LastTime() const { return time_; }

  bool Black() const { return black_; }

  const auto& Hits() const { return hit_; }

 private:
  CameraSettings settings_;
  std::optional<double> time_;
  std::size_t revision_ = 0;
  bool black_ = false;
  std::array<bool, 6> hit_{};
  std::array<std::optional<double>, 6> changed_{};
  Anchors previous_{}, older_{};
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_CAMERA_ANGLES_H_
