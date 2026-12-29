#ifndef ANYDIVA_SRC_GAMEPLAY_NOTE_DISPLAY_H_
#define ANYDIVA_SRC_GAMEPLAY_NOTE_DISPLAY_H_

#include <algorithm>
#include <cstddef>

#include "gameplay/rhythm.h"

namespace anydiva::hud_internal {

// 目标本身和判定共享倒计时。近隐或突现只调移动图标与轨迹的透明度。
// left 在漏键后允许为负，供 ROM 绘制退场。start 是按当前倒计时反推的音轨秒。
struct NoteDisplay {
  double start;
  float left;
  float alpha;
  float remaining;
  float duration;
  float step{};  ///< 实际游戏步长（秒），静态预览为零。

  // GPU 提交使用推进前的相位。CPU 抓取的 AET 帧在提交后已多推进 step × 60。
  float Phase() const {
    const float before = duration > 0.f ? left + step / duration : 0.f;
    return std::clamp((1.f - before) * 360.f, 0.f, 539.f);
  }

  // 固定靶退场动画和尾迹亮度都使用推进前的剩余秒数。
  float TargetScale() const {
    return std::clamp(1.f + (remaining + step) / .130f, 0.f, 1.f);
  }

  // 目标出现光圈使用实际已飞行秒数，不按归一化相位缩放。
  float Flash() const { return (duration - remaining - step) * 60.f; }

  // 在途目标只读派发时记录的校准。HI SPEED 半程飞行与渐变区仍为表现近似，
  // 未参与实际判定或分支，离线 MV 由谱面生成时刻与到达时刻重建相同参数。
  static NoteDisplay Sample(const RhythmChart& chart, std::size_t index,
                            double time, int mode, const RhythmGame* game) {
    const auto& group = chart.groups[index];
    const float seconds =
        game ? game->Remaining(index, time) : float(group.hit - time);
    const float flight =
        game ? game->FlightSeconds(index) : float(group.hit - group.spawn);
    const float duration = std::max(0.f, flight * (mode == 1 ? .5f : 1.f));
    const float left = seconds / std::max(.001f, duration);
    const float fade = std::clamp((left - .4f) * 5.f, 0.f, 1.f);
    return {time + (seconds - duration),
            left,
            mode == 2   ? fade
            : mode == 3 ? 1 - fade
                        : 1,
            seconds,
            duration,
            game && game->Active(index) ? game->DisplayStep() : 0.f};
  }

  // 变速时先到达的目标未必先派发，逐个确认后才能画连接线或近距离倒计时。
  static bool Visible(const RhythmGame& game, std::size_t index, double time,
                      int mode) {
    return game.Active(index) &&
           Sample(game.chart, index, time, mode, &game).start <= time;
  }
};

}  // namespace anydiva::hud_internal

#endif  // ANYDIVA_SRC_GAMEPLAY_NOTE_DISPLAY_H_
