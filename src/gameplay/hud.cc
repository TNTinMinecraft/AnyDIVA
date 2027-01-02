#include "gameplay/hud.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string_view>

#include <imgui.h>

#include "gameplay/hud_canvas.h"
#include "gameplay/hud_rom.h"
#include "gameplay/hud_state.h"
#include "gameplay/progression.h"
#include "gameplay/rhythm.h"
#include "pipeline/captions.h"
#include "pipeline/render.h"
#include "resources/rom.h"

namespace anydiva {

using hud_internal::Fade;
using hud_internal::Hud;
using hud_internal::kInk;
using hud_internal::kPaper;
using hud_internal::Point;

// 播放器持有曲目与时间轴。ROM 图层初始化失败时只保留诊断信息，避免正常演出落入自绘 HUD。
RhythmHud::Data::Data(const Rom& r, const Song& s, const ChartTimeline& tl,
                      std::string_view language)
    : song(&s), timeline(&tl) {
  try {
    rom_hud = std::make_unique<HudRom>(r, s, language);
  } catch (const std::exception& e) {
    chart_error = e.what();
  }
}

// MV 不建立判定或成绩实例，调试页只持有按当前演出路线解析的谱面。
RhythmHud::Data::Data(const ChartTimeline& tl)
    : timeline(&tl), trajectories(true), ids(true), links(true) {
  // MV 无判定实例，仅在初次打开调试页时建立一次特殊目标索引。
  try {
    // 鉴赏模式保留原始区间位置供调试，但不进入演奏 CHANCE 状态。
    mv_chart = RhythmChart::Read(tl.script, tl.branch, -1, 3);
    const auto& groups = mv_chart->groups;
    auto it = std::find_if(groups.begin(), groups.end(),
                           [](const auto& g) { return g.BranchTarget(); });
    if (it != groups.end())
      mv_branch_group = std::size_t(it - groups.begin());
  } catch (const std::exception& e) {
    chart_error = e.what();
  }
}

RhythmHud::RhythmHud(const Rom& r, const Song& s, const ChartTimeline& tl,
                     std::string_view language)
    : data_(std::make_unique<Data>(r, s, tl, language)) {
}

RhythmHud::RhythmHud(const ChartTimeline& tl)
    : data_(std::make_unique<Data>(tl)) {
}

RhythmHud::~RhythmHud() = default;

void RhythmHud::CopyPlayState(const RhythmHud& from) noexcept {
  use_rom = from.use_rom;
  hit_sounds = from.hit_sounds;
  song_offset = from.song_offset;
  assist = from.assist;
  timing_adjusted = from.timing_adjusted;
  clear_marks = from.clear_marks;
  rhythm_icons = from.rhythm_icons;
  dim = from.dim;
  modifier = from.modifier;
  data_->life = from.data_->life;
  data_->submenu = from.data_->submenu;
  data_->option = from.data_->option;
  data_->trajectories = from.data_->trajectories;
  data_->ids = from.data_->ids;
  data_->links = from.data_->links;
  data_->edges_only = from.data_->edges_only;
  data_->lookahead = from.data_->lookahead;
}

// 生命变化动画按更新次数而非时间差前进。绘制时再次传入同一时刻不会重复扣减等待。
void RhythmHud::AdvanceLife(const RhythmGame& game, double time) {
  data_->life.Advance(time, game.life, game.life_bonus);
}

void RhythmHud::Reset() {
  if (data_ && data_->rom_hud)
    data_->rom_hud->begin();
  if (data_) {
    data_->submenu = -1;
    data_->option = 0;
    data_->result_since = data_->decision_since = -1;
    data_->result_page = 0;
    SetVpResult(0, 0);
    SetRank({});
    data_->result_choice = 1;
    data_->skipped_intro = data_->result_fallback = false;
  }
}

namespace {

constexpr ImGuiWindowFlags kActionWindow =
    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
    ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav;

// 居中窗口限制在逻辑画布内。过窄的视口保留 ImGui 滚动区域。
void PlaceDialog(const Hud& hud, float w) {
  ImGui::SetNextWindowPos(hud.Screen({640, 360}), ImGuiCond_Always, {.5f, .5f});
  ImGui::SetNextWindowSize({std::min(w, 1280 * hud.scale), 0});
  ImGui::SetNextWindowSizeConstraints({0, 0},
                                      {1280 * hud.scale, 720 * hud.scale});
}

// 设置会跨会话保留。解释本局没有成绩与经验的原因，避免误报为写盘失败。
const char* UnrankedReason(const RhythmGame& game, int modifier) {
  if (game.practice)
    return "练习模式 · 不计成绩和经验";
  if (game.no_fail)
    return "不失败已开启 · 不计成绩和经验";
  if (modifier != 0)
    return "音符选项已开启 · 不计成绩和经验";
  if (!game.Cleared())
    return "未通过 · 不计成绩和经验";
  return nullptr;
}

void ShowRecordStatus(const Hud& hud, const char* reason, bool new_best,
                      std::string_view error) {
  if (!reason && error.empty() && !new_best)
    return;
  ImGui::AlignTextToFramePadding();
  if (reason)
    ImGui::TextDisabled("%s", reason);
  else if (!error.empty()) {
    ImGui::TextColored({1, .48f, .45f, 1}, "成绩保存失败");
    ImGui::SetItemTooltip("%.*s", int(error.size()), error.data());
  } else
    ImGui::TextColored({1, .83f, .3f, 1}, "新纪录");
  if (hud.scale > .43f)
    ImGui::SameLine();
}

// 直接展示五行的独立舍入百分比。生命耗尽后，未演奏的组不会被补作 WORST。
void ResultTable(const RhythmGame& game, const RhythmResultRows& rows) {
  constexpr const char* labels[]{"COOL", "FINE", "SAFE", "SAD",
                                 "WRONG + WORST"};
  if (!ImGui::BeginTable(
          "##resultRows", 3,
          ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
    return;
  ImGui::TableSetupColumn("判定", ImGuiTableColumnFlags_WidthStretch, 1.5f);
  ImGui::TableSetupColumn("组数", ImGuiTableColumnFlags_WidthStretch, 1.f);
  ImGui::TableSetupColumn("全曲占比", ImGuiTableColumnFlags_WidthStretch, 1.f);
  ImGui::TableHeadersRow();
  for (std::size_t i = 0; i < rows.count.size(); ++i) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(labels[i]);
    ImGui::TableNextColumn();
    ImGui::Text("%d", rows.count[i]);
    ImGui::TableNextColumn();
    ImGui::Text("%d.%02d%%", rows.percent[i] / 100, rows.percent[i] % 100);
  }
  ImGui::EndTable();
  ImGui::TextDisabled("错键 %d    漏键 %d    全曲 %d 组", game.counts[4],
                      game.counts[5], game.JudgementCount());
}

// ImGui 与 ROM 共用评级、达成率和分项。双滑会同时记入同押与滑动，禁止把分项之和当作总分。
void ResultDetails(const RhythmGame& game, const char* title,
                   const std::string& level) {
  ImGui::TextWrapped("%s    %s", title, level.c_str());
  ImGui::Separator();
  const bool clear = game.Cleared();
  const auto color =
      clear ? ImVec4(.45f, 1, .82f, 1) : ImVec4(1, .55f, .49f, 1);
  ImGui::TextColored(color, "%s    %s", clear ? "通过" : "未通过",
                     game.Grade().c_str());
  const auto result = game.ResultScore();
  ImGui::TextWrapped("得分 %d    达成率 %.2f%%    通关线 %d%%", result.total,
                     game.PackedAccuracy() / 100., game.ClearLine());
  const auto rows = game.ResultRows();
  ResultTable(game, rows);
  ImGui::Separator();
  ImGui::TextWrapped("最大连击 %d    CHANCE %d    满生命奖励 %d",
                     game.max_combo, game.bonus_score, game.life_bonus);
  ImGui::TextWrapped("同押与 HOLD %d    其中 HOLD %d", rows.multi_hold,
                     result.hold);
  if (game.HasSlides())
    ImGui::TextWrapped("SLIDE %d    其中连滑奖励 %d", result.slide,
                       result.chain);
  ImGui::Separator();
}

// ImGui 页没有独立奖励翻页，直接呈现已结算值。窄屏下进度条随可用宽度缩短。
void ShowRank(const RankChange& change, bool artwork) {
  const auto& rank = change.after;
  if (!rank.available)
    return;
  ImGui::TextWrapped("玩家等级  %d    经验  +%d    累计  %d", rank.level,
                     change.Earned(), rank.total);
  if (artwork)
    return;
  char caption[96];
  if (rank.maxed)
    std::snprintf(caption, sizeof(caption), "已满级");
  else
    std::snprintf(caption, sizeof(caption), "距离下一级还需 %d",
                  rank.Remaining());
  ImGui::ProgressBar(rank.frame / 100.f, {-1, 0}, caption);
}

// 720p 下 ROM 结果表延伸到 y=618，按钮锚定在画面底部，为最后一行留出空间。
int ShowResult(const Hud& hud, const RhythmGame& game, bool artwork,
               bool new_best, std::string_view error, const char* title,
               const std::string& level, int earned_vp, int total_vp,
               const RankChange& rank, const char* reason) {
  if (artwork)
    ImGui::SetNextWindowPos(hud.Screen({1260, 708}), ImGuiCond_Always, {1, 1});
  else
    PlaceDialog(hud, 560);
  int action = 0;
  if (ImGui::Begin(
          "演奏结果###RhythmResult", nullptr,
          kActionWindow | (artwork ? ImGuiWindowFlags_NoTitleBar : 0))) {
    if (!artwork)
      ResultDetails(game, title, level);
    ShowRecordStatus(hud, reason, new_best, error);
    if (earned_vp > 0)
      ImGui::Text("获得 VP  +%d      总计 VP  %d", earned_vp, total_vp);
    ShowRank(rank, artwork);
    if (ImGui::Button("重新开始  R"))
      action = 2;
    ImGui::SameLine();
    if (ImGui::Button("返回曲库  Enter"))
      action = 3;
  }
  ImGui::End();
  return action;
}

// ROM 字库与后备字体使用同一拍的键，避免过期的编辑字幕从后备路径重新出现。
void PlayLabels(Hud& hud, const Song& song, int key, bool artwork, bool lyrics,
                Captions* captions) {
  auto label = [&](Point p, float size, std::string_view value, float max_width,
                   float anchor = 0) {
    hud.Text(p + Point{1, 1}, size, kInk, value, anchor, max_width);
    hud.Text(p, size, kPaper, value, anchor, max_width);
  };
  if (artwork && !(captions && captions->Title()))
    label({171, 17}, 26, song.title, 575);
  if (!lyrics || key < 0 || (captions && captions->Line(key, true)))
    return;
  auto line = song.verses.find(key);
  if (line == song.verses.end() || line->second.empty())
    return;
  if (artwork)
    label({115, 661}, 23, line->second, 1120);
  else
    label({640, 626}, 24, line->second, 1040, .5f);
}

// 两项独立保留，校准总量只在目标派发时取样，已有目标和歌曲时钟不变。
void TimingControls(int& selected, int& offset, int& song_offset,
                    bool& adjusted) {
  auto adjustment = [&](int row, const char* label, int& value) {
    ImGui::PushID(row);
    ImGui::Text("%s  %s  %+d ms", selected == row ? ">" : " ", label, value);
    ImGui::SetNextItemWidth(-1);
    const bool changed =
        ImGui::SliderInt("##timingOffset", &value, -150, 150, "%+d ms",
                         ImGuiSliderFlags_AlwaysClamp);
    if (changed || ImGui::IsItemActive() || ImGui::IsItemClicked()) {
      adjusted = true;
      selected = row;
    }
    if (ImGui::Button("- 1 ms")) {
      adjusted = true;
      value = std::max(-150, value - 1);
      selected = row;
    }
    ImGui::SameLine();
    if (ImGui::Button("+ 1 ms")) {
      adjusted = true;
      value = std::min(150, value + 1);
      selected = row;
    }
    ImGui::SameLine();
    if (ImGui::Button("重置")) {
      adjusted = true;
      value = 0;
      selected = row;
    }
    ImGui::PopID();
  };
  adjustment(0, "全局校准", offset);
  adjustment(1, "本曲校准", song_offset);
  ImGui::Text("合计  %+d ms    正值提前，负值推迟", offset + song_offset);
  ImGui::TextDisabled("上下键选择，左右键微调，新目标生效");
  ImGui::TextWrapped("校准会冻结本局结算分数和达成率。重新开始后恢复更新。");
}

// 保持选项行顺序与 PauseKey 的方向键索引一致。
void PauseOptions(int selected, bool& hit_sounds, bool& lyrics, float& dim,
                  bool& assist) {
  auto mark = [selected](int i) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(selected == i ? ">" : " ");
    ImGui::SameLine(24.f);
  };
  mark(0);
  ImGui::Checkbox("打击音效", &hit_sounds);
  mark(1);
  ImGui::Checkbox("显示歌词", &lyrics);
  mark(2);
  ImGui::SliderFloat("背景压暗", &dim, 0.f, 1.f, "%.2f",
                     ImGuiSliderFlags_AlwaysClamp);
  mark(3);
  ImGui::Checkbox("同押辅助  ALMOST", &assist);
  ImGui::SetItemTooltip(
      "按下方向数量符合同押要求时，前三档错键不扣生命。分数与连击仍按错键处理。");
  ImGui::TextDisabled("上下键选择，左右键调整");
}

}  // namespace

void RhythmHud::SetVpResult(int earned, int total) {
  data_->earned_vp = earned;
  data_->total_vp = total;
  data_->vp_since = -1.;
}

void RhythmHud::SetRank(const RankChange& change) {
  data_->rank = change;
}

float RhythmHud::RankEffectFrame() const {
  if (!use_rom || !data_->rom_hud || data_->result_page != 3)
    return -1.f;
  return data_->rom_hud->RankEffectFrame();
}

bool RhythmHud::RankGrowing() const {
  return use_rom && data_->rom_hud && data_->result_page == 3 &&
         data_->rom_hud->RankGrowing();
}

int RhythmHud::ResultPage() const {
  return data_->result_page;
}

int RhythmHud::ResultKey(int key) {
  auto& state = *data_;
  switch (key) {
    case SDLK_R:
      return 2;
    case SDLK_ESCAPE:
      return 3;
    case SDLK_UP:
    case SDLK_DOWN:
    case SDLK_LEFT:
    case SDLK_RIGHT:
      if (use_rom && state.result_page == 2 && !state.result_fallback)
        state.result_choice = 1 - state.result_choice;
      return 0;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_SPACE:
      if (!use_rom || !state.rom_hud || state.result_fallback)
        return 3;
      if (state.result_page == 2)
        return state.result_choice == 0 ? 2 : 3;
      // 玩家主动推进后立即显示完整统计，不要求再等待演出的剩余时间。
      state.skipped_intro = true;
      if (state.result_page == 0)
        state.result_page = 1;
      else if (state.result_page == 1 &&
               (state.earned_vp > 0 || state.rank.Earned() > 0))
        state.result_page = 3;
      else
        state.result_page = 2;
      return 0;
    default:
      return 0;
  }
}

int RhythmHud::DrawResult(const RhythmGame& game, double t,
                          const std::string& level, bool toon, bool new_best,
                          std::string_view score_error) {
  auto& state = *data_;
  Hud hud(*ImGui::GetMainViewport());
  const double now = ImGui::GetTime();
  if (state.result_since < 0)
    state.result_since = now;
  const double elapsed = std::max(0., now - state.result_since);
  auto* rom = use_rom ? state.rom_hud.get() : nullptr;
  const auto& title =
      state.song ? state.song->title : state.timeline->script.name;
  const char* reason = UnrankedReason(game, modifier);
  auto fallback = [&](bool artwork) {
    if (use_rom)
      state.result_fallback = true;
    return ShowResult(hud, game, artwork, new_best, score_error, title.c_str(),
                      level, state.earned_vp, state.total_vp, state.rank,
                      reason);
  };
  if (!rom)
    return fallback(false);
  if (state.result_fallback)
    return fallback(rom->DrawResult(game, level, elapsed, new_best));
  const auto& io = ImGui::GetIO();
  const bool click =
      !io.WantCaptureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
  // 推进到操作页的这一击不能同时按下刚刚出现的按钮。
  const bool choosing = state.result_page == 2;
  if (click && !choosing)
    ResultKey(SDLK_RETURN);

  // 生命仍有剩余但达成率不足时只播 NOT CLEAR，不显示生命耗尽演出。
  const double banner = game.failed ? HudRom::kFailureSeconds : 0.;
  const double details = elapsed - banner - HudRom::kRatingSeconds;
  if (state.result_page == 0) {
    if (elapsed < banner) {
      if (rom->DrawFailure(game, t, level, toon, dim, elapsed, &state.life))
        return 0;
    } else if (details < 0 && rom->DrawRating(game, level, elapsed - banner)) {
      return 0;
    }
    if (details < 0)
      state.skipped_intro = true;
    state.result_page = 1;
  }
  if (state.result_page == 3) {
    if (state.vp_since < 0)
      state.vp_since = now;
    if (rom->DrawVp(game, level, now - state.vp_since, state.earned_vp,
                    state.total_vp, &state.rank))
      return 0;
    state.result_page = 2;
  }
  if (!rom->DrawResult(game, level, std::max(0., details), new_best,
                       !state.skipped_intro))
    return fallback(false);
  if (state.result_page == 1) {
    // 仅在需要时提示本地存档状态。原始结算画面不叠加第二套 ImGui 按钮。
    if (reason && game.Cleared())
      hud.Text({640, 665}, 21, kPaper, reason, .5f);
    else if (!reason && !score_error.empty())
      hud.Text({640, 665}, 21, kPaper, "成绩保存失败", .5f);
    return 0;
  }
  if (state.decision_since < 0)
    state.decision_since = now;
  int hover = !choosing || io.WantCaptureMouse
                  ? -1
                  : rom->ResultAt((io.MousePos.x - hud.origin.x) / hud.scale,
                                  (io.MousePos.y - hud.origin.y) / hud.scale);
  if (hover >= 0 && (io.MouseDelta.x || io.MouseDelta.y || click))
    state.result_choice = hover;
  if (!rom->ResultActions(state.result_choice, now - state.decision_since))
    return fallback(true);
  if (hover >= 0)
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  return click && hover >= 0 ? ResultKey(SDLK_RETURN) : 0;
}

HudRom* RhythmHud::BeginRomFrame() {
  auto* rom = data_->rom_hud.get();
  if (!rom)
    return nullptr;
  rom->begin();
  if (!use_rom)
    return nullptr;
  rom->SetModifier(modifier);
  rom->SetClearMarks(clear_marks);
  rom->SetRhythmIcons(rhythm_icons);
  return rom;
}

void RhythmHud::PrimeOpening(Renderer& renderer, const RhythmGame& game,
                             double time, std::string_view level, bool toon) {
  if (!use_rom)
    return;
  auto* rom = BeginRomFrame();
  if (!rom)
    throw std::runtime_error("gam_cmn 演奏图集不可用  " + data_->chart_error);
  // 加载可能持续多帧。只在副本上对齐首帧生命值，实际等待计数从演奏时开始。
  auto life = data_->life;
  life.Advance(time, game.life, game.life_bonus);
  if (!rom->DrawPlay(game, time, level, toon, dim, &life))
    throw std::runtime_error("gam_cmn 演奏首帧生成失败");
  Submit(renderer);
  // 图集和 GPU 图块留在本场缓存，下一帧不得复用冻结时刻的绘制命令。
  rom->begin();
}

int RhythmHud::Draw(const RhythmGame& game, double t, int held,
                    const std::string& level, bool toon, bool paused,
                    bool finished, bool new_best, int& choice, int& offset,
                    bool& lyrics, std::string_view score_error,
                    Captions* captions, const LyricClock* lyric_clock) {
  auto* rom = BeginRomFrame();
  Hud hud(*ImGui::GetMainViewport());
  if (!(hud.scale > 0) || !std::isfinite(t))
    return 0;

  // 暂停与结算时音轨冻结，菜单动画使用独立的界面时钟。
  const double now = ImGui::GetTime();
  AdvanceLife(game, t);
  if (finished)
    return DrawResult(game, t, level, toon, new_best, score_error);
  // 暂停层覆盖冻结的演奏画面，不推进谱面。
  bool artwork = rom && rom->DrawPlay(game, t, level, toon, dim, &data_->life);
  // 自绘 ImGui HUD 仅在测试/API 显式关闭 ROM 时使用。ROM 资源缺失时保持
  // 演出画面干净并把错误交给诊断页，避免把非原版布局伪装成正式界面。
  if (!artwork && !paused && !use_rom)
    DrawRhythmHud(game, t, held,
                  data_->song ? data_->song->title : std::string{}, level,
                  game.practice, modifier, dim, data_->life.trailing());
  if (data_->song && (artwork || !paused)) {
    // HUD 单独预览没有连续派发历史，按目标时刻定位。
    LyricClock located;
    if (!lyric_clock) {
      located.Advance(data_->timeline->lyrics, t, 1);
      lyric_clock = &located;
    }
    PlayLabels(hud, *data_->song, lyric_clock->Key(), artwork, lyrics,
               captions);
  }
  if (!paused)
    return 0;

  choice = std::clamp(choice, 0, 4);
  if (data_->submenu < 0 && rom) {
    const auto& io = ImGui::GetIO();
    int hover = io.WantCaptureMouse
                    ? -1
                    : rom->PauseAt((io.MousePos.x - hud.origin.x) / hud.scale,
                                   (io.MousePos.y - hud.origin.y) / hud.scale);
    const bool click =
        hover >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    // 只有光标移动或点击才接管选择，避免静止鼠标抵消方向键与手柄操作。
    if (hover >= 0 && (click || io.MouseDelta.x || io.MouseDelta.y))
      choice = hover;
    if (rom->Pause(choice, now)) {
      if (hover >= 0)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      return click ? Activate(choice) : 0;
    }
  }

  hud.Rect({0, 0}, {1280, 720}, Fade(kInk, .58f));
  PlaceDialog(hud, 430);
  int command = 0;
  const char* title = data_->submenu == 2   ? "判定校准###RhythmPause"
                      : data_->submenu == 3 ? "游戏选项###RhythmPause"
                                            : "暂停###RhythmPause";
  if (ImGui::Begin(title, nullptr, kActionWindow)) {
    if (data_->submenu == 2) {
      TimingControls(data_->option, offset, song_offset, timing_adjusted);
    } else if (data_->submenu == 3) {
      PauseOptions(data_->option, hit_sounds, lyrics, dim, assist);
    } else {
      constexpr const char* items[]{"继续演奏", "重新开始", "判定校准",
                                    "游戏选项", "返回选曲"};
      for (int i = 0; i < 5; ++i)
        if (ImGui::Selectable(items[i], choice == i, 0, {0, 32}))
          command = Activate(choice = i);
      ImGui::TextDisabled("上下键选择，Enter 确认，Esc 继续演奏");
    }
    if (data_->submenu >= 0 && ImGui::Button("完成  Enter / Esc", {-1, 32}))
      data_->submenu = -1;
  }
  ImGui::End();
  return command;
}

void RhythmHud::Submit(Renderer& renderer) {
  if (!data_ || !data_->rom_hud)
    return;
  if (!use_rom) {
    // draw 与 submit 之间也可能收到 F7 切换。
    data_->rom_hud->begin();
    return;
  }
  const auto& draws = data_->rom_hud->Draws();
  if (!draws.empty())
    renderer.Aet(data_->layer, draws, true, true);
}

// 同一批 SDL 事件可以包含修改、关闭子菜单与继续演奏。立即写回，避免下一帧
// 绘制之前的 Reset 丢掉歌词操作，暂停页的修改仍只作用于本局。
bool RhythmHud::PauseKey(int key, int& offset, bool& lyrics) {
  if (data_->submenu < 0)
    return false;
  switch (key) {
    case SDLK_ESCAPE:
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_SPACE:
      data_->submenu = -1;
      return true;
    case SDLK_UP:
    case SDLK_DOWN: {
      const int rows = data_->submenu == 2 ? 2 : 4;
      data_->option =
          (data_->option + (key == SDLK_DOWN ? 1 : rows - 1)) % rows;
      return true;
    }
    case SDLK_LEFT:
    case SDLK_RIGHT: {
      int delta = key == SDLK_RIGHT ? 1 : -1;
      if (data_->submenu == 2) {
        timing_adjusted = true;
        int& value = data_->option ? song_offset : offset;
        value = std::clamp(value + delta, -150, 150);
      } else if (data_->option == 0)
        hit_sounds = !hit_sounds;
      else if (data_->option == 1)
        lyrics = !lyrics;
      else if (data_->option == 2)
        dim = std::clamp(dim + delta * .05f, 0.f, 1.f);
      else
        assist = !assist;
      return true;
    }
    default:
      return false;
  }
}

int RhythmHud::Activate(int choice) {
  if (choice == 2 || choice == 3) {
    data_->submenu = choice;
    data_->option = 0;
    return 0;
  }
  return choice == 0 ? 1 : choice == 1 ? 2 : choice == 4 ? 3 : 0;
}

}  // namespace anydiva
