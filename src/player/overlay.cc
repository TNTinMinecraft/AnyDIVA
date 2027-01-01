#include <algorithm>
#include <cstdio>

#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "media/hitsound.h"
#include "pipeline/captions.h"
#include "player/show.h"

namespace anydiva::player {

namespace {
// MV 和演奏暂停共用同一对按钮。调试时 F4 保留给翻页，鼠标和 F3 仍可进入服装选择。
void CastButtons(Show& show, const char* label) {
  if (ImGui::Button(label))
    show.open_editor = Show::Editor::kCharacter;
  ImGui::SetItemTooltip("F3 编辑角色，F4 选择服装，F7 在当前镜头试穿");
  ImGui::SameLine();
  if (ImGui::Button(show.debug ? "服装" : "服装 F4"))
    show.open_editor = Show::Editor::kCostume;
  if (show.debug)
    ImGui::SetItemTooltip("调试页打开时 F4 用于翻页，点击这里仍可直接选择服装");
}
}  // namespace

std::string Timestamp(double t) {
  int s = std::max(0, int(t));
  char text[32];
  std::snprintf(text, sizeof(text), "%d:%02d", s / 60, s % 60);
  return text;
}

void CenterBox(const char* id, float width, float height) {
  auto size = ImGui::GetIO().DisplaySize;
  std::string_view name = id;
  if (name == "Loading")
    id = "载入演出###Loading";
  if (name == "Changing")
    id = "演出阵容###Changing";
  ImGui::SetNextWindowPos({size.x / 2, size.y / 2}, ImGuiCond_Appearing,
                          {.5f, .5f});
  ImGui::SetNextWindowSizeConstraints({width, 0},
                                      {width, std::min(height, size.y - 24)});
  ImGui::Begin(id, nullptr,
               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoSavedSettings);
}

void Show::Announce(std::string message) {
  notice = std::move(message);
  notice_until = ImGui::GetTime() + 1.6;
}

void Show::PlaybackUi(double t, Renderer& renderer) {
  auto display = ImGui::GetIO().DisplaySize;
  const auto& style = ImGui::GetStyle();
  const bool two_rows = display.x < 1150;
  const float bar_height =
      2 * ImGui::GetFrameHeight() + 2 * style.WindowPadding.y +
      (two_rows ? 2 : 1) * ImGui::GetFrameHeightWithSpacing();
  const float covered = controls && show_panels ? bar_height + 22.f : 0.f;
  const int lyric_key = lyric_clock.Key();
  if (lyrics && lyric_key >= 0 &&
      !(captions && captions->Line(lyric_key, false, covered))) {
    const auto& text = request.song.verses;
    if (const auto it = text.find(lyric_key); it != text.end()) {
      const char* words = it->second.c_str();
      float x = (display.x - ImGui::CalcTextSize(words).x * 1.18f) * .5f,
            y = display.y - (controls && show_panels ? bar_height + 46 : 66);
      auto d = ImGui::GetBackgroundDrawList();
      d->AddText(ImGui::GetFont(), 23.6f, {x + 2, y + 2}, 0xff090a0d, words);
      d->AddText(ImGui::GetFont(), 23.6f, {x, y}, 0xffffffff, words);
    }
  }
  if (controls && show_panels) {
    ImGui::SetNextWindowPos({12, display.y - 12}, ImGuiCond_Always, {0, 1});
    ImGui::SetNextWindowSize({display.x - 24, bar_height});
    std::string title = "播放控制 - " + request.song.title + "###Transport";
    ImGui::Begin(title.c_str(), &controls,
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button(audio->Paused() ? "继续" : "暂停"))
      Pause(!audio->Paused());
    ImGui::SetItemTooltip("空格或 Enter 切换播放状态");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s / %s", Timestamp(t).c_str(), Timestamp(Duration()).c_str());
    ImGui::SameLine();
    float seek = float(t);
    const char* checks[]{"全景 C", "歌词 L", "诊断 F1", "管线 Ctrl+F4"};
    bool* states[]{&fixed, &lyrics, &debug, &pipeline};
    const char* hide = "隐藏 H";
    const char* back_to_library = "返回 Esc";
    const float end_width = ImGui::CalcTextSize(back_to_library).x +
                            ImGui::CalcTextSize(hide).x +
                            4 * style.FramePadding.x + 2 * style.ItemSpacing.x;
    ImGui::SetNextItemWidth(-end_width);
    bool seeked = ImGui::SliderFloat("##time", &seek, 0, float(Duration()), "",
                                     ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemActivated()) {
      dragging_time = true;
      resume_after_drag = !audio->Paused();
      if (resume_after_drag)
        Pause(true);
    }
    if (seeked)
      this->Seek(seek);
    if (dragging_time && ImGui::IsItemDeactivated()) {
      if (resume_after_drag)
        Pause(false);
      resume_after_drag = dragging_time = false;
    }
    ImGui::SetItemTooltip("%s",
                          debug ? "左右键逐帧，Ctrl 跳转 1 秒，Shift 跳转 5 秒"
                                : "左右键跳转 5 秒");
    ImGui::SameLine();
    if (ImGui::Button(hide))
      controls = false;
    ImGui::SetItemTooltip("按 H 再次显示播放控制");
    ImGui::SameLine();
    if (ImGui::Button(back_to_library))
      leave = true;
    if (ImGui::Button(toon ? "MM  |  F2" : "FT  |  F2", {105, 0}))
      SwitchStyle();
    ImGui::SetItemTooltip("切换 Mega Mix / Future Tone，保持当前时间");
    ImGui::SameLine();
    ImGui::BeginDisabled(!actors);
    CastButtons(*this, "Live 角色 F3");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("ImGui F7"))
      SwitchPanels();
    ImGui::SetItemTooltip(
        "隐藏播放面板，再按 F7 恢复。隐藏时仍可用 F12 和 Ctrl+F12");
    ImGui::SameLine();
    if (ImGui::Button("全屏 F11"))
      renderer.ToggleFullscreen();
    for (int i = 0; i < IM_ARRAYSIZE(checks); ++i) {
      if (i || !two_rows)
        ImGui::SameLine();
      ImGui::Checkbox(checks[i], states[i]);
    }
    ImGui::End();
  }
  // 触屏默认隐藏播放栏。暂停后提供无需键盘的调试入口，关闭窗口后仍可再次打开。
  if (opts.touch_scale > 0 && audio->Paused() && !opts.check &&
      (!show_panels || (!controls && !debug))) {
    const float pad = ImGui::GetFontSize() * .6f;
    ImGui::SetNextWindowPos({display.x - pad, display.y - pad},
                            ImGuiCond_Always, {1, 1});
    ImGui::Begin("###TouchDebug", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    if (ImGui::Button("调试"))
      debug = show_panels = true;
    ImGui::End();
  }
  if (!ImGui::GetIO().WantCaptureMouse && ImGui::IsMouseClicked(0))
    Pause(!audio->Paused());
}

void Show::DrawRhythmUi(Renderer& r, const Scores& scores, double t) {
  const auto display = ImGui::GetIO().DisplaySize;
  // 离线抽帧冻结设备时钟，但不能把暂停工具栏盖在生命条和音符上。
  const bool paused =
      audio->Paused() &&
      (!opts.check || opts.action == "--check-controls" ||
       opts.action == "--check-flow" || opts.action == "--check-live");
  const int command = hud->Draw(
      *game, t, Lanes(down), level, toon, paused, finished, new_best,
      pause_choice, offset, lyrics, scores.error, captions.get(), &lyric_clock);
  hud->Submit(r);
  // 以当前奖励页实际合成的帧驱动声音，暂停在等级边界时不继续播放增长音。
  if (finished && hit)
    hit->UpdateRank(hud->RankGrowing(), hud->RankEffectFrame());
  Action(command);
  if (!finished && paused && !command && actors) {
    ImGui::SetNextWindowPos({display.x * .5f, 8}, ImGuiCond_Always, {.5f, 0});
    ImGui::Begin("###LivePauseTools", nullptr,
                 ImGuiWindowFlags_NoDecoration |
                     ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
    if (ImGui::Button(toon ? "MM  |  F2" : "FT  |  F2"))
      SwitchStyle();
    ImGui::SameLine();
    CastButtons(*this, "角色 F3");
    // 演奏暂停工具栏沿用 ROM 菜单，不再提供切换到自绘 ImGui HUD 的入口。
    // F7 仍可用于统一的面板可见性处理，但不会改变演奏图层。
    ImGui::End();
  }
}

void Show::DrawOverlay(Renderer& r, double t) {
  const auto display = ImGui::GetIO().DisplaySize;
  if (ImGui::GetTime() < notice_until && !opts.check) {
    auto list = ImGui::GetForegroundDrawList();
    auto text = ImGui::CalcTextSize(notice.c_str());
    // 放大镜默认位于右上角。短提示移到上方中间，避免盖住标题、读回坐标和关闭按钮。
    const float x = playback.magnifier ? (display.x - text.x) * .5f
                                       : display.x - text.x - 28;
    const float y = game && audio->Paused() ? 64.f : 22.f;
    list->AddRectFilled({x - 12, y - 7}, {x + text.x + 12, y + text.y + 7},
                        IM_COL32(13, 24, 34, 223), 6.f);
    list->AddText({x, y}, IM_COL32(146, 237, 220, 255), notice.c_str());
  }
  playback.Collect(t, r);
  if (show_panels && debug)
    Diagnostics(t, r);
  // 只显示按 F12 明确唤起的工具，保持 F7 隐藏的播放栏和调试页不可见。
  playback.Screen(t, actors.get(), r, show_panels);
  if (show_panels && pipeline)
    r.PipelineUi(pipeline);
  if (!game)
    playback.Dashboard();
}

}  // namespace anydiva::player
