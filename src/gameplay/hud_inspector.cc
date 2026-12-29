#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>

#include <imgui.h>

#include "gameplay/hud.h"
#include "gameplay/hud_canvas.h"
#include "gameplay/hud_state.h"
#include "gameplay/note_display.h"
#include "gameplay/rhythm.h"
#include "resources/dsc.h"

namespace anydiva {
using hud_internal::Fade;
using hud_internal::Flight;
using hud_internal::Hud;
using hud_internal::JudgeColor;
using hud_internal::JudgeLabel;
using hud_internal::kAmber;
using hud_internal::kColors;
using hud_internal::kCoral;
using hud_internal::kInk;
using hud_internal::kKeys;
using hud_internal::kMint;
using hud_internal::kPaper;
using hud_internal::Target;

namespace {
constexpr const char* kGrades[] = {"COOL", "FINE",  "SAFE",
                                   "SAD",  "WRONG", "WORST"};

// 调试页保留单独的 WRONG 桶。结算页按 C# 画面合并错键和漏键。
void ShowJudgeCounts(const RhythmGame& game, float column_width) {
  for (int i = 0; i < 6; ++i) {
    if (i % 3)
      ImGui::SameLine(column_width * (i % 3));
    ImGui::Text("%s  %d", kGrades[i], game.counts[i]);
  }
}

// 跟踪掩码按 16 个物理输入槽展开，同一轨道可以有多个来源。
std::string Sources(int mask) {
  constexpr const char* slots[] = {"W", "D", "S", "A", "Q", "E", "I", "L",
                                   "K", "J", "U", "O", "←", "→", "R", "Y"};
  std::string result;
  for (int i = 0; i < 16; ++i)
    if (mask & (1 << i))
      result += slots[i];
  return result.empty() ? "-" : result;
}

// 按谱面原顺序列举各键，用 * 标记 HOLD。分支和 CHANCE 只标注一次。
std::string NoteList(const RhythmGroup& g) {
  std::string label;
  for (auto& note : g.notes) {
    if (!label.empty())
      label += '+';
    label += kKeys[note.lane];
    if (note.Hold())
      label += '*';
  }
  if (g.chain_head)
    label += " 起";
  else if (g.chain_end)
    label += " 尾";
  else if (g.continuation)
    label += " 续";
  if (g.bonus)
    label += " CT";
  if (g.BranchTarget())
    label += " 分支";
  return label;
}

constexpr ImGuiTableFlags kTableFlags =
    ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
    ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerV;

// 分支目标是谱面信息，命中来自本局判定，实际路线则取自播放器投影的时间轴。
// MV 允许定位到目标的音轨秒。演奏中只读判定快照，绝不改变进度或替换路线。
void BranchStatus(const ChartTimeline& timeline, const RhythmChart& chart,
                  std::optional<std::size_t> index, const RhythmGame* game,
                  double* seek_to) {
  if (!index || *index >= chart.groups.size())
    return;
  const auto& group = chart.groups[*index];
  ImGui::Text("演出路线 %s    分支目标 #%zu    %.5f s",
              timeline.branch == 2 ? "成功" : "普通", *index + 1, group.hit);
  if (game) {
    if (const auto* hit = game->FirstBranchHit())
      ImGui::Text("首次命中 #%zu    %.5f s    %s [%d]", hit->group + 1,
                  hit->time, hit->code == 0 ? "COOL" : "FINE", hit->code);
    else
      ImGui::TextDisabled(
          "%s", game->next > *index || game->finished ? "未触发" : "等待判定");
    ImGui::TextDisabled("换码前判定 0 或 1 为成功候选，路线由播放器选择");
  } else if (seek_to && ImGui::Button("定位分支目标")) {
    *seek_to = std::max(0., group.hit);
  }
}

// 21 种原始判定码与两排结算桶并列显示，便于核对错键和同押的归类。
void ResultStatistics(const RhythmGame& game) {
  ImGui::TextDisabled("方括号内为判定码。连滑续点不计入组数。");
  if (!ImGui::BeginTable("##judgementCodes", 6, kTableFlags,
                         {0, ImGui::GetTextLineHeightWithSpacing() * 10}))
    return;
  ImGui::TableSetupScrollFreeze(1, 1);
  for (auto title : {"组别", "COOL", "FINE", "SAFE", "SAD", "WORST"})
    ImGui::TableSetupColumn(title);
  ImGui::TableHeadersRow();
  constexpr const char* labels[]{"单押", "双押", "三押", "四押", "错键与漏击"};
  constexpr int first_code[]{0, 9, 13, 17, 4};
  for (int i = 0; i < 5; ++i) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(labels[i]);
    for (int j = 0; j < (i == 4 ? 5 : 4); ++j) {
      const int code = first_code[i] + j;
      ImGui::TableNextColumn();
      ImGui::Text("[%d] %d", code, game.code_counts[code]);
    }
  }
  for (bool include_wrong : {true, false}) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(include_wrong ? "含错键" : "排除错键");
    for (int n : game.ResultCounts(include_wrong)) {
      ImGui::TableNextColumn();
      ImGui::Text("%d", n);
    }
  }
  ImGui::EndTable();
}

