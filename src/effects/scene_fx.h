#ifndef ANYDIVA_SRC_EFFECTS_SCENE_FX_H_
#define ANYDIVA_SRC_EFFECTS_SCENE_FX_H_

#include <atomic>
#include <map>
#include <string>

#include "effects/particles.h"
#include "effects/water.h"
#include "effects/weather.h"
#include "pipeline/particle_upload.h"

namespace anydiva {
/// 后台载入的 CPU 侧特效集合，GPU 资源由渲染管线管理。
struct SceneFx {
  Particles particles;
  Weather weather;
  Water water;
  ParticleUpload uploads;

  /// 角色代号用于选择骨骼跟随粒子、环雾冲量及水面接触轨迹。ROM、歌曲和时间轴由演出持有。
  SceneFx(const Rom& rom, const Song& song, const ChartTimeline& tl,
          const ShowEffects& banks, const std::map<int, std::string>& cast,
          const std::atomic_bool* cancelled = nullptr)
      : particles(rom, song, tl, banks, cast),
        weather(rom, song, tl, cast),
        water(rom, song, tl, cast),
        uploads(particles, cancelled) {}

  /// 同步重建骨骼依赖，并清除旧阵容的足迹。Live 异步试穿另建完整候选以便回滚。
  void SetCast(const std::map<int, std::string>& cast) {
    particles.SetCast(cast);
    weather.SetCast(cast);
    water.SetCast(cast);
  }
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_EFFECTS_SCENE_FX_H_
