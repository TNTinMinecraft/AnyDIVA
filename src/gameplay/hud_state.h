#ifndef ANYDIVA_SRC_GAMEPLAY_HUD_STATE_H_
#define ANYDIVA_SRC_GAMEPLAY_HUD_STATE_H_

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "gameplay/hud.h"
#include "gameplay/hud_life.h"
#include "gameplay/hud_rom.h"
#include "gameplay/progression.h"
#include "gameplay/rhythm.h"
#include "pipeline/render.h"

namespace anydiva {
// 持有本次演出和 MV 调试共享的预览状态。song、timeline 由外层 Show 持有。
struct RhythmHud::Data {
  const Song* song{};
  const ChartTimeline* timeline{};
  std::unique_ptr<HudRom> rom_hud;
  AetLayer layer;
  hud_internal::LifeGauge life;
  int submenu{-1};
  int option{};
  // 结算起点独立于暂停菜单。切换 F7 仅切绘制路径，不重放失败动画。
  double result_since{-1}, decision_since{-1};
  int result_page{}, result_choice{1};
  int earned_vp{}, total_vp{};
  RankChange rank{};
  double vp_since{-1};
  bool skipped_intro{}, result_fallback{};
  bool trajectories{}, ids{}, links{}, edges_only{};
  int lookahead = 8;
  std::optional<RhythmChart> mv_chart;
  std::optional<std::size_t> mv_branch_group;
  std::string chart_error;

  Data(const Rom& rom, const Song& song, const ChartTimeline& timeline,
       std::string_view language);
  explicit Data(const ChartTimeline& timeline);
  // 按音轨秒数绘制轨迹。只有 MV 检视器传入可写跳转目标。
  void Preview(const RhythmChart&, double, std::size_t,
               double* seek_to = nullptr, const RhythmGame* game = nullptr,
               int modifier = 0);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_GAMEPLAY_HUD_STATE_H_