// 偏差统计只收单组有效输入，单位为毫秒。edges_only 只过滤明细表，不改变统计口径。
void InputHistory(const RhythmGame& game, bool& edges_only) {
  int count = 0, early = 0, late = 0;
  double sum = 0, squares = 0;
  for (const auto& e : game.history) {
    // 连滑续点和成批超时都不能代表普通按键的时间误差。
    if (e.end != e.first + 1 || !std::isfinite(e.error) || e.judge == "WRONG" ||
        (game.Group(e.first).Mask() & 48))
      continue;
    ++count;
    early += e.error < 0;
    late += e.error > 0;
    sum += e.error;
    squares += e.error * e.error;
  }
  if (count) {
    double mean = sum / count;
    ImGui::TextWrapped(
        "普通键 %d 组   早 %d / 晚 %d   均值 %+.1f ms   标准差 %.1f ms", count,
        early, late, mean,
        std::sqrt(std::max(0., squares / count - mean * mean)));
  } else
    ImGui::TextDisabled("暂无普通键偏差样本");
  ImGui::Checkbox("只看按下和释放", &edges_only);
  ImGui::SameLine();
  ImGui::TextDisabled("最近 %zu / %zu 次变化", game.history.size(),
                      RhythmGame::kHistoryLimit);
  if (!ImGui::BeginTable("##rhythmHistory", 10, kTableFlags, {0, 164}))
    return;
  ImGui::TableSetupScrollFreeze(1, 1);
  for (auto name : {"采样秒", "按下", "松开", "保持", "结算组", "判定",
                    "误差ms", "生命", "连击", "得分"})
    ImGui::TableSetupColumn(name);
  ImGui::TableHeadersRow();
  for (auto i = game.history.rbegin(); i != game.history.rend(); ++i) {
    if (edges_only && !i->Edge())
      continue;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::Text("%.4f", i->time);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(Sources(i->pressed_keys).c_str());
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(Sources(i->released_keys).c_str());
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(Sources(i->source_keys).c_str());
    ImGui::TableNextColumn();
    if (i->first == i->end)
      ImGui::TextDisabled("-");
    else if (i->first + 1 == i->end)
      ImGui::Text("#%zu", i->end);
    else
      ImGui::Text("#%zu-%zu", i->first + 1, i->end);
    ImGui::TableNextColumn();
    if (!i->judge.empty())
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(JudgeColor(i->judge)),
                         "%s [%d]", JudgeLabel(i->judge, i->code), i->code);
    ImGui::TableNextColumn();
    if (std::isfinite(i->error))
      ImGui::Text("%+.1f", i->error);
    ImGui::TableNextColumn();
    ImGui::Text("%d", i->life);
    ImGui::TableNextColumn();
    ImGui::Text("%d", i->combo);
    ImGui::TableNextColumn();
    ImGui::Text("%d", i->score);
  }
  ImGui::EndTable();
}

