#include "scene/camera_angles.h"

#include <cmath>

#include "scene/render_params.h"

namespace anydiva {
namespace {
/// 原组件分别计算目标点和每个演员相对机位的仰角，保留其角度换算常数。
float Elevation(DscVector eye, DscVector p) {
  const float x = p.x - eye.x, z = p.z - eye.z;
  return std::atan2(p.y - eye.y, std::sqrt(x * x + z * z)) * 180.f /
         3.14152646f;
}
}  // namespace

void CameraAngles::Advance(double seconds, std::size_t revision,
                           const ViewCamera& view, const Anchors& positions) {
  if (!Enabled() || !std::isfinite(seconds))
    return;
  if (time_ && seconds < *time_)
    Reset();
  if (revision != revision_) {
    black_ = false;
    revision_ = revision;
  }
  if (time_ == seconds)
    return;
  const bool upward = Elevation(view.eye, view.target) > settings_.camera_angle;
  for (std::size_t i = 0; i < positions.size(); ++i) {
    if (!positions[i])
      continue;
    // 1.03 的 +5FA8 是 +21C0 的旧副本，旧版插件直接取当前 +219C。
    // 新演员装配初期缺少历史时以最早的有效样本填充。
    const auto p =
        settings_.old_address
            ? *positions[i]
            : older_[i].value_or(previous_[i].value_or(*positions[i]));
    const bool hit = upward && Elevation(view.eye, p) > settings_.actor_angle;
    if (hit)
      black_ = true;
    if (hit_[i] != hit) {
      hit_[i] = hit;
      changed_[i] = seconds;
    }
  }
  older_ = previous_;
  previous_ = positions;
  time_ = seconds;
}

void CameraAngles::Apply(RenderParams& lighting) const {
  if (!black_)
    return;
  lighting.char_color0 = {};
  lighting.char_color1 = {0.f, 0.f, 0.f, 1.f};
}

CameraAngles::Overrides CameraAngles::Colors(const ChartTimeline& tl,
                                             double seconds) const {
  Overrides result{};
  for (int i = 0; i < static_cast<int>(changed_.size()); ++i) {
    if (!changed_[i])
      continue;
    const auto command = tl.CharaColorTime(i, seconds);
    if (!command || *command <= *changed_[i])
      result[i] = hit_[i];
  }
  return result;
}
}  // namespace anydiva
