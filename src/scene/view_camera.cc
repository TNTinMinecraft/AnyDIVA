#include "scene/view_camera.h"

#include "scene/scene.h"

namespace anydiva {
ViewCamera ResolveCamera(const ChartTimeline& tl, const CameraTrack& track,
                         double t, bool fixed, const EditCameraClock* clock,
                         const CameraTargets* targets) {
  ViewCamera view;
  if (fixed)
    return view;
  // 缺镜时保留上一镜在切点的姿态。编辑相机开始后不再借用更早的 A3DA 轨。
  double sample = t;
  for (auto it = tl.cameras.rbegin(); it != tl.cameras.rend(); ++it) {
    if (it->time > t)
      continue;
    if (tl.UsesEdit(t, &*it))
      break;
    auto cut = track.Sample(tl, *it, sample);
    sample = it->time;
    if (!cut)
      continue;
    const auto& a = cut->eye;
    const auto& b = cut->target;
    const float x = b[0] - a[0], y = b[1] - a[1], z = b[2] - a[2];
    if (!(cut->fov > .01f && cut->fov < 3.1f) || x * x + y * y + z * z < 1e-6f)
      continue;
    view.eye = {a[0], a[1], a[2]};
    view.target = {b[0], b[1], b[2]};
    view.roll = cut->roll;
    view.cue = it->offset;
    view.fov = cut->fov;
    tl.ApplyLens(t, view.near_clip, view.fov);
    return view;
  }
  if (auto c = tl.CameraAt(t, clock, targets)) {
    view.edit = true;
    view.eye = c->eye;
    view.target = c->target;
    view.up = c->up;
    view.fov = c->fov;
    view.near_clip = c->near_plane;
    for (auto it = tl.edit_cameras.rbegin(); it != tl.edit_cameras.rend();
         ++it) {
      if (it->time <= t) {
        view.cue = it->offset;
        break;
      }
    }
  }
  return view;
}
}  // namespace anydiva