// 命中时刻为零点，圆点跟随校准后的采样秒，竖线标记最近各组的误差。
void TimingStrip(const RhythmGame& game, double t) {
  const auto p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  ImGui::Dummy({w, 18});
  if (w <= 0 || !ImGui::IsItemVisible())
    return;
  auto draw = ImGui::GetWindowDrawList();
  auto x = [&](double ms) {
    return p.x + w * (.5f + std::clamp(float(ms / 260), -.5f, .5f));
  };
  auto band = [&](int size, ImU32 color) {
    draw->AddRectFilled({x(-size), p.y + 4}, {x(size), p.y + 14}, color);
  };
  const RhythmGroup* next =
      game.next < game.chart.groups.size() ? &game.Group(game.next) : nullptr;
  bool slide = next && (next->Mask() & 48);
  bool chain = next && (next->chain_head || next->continuation);
  band(130, Fade(kCoral, .58f));
  if (!slide)
    band(100, Fade(kAmber, .65f));
  if (!slide || !chain)
    band(70, Fade(kColors[2], .8f));
  band(slide && !chain ? 70 : 30, Fade(kMint, .75f));
  draw->AddLine({x(0), p.y + 1}, {x(0), p.y + 17}, kPaper);
  int ticks = 0;
  for (auto i = game.history.rbegin(); i != game.history.rend() && ticks < 12;
       ++i) {
    if (!std::isfinite(i->error))
      continue;
    float pos = x(i->error);
    draw->AddLine({pos, p.y + 1}, {pos, p.y + 17},
                  ticks ? Fade(kPaper, .6f) : kAmber, ticks ? 1.f : 3.f);
    ++ticks;
  }
  if (next && game.Active(game.next)) {
    const float error = -game.Remaining(game.next, t);
    if (std::abs(error) <= .130f)
      draw->AddCircleFilled({x(error * 1000), p.y + 9}, 4, kPaper);
  }
  ImGui::SetItemTooltip(
      "左早 / 右晚  ±130 ms\n白点为采样时刻，黄线为最近偏差，灰线为此前偏差");
}

}  // namespace

// t 为预览时刻的音轨秒。仅 MV 模式提供 seek_to，演奏中浏览相邻组不会改变判定进度。
void RhythmHud::Data::Preview(const RhythmChart& chart, double t,
                              std::size_t next, double* seek_to,
                              const RhythmGame* game, int modifier) {
  const auto& groups = chart.groups;
  if (groups.empty()) {
    ImGui::TextDisabled("当前脚本没有节奏目标");
    return;
  }
  if (game)
    ImGui::TextDisabled("活动目标 %zu / %zu    累计未分配 %zu",
                        game->ActiveSlots(), RhythmGame::kTargetSlots,
                        game->DroppedTargets());
  ImGui::Checkbox("目标编号", &ids);
  ImGui::SameLine();
  ImGui::Checkbox("飞行轨迹", &trajectories);
  ImGui::SameLine();
  ImGui::Checkbox("同押与连滑", &links);
  ImGui::SetNextItemWidth(155);
  ImGui::SliderInt("预览组数", &lookahead, 1, 24, "%d",
                   ImGuiSliderFlags_NoInput);
  const auto end = std::min(next + lookahead, groups.size());
  // 实机只读取本轮由判定核心派发的目标。MV 预览仍可检查尚未出现的整张谱面。
  auto sample = [&](std::size_t index) {
    return hud_internal::NoteDisplay::Sample(chart, index, t, modifier, game);
  };
  auto visible = [&](std::size_t index) {
    return (!game || game->Active(index)) && sample(index).start <= t;
  };
  if (ids || links || trajectories) {
    Hud hud(*ImGui::GetMainViewport());
    hud.Clip({0, 0}, {1280, 720});
    for (auto i = end; i > next; --i) {
      const auto& g = game ? game->Group(i - 1) : groups[i - 1];
      if (!visible(i - 1))
        continue;
      const float left = std::clamp(sample(i - 1).left, 0.f, 1.f);
      if (links && (!g.continuation || (i - 1 > next && visible(i - 2))))
        hud.Links(chart, i - 1, next, game);
      for (auto& n : g.notes) {
        auto end_point = Target(n);
        auto color = kColors[n.lane];
        if (trajectories) {
          auto current = Flight(n, left);
          for (int k = 1; k <= 32; ++k) {
            auto p = Flight(n, left * (32 - k) / 32.f);
            hud.Line(current, p, Fade(color, k % 2 ? .45f : 1.f), 2.f);
            current = p;
          }
          hud.Ring(Flight(n, left), 7, color, 2.5f);
          hud.Ring(end_point, 15, color, 2);
          if (seek_to) {
            hud.Disc(end_point, 13, Fade(kInk, .85f));
            hud.Glyph(end_point, 7, n.lane, color);
          }
        }
        if (ids) {
          char label[72];
          std::snprintf(label, sizeof label, "#%zu %s%s", i, kKeys[n.lane],
                        n.Hold() ? "*" : "");
          const float x = std::clamp(end_point.x, 50.f, 1230.f),
                      y = std::clamp(end_point.y + 48, 13.f, 707.f);
          hud.Rect({x - 48, y - 12}, {x + 48, y + 12}, Fade(kInk, .92f), 4);
          hud.Text({x, y}, 18, color, label, .5f, 92);
        }
      }
    }
    hud.draw->PopClipRect();
  }

  if (next < groups.size()) {
    const auto& g = game ? game->Group(next) : groups[next];
    const bool dispatched = !game || game->Active(next);
    ImGui::TextWrapped("#%zu  %s    标志 0x%X", next + 1, NoteList(g).c_str(),
                       unsigned(g.flags));
    ImGui::TextWrapped("谱面生成 %.4f s    谱面命中 %.4f s", g.spawn, g.hit);
    if (dispatched) {
      const auto display = sample(next);
      ImGui::TextWrapped("显示飞行 %.1f ms    倒计时 %.1f ms",
                         display.duration * 1000, display.remaining * 1000);
    } else {
      ImGui::TextDisabled("尚未派发");
    }
    for (auto& n : g.notes) {
      ImGui::TextWrapped("%s  %s  类型 %d   (%.1f, %.1f)   %.1f°   距离 %.1f",
                         kKeys[n.lane],
                         n.Chain()   ? "连滑"
                         : n.Slide() ? "滑动"
                         : n.Hold()  ? "HOLD"
                                     : "按键",
                         n.kind, n.x, n.y, n.angle, n.distance);
      ImGui::SetItemTooltip("振幅 %.2f    频率 %d", n.amplitude, n.frequency);
    }
  } else
    ImGui::TextDisabled("已到谱面末尾");
  if (!ImGui::CollapsingHeader("前后音符组", ImGuiTreeNodeFlags_DefaultOpen))
    return;
  ImGui::TextDisabled("* 长按    起 / 续 / 尾 连滑    CT 奖励段");
  if (!ImGui::BeginTable("##nearNotes", 5, kTableFlags, {0, 220}))
    return;
  ImGui::TableSetupScrollFreeze(1, 1);
  for (auto name : {"组号", "按键", "生成秒", "命中秒", "剩余ms"})
    ImGui::TableSetupColumn(name);
  ImGui::TableHeadersRow();
  for (auto i = next > 3 ? next - 3 : 0; i < end; ++i) {
    const auto& g = game ? game->Group(i) : groups[i];
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    if (seek_to) {
      auto label = "#" + std::to_string(i + 1);
      if (ImGui::Selectable(label.c_str(), i == next,
                            ImGuiSelectableFlags_SpanAllColumns))
        *seek_to = std::max(0., g.hit);
    } else
      ImGui::Text("%s#%zu", i == next ? "> " : "", i + 1);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(NoteList(g).c_str());
    ImGui::TableNextColumn();
    ImGui::Text("%.4f", g.spawn);
    ImGui::TableNextColumn();
    ImGui::Text("%.4f", g.hit);
    ImGui::TableNextColumn();
    if (!game || game->Active(i))
      ImGui::Text("%+.1f", sample(i).remaining * 1000);
    else
      ImGui::TextDisabled("%s", i < next ? "已结算" : "待派发");
  }
  ImGui::EndTable();
}

