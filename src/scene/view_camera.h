#ifndef ANYDIVA_SRC_SCENE_VIEW_CAMERA_H_
#define ANYDIVA_SRC_SCENE_VIEW_CAMERA_H_

#include "resources/dsc.h"

namespace anydiva {
class CameraTrack;

/// 已决议的世界空间镜头。滚转、垂直视角均用弧度，近裁面以米计。
struct ViewCamera {
  DscVector eye{0, 1.18f, 4.3f}, target{0, .96f, 0}, up{0, 1, 0};
  float fov = .67f, near_clip = .05f, roll = 0;
  int cue = -1;
  bool edit = false;
};

/// 主视口和历史重建共用同一镜头优先级。无派发历史时按谱面时间取样。
ViewCamera ResolveCamera(const ChartTimeline& timeline,
                         const CameraTrack& track, double seconds, bool fixed,
                         const EditCameraClock* clock = nullptr,
                         const CameraTargets* targets = nullptr);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_VIEW_CAMERA_H_
