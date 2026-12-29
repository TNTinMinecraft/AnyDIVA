#include <cmath>
#include <iostream>
#include <stdexcept>

#include "actors/assets.h"
#include "pipeline/shadow_fit.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/render_params.h"

namespace {
using namespace anydiva;
using namespace anydiva::pipeline_detail;

/// 实际加载两套服装与舞台参数，按 60 Hz 重放至抓帧时刻。只读 CPU 姿态，不创建窗口。
struct Track {
  Actors& actors;
  const RenderParamTrack& params;
  ShadowAnchor history;
  int tick{};

  /// 镜头中的角色相距不足 7 米，不存在远处候场演员，全部中心都参与取景。
  ShadowLayout Sample(double time) {
    actors.Sample(time);
    const auto& scene = actors.scene;
    if (scene.shadow_centers.empty()) {
      history.count = 0;
      return {};
    }
    ShadowBounds bounds;
    for (auto p : scene.shadow_centers)
      bounds.Add({p[0], p[1], p[2]});
    const auto ft = params.Sample({}, time, false);
    const auto mm = params.Sample({}, time, true);
    const auto& d = ft.shadow_direction;
    for (size_t i = 0; i < 3; ++i)
      if (std::abs(d[i] - mm.shadow_direction[i]) > 1.e-5f)
        throw std::runtime_error(
            "Unexpected light direction change across styles");
    return LayoutShadows(scene.shadow_centers, bounds, history, time,
                         scene.shadow_slots, {d[0], d[1], d[2]}, {0, 1, 0},
                         ft.shadow_range.value_or(0.f));
  }

  /// 依次保留每一帧的光源和目标，不能先跳至末帧再倒推初始中心。
  ShadowLayout Advance(double seconds) {
    while (tick / 60. < seconds)
      Sample(tick++ / 60.);
    return Sample(seconds);
  }
};

/// 参考量来自 MM nonsss 的 cb2[45..46] 与 cb2[49].x。这里仅验证两个风格共享的几何量。
void CheckPair(const Rom& rom) {
  auto entry = rom.Find(44);
  if (!entry || !entry->Choose())
    throw std::runtime_error("Missing duet chart");
  const auto& chart = *entry->Choose();
  auto song = entry->ForChart(chart);
  auto timeline = ChartTimeline::Load(chart.path);
  RenderParamTrack params(rom, song, timeline);
  Actors actors(rom, song, timeline, "");
  Track track{actors, params, {}};
  const auto first = track.Advance(3.956936);
  const auto next = track.Advance(5.714657);
  const bx::Vec3 reference{-.0472f, .8091f, .3106f};
  const float error = bx::distance(next.origin, reference);
  std::cout << "shared drift_mm="
            << 1000 * bx::distance(first.origin, next.origin)
            << " center_error_mm=" << 1000 * error << " radii=" << first.radius
            << ',' << next.radius << '\n';
  // 录制出场时的子帧未知。只限制绝对误差并严格检查跨镜头的稳定性。
  if (first.split || next.split ||
      bx::distance(first.origin, next.origin) > 1.e-5f || error > .025f ||
      std::abs(first.radius - 2.174707f) > .005f ||
      std::abs(next.radius - 2.183009f) > .005f)
    throw std::runtime_error(
        "Shared shadow drifted between original captures 38097 and 38173");
  const auto split = track.Advance(21.395948);
  const auto right =
      bx::sub(bx::add(split.origin, bx::mul(split.atlas_right, split.radius)),
              split.translation);
  const float left_error =
      bx::distance(split.origin, {4.5003f, 1.271f, -1.2905f});
  const float right_error = bx::distance(right, {-1.534f, .836f, -.5388f});
  std::cout << "split radius=" << split.radius
            << " center_error_mm=" << 1000 * left_error << ','
            << 1000 * right_error << '\n';
  if (!split.split || std::abs(split.radius - 2.4f) > .0001f ||
      std::max(left_error, right_error) > .001f)
    throw std::runtime_error(
        "Split shadow no longer matches original capture 38959");
}
}  // namespace

/// 独立集成检查以本地 ROM 为唯一参数，异常消息保留失败的投影阶段。
int main(int argc, char** argv) try {
  if (argc != 2)
    return 2;
  CheckPair(anydiva::Rom::Open(argv[1]));
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