void RhythmHud::Inspect(const RhythmGame& game, double t, int held,
                        int& offset) {
  ImGui::Text("%s    %zu 组    %d 目标",
              game.practice  ? "练习判定"
              : game.no_fail ? "不失败判定"
                             : "游戏判定",
              game.chart.groups.size(), game.chart.targets);
  ImGui::Text("音轨 %.5f s    DSC %.5f s", t, t + data_->timeline->music_start);
  BranchStatus(*data_->timeline, game.chart, game.BranchGroup(), &game,
               nullptr);
  if (!data_->chart_error.empty())
    ImGui::TextWrapped("HUD 加载失败   %s", data_->chart_error.c_str());
  if (data_->rom_hud)
    ImGui::TextWrapped("HUD   %s", data_->rom_hud->Status().c_str());
  if (ImGui::CollapsingHeader("实时判定", ImGuiTreeNodeFlags_DefaultOpen)) {
    // 原版在调整前先冻结成绩，包括拖至端点或达到上限后再次点击。
    auto calibration = [&](const char* name, int& value) {
      const bool changed = ImGui::SliderInt(name, &value, -150, 150, "%+d ms",
                                            ImGuiSliderFlags_AlwaysClamp);
      if (changed || ImGui::IsItemActive() || ImGui::IsItemClicked())
        timing_adjusted = true;
      ImGui::SetItemTooltip("操作后冻结本局结算分数和达成率，重试恢复。");
    };
    calibration("全局校准", offset);
    calibration("本曲校准", song_offset);
    ImGui::TextDisabled("合计 %+d ms，正值提前，只在新目标派发时生效",
                        offset + song_offset);
    ImGui::Checkbox("同押辅助  ALMOST", &assist);
    const double sample =
        std::isfinite(game.SampledUntil()) ? game.SampledUntil() : t;
    ImGui::Text("采样 %.5f s    命中位 0x%02X    生命 %d", sample,
                unsigned(game.hit_mask), game.life);
    ImGui::Text("保护前生命 %d    触底 %s    ALMOST %d", game.life_before_floor,
                game.floor_hit ? "是" : "否", game.last_almost);
    ImGui::Text("按住 %s    HOLD %s  %.3f s    输入位 0x%04X",
                Sources(held).c_str(), Sources(game.hold_mask).c_str(),
                game.HoldSeconds(), unsigned(game.SourceMask()));
    TimingStrip(game, t);
    if (std::isfinite(game.last_hit)) {
      if (game.last_judge == "WORST")
        ImGui::Text("上次 WORST [%d]  超时", game.last_code);
      else
        ImGui::Text("上次 %s [%d]   %+.1f ms   负早 / 正晚",
                    game.last_almost
                        ? "ALMOST"
                        : JudgeLabel(game.last_judge, game.last_code),
                    game.last_code, game.last_error);
    }
  }
  if (ImGui::CollapsingHeader("计分明细", ImGuiTreeNodeFlags_DefaultOpen)) {
    const int base = game.score - game.combo_bonus - game.life_bonus -
                     game.bonus_score - game.hold_score - game.chain_bonus;
    ImGui::Text("得分 %d    参考分 %d    达成率 %.2f%%", game.score,
                game.reference_score, game.PackedAccuracy() / 100.);
    ImGui::Text("通过线 %.2f%% / %d%%    基准 %d / %d", game.CurrentClearLine(),
                game.ClearLine(), game.border_points, game.border_basis);
    ImGui::Text("基础 %d   连击 %d   满血 %d   奖励段 %d", base,
                game.combo_bonus, game.life_bonus, game.bonus_score);
    ImGui::Text("长按 %d   连滑奖励 %d   连击 %d / %d", game.hold_score,
                game.chain_bonus, game.combo, game.max_combo);
    ShowJudgeCounts(game, 140.f);
  }
  if (ImGui::CollapsingHeader("判定码和结算统计"))
    ResultStatistics(game);
  if (ImGui::CollapsingHeader("输入和判定记录", ImGuiTreeNodeFlags_DefaultOpen))
    InputHistory(game, data_->edges_only);
  data_->Preview(game.chart, t, game.next, nullptr, &game, modifier);
}

