#include "scene/camera_angles.h"

#include <iostream>
#include <stdexcept>

#include "scene/render_params.h"

namespace {
using namespace anydiva;

void Require(bool ok, const char* what) {
  if (!ok)
    throw std::runtime_error(what);
}

/// 第三槽命中会影响从未触发过的第一槽。退出只改第三槽，换灯后恢复场景颜色。
void TestSharedLight() {
  ViewCamera camera;
  camera.eye = {0, 0, 0};
  camera.target = {0, 1, -4};
  CameraAngles::Anchors points{};
  points[0] = DscVector{0, -1, -1};
  points[2] = DscVector{0, 1, -2};
  CameraAngles off;
  off.Advance(0, 1, camera, points);
  Require(!off.Black(), "disabled");
  CameraAngles state({.enabled = true});
  state.Advance(0, 1, camera, points);
  ChartTimeline tl;
  auto colors = state.Colors(tl, 0);
  Require(state.Black() && !colors[0] && colors[2] == true, "shared light");
  RenderParams params;
  params.char_color1 = {1, 1, 1, .1f};
  state.Apply(params);
  Require(params.char_color1[0] == 0 && params.char_color1[3] == 1, "remap");
  camera.target.y = 0;
  state.Advance(1, 1, camera, points);
  Require(state.Black() && state.Colors(tl, 1)[2] == false, "actor exit");
  state.Advance(2, 2, camera, points);
  Require(!state.Black() && state.Colors(tl, 2)[2] == false, "light reset");
  state.Advance(0, 1, camera, points);
  Require(!state.Black() && !state.Colors(tl, 0)[2], "rewind");
}

/// 两个阈值都是严格大于，同拍重复绘制不可提前消费旧姿态。
void TestDispatch() {
  CameraSettings config{.enabled = true, .actor_angle = 0, .camera_angle = 0};
  CameraAngles state(config);
  ViewCamera camera;
  camera.eye = {};
  camera.target = {0, 1, 1};
  CameraAngles::Anchors points;
  points[1] = DscVector{0, 0, 1};
  state.Advance(0, 1, camera, points);
  Require(!state.Black(), "actor equality");
  points[1]->y = 1;
  state.Advance(.01, 1, camera, points);
  state.Advance(.01, 1, camera, points);
  state.Advance(.02, 1, camera, points);
  Require(!state.Black(), "same beat");
  state.Advance(.03, 1, camera, points);
  Require(state.Black(), "delayed actor position");
  camera.target.y = 0;
  state.Advance(.04, 2, camera, points);
  Require(!state.Black(), "camera equality");
  config.old_address = true;
  CameraAngles legacy(config);
  camera.target.y = 1;
  points[1]->y = 0;
  legacy.Advance(0, 1, camera, points);
  points[1]->y = 1;
  legacy.Advance(1, 1, camera, points);
  Require(legacy.Black(), "current pose");
}
}  // namespace

int main() {
  try {
    TestSharedLight();
    TestDispatch();
  } catch (const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
  }
  return 0;
}