void RhythmHud::InspectMv(double t, double& seek_to) {
  seek_to = -1;
  if (!data_->mv_chart) {
    ImGui::TextWrapped("无法预览谱面   %s", data_->chart_error.c_str());
    return;
  }
  const auto& tl = *data_->timeline;
  const auto& chart = *data_->mv_chart;
  const auto& groups = chart.groups;
  ImGui::TextWrapped("MV 谱面预览   %s   %zu 组   %d 目标",
                     tl.script.name.c_str(), groups.size(), chart.targets);
  ImGui::Text("音轨 %.5f s    DSC %.5f s", t, t + tl.music_start);
  if (groups.empty()) {
    ImGui::TextDisabled("当前脚本没有节奏目标");
    return;
  }
  BranchStatus(tl, chart, data_->mv_branch_group, nullptr, &seek_to);
  // 跳转按音频采样点量化。单步跳过同一采样点内的重复时间，预览仍包含所选组。
  auto cursor = [&](double time) {
    return std::lower_bound(
        groups.begin(), groups.end(), time,
        [](const RhythmGroup& group, double at) { return group.hit < at; });
  };
  auto next = cursor(t - .00005), following = cursor(t + .00005);
  // 键盘和程序导航可能直接激活按钮，解引用前仍需检查谱面的首尾边界。
  ImGui::BeginDisabled(next == groups.begin());
  if (ImGui::Button("上一组") && next != groups.begin())
    seek_to = std::max(0., (next - 1)->hit);
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(following == groups.end());
  if (ImGui::Button("下一组") && following != groups.end())
    seek_to = std::max(0., following->hit);
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(next == groups.end());
  if (ImGui::Button("定位到生成时刻") && next != groups.end())
    seek_to = std::max(0., next->spawn);
  ImGui::EndDisabled();
  ImGui::TextDisabled("点击表格行定位到命中时刻，MV 预览不参与判定");
  data_->Preview(chart, t, std::size_t(next - groups.begin()), &seek_to);
}

}  // namespace anydiva
