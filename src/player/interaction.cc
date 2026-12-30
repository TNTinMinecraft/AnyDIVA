#include <algorithm>

#include "actors/assets.h"
#include "app/input.h"
#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "media/hitsound.h"
#include "pipeline/pipeline.h"
#include "player/show.h"

namespace anydiva::player {

namespace {
// 与图形设置页的选项顺序相同。该提示回显用户请求值，实际内部尺寸见渲染页。
std::string QualityNotice(const PipelineSettings& settings) {
  constexpr const char* scales[]{"1x", "1.5x", "2x"};
  constexpr const char* filters[]{"MLAA", "FXAA", "关闭"};
  return std::string("F5  超采样 ") + scales[std::clamp(settings.scale, 0, 2)] +
         "    F6  抗锯齿 " + filters[std::clamp(settings.aa, 0, 2)];
}

// F10 复位调试开关和单场断点，保留渲染分辨率等画质选项。
void ResetTools(Show& show, Renderer& renderer) {
  auto& state = show.playback;
  const int tab = state.tab, dock = state.dock;
  state = PlaybackDebug{};
  state.tab = tab;
  state.dock = dock;
  state.navigation.Collect(show.timeline, show.Duration());
  state.navigation.Reset(show.audio->Time());
  auto& settings = renderer.Graphics().Settings();
  const int scale = settings.scale, aa = settings.aa;
  const auto quality = settings.quality;
  settings = PipelineSettings{};
  settings.quality = quality;
  settings.scale = scale;
  settings.aa = aa;
  show.pipeline = false;
  show.last_frame = -1e10;
  show.Announce("已恢复图层并关闭调试叠加");
}
}  // namespace

int Lanes(unsigned pressed) {
  int mask = 0;
  for (int i = 0; i < 16; ++i)
    if (pressed & (1u << i))
      mask |= 1 << (i < 12 ? i % 6 : 4 + (i & 1));
  return mask;
}

InputContext LiveContext(const Show* show, const Library& library) {
  if (library.Casting() || (show && show->live.Pending()))
    return InputContext::kCast;
  if (!show)
    return InputContext::kMenu;
  if (show->finished)
    return InputContext::kResult;
  if (!show->game)
    return InputContext::kMovie;
  return show->audio->Paused() ? InputContext::kPaused : InputContext::kPlaying;
}

void Show::SwitchStyle() {
  toon = !toon;
  request.toon = toon;
  last_frame = -1e10;
  Announce(toon ? "Mega Mix  /  MM" : "Future Tone  /  FT");
}

void Show::SwitchPanels() {
  if (game) {
    // 演奏界面使用 ROM 的 gam_cmn 图层。ImGui 备用 HUD 仅供离线测试/API
    // 显式选择，不能再由正常演出中的 F7 或手柄入口切换出来。
    hud->use_rom = true;
    Announce("演奏界面使用 ROM 资源");
  } else {
    if (dragging_time && resume_after_drag)
      Pause(false);
    dragging_time = resume_after_drag = false;
    show_panels = !show_panels;
    if (show_panels)
      controls = true;
    else
      playback.HideTools();
    Announce(show_panels ? "ImGui 播放面板" : "F7 显示 ImGui");
  }
}

void Show::Event(const SDL_KeyboardEvent& e, Renderer& renderer) {
  bool press = e.type == SDL_KEYDOWN;
  auto key = e.keysym.sym;
  if (press && !(key >= SDLK_F1 && key <= SDLK_F12) &&
      ImGui::GetIO().WantTextInput)
    return;
  if (press && !e.repeat) {
    if (key == SDLK_F1) {
      // Ctrl+F1 直达叠加页，即使窗口已打开也不会把它关闭。
      const bool overlay_page = (e.keysym.mod & KMOD_CTRL) != 0;
      debug = overlay_page || !show_panels || !debug;
      if (overlay_page)
        playback.tab = 8;
      show_panels = true;
      return;
    }
    if (key == SDLK_F2) {
      SwitchStyle();
      return;
    }
    if (key == SDLK_F7) {
      SwitchPanels();
      return;
    }
    if (key == SDLK_F4 && (e.keysym.mod & KMOD_CTRL)) {
      pipeline = !show_panels || !pipeline;
      show_panels = true;
      return;
    }
    if ((key == SDLK_F4 || key == SDLK_TAB) && debug && show_panels) {
      playback.tab =
          (playback.tab + ((e.keysym.mod & KMOD_SHIFT) ? 13 : 1)) % 14;
      return;
    }
    if (key == SDLK_F6 && (e.keysym.mod & KMOD_SHIFT)) {
      renderer.CycleMsaa();
      const int samples = renderer.CurrentMsaa();
      Announce(samples ? "MSAA " + std::to_string(samples) + "x" : "MSAA 关闭");
      return;
    }
    if (key == SDLK_F5 || key == SDLK_F6) {
      auto& quality = renderer.Graphics().Settings();
      int& choice = key == SDLK_F5 ? quality.scale : quality.aa;
      choice = (choice + 1) % 3;
      Announce(QualityNotice(quality));
      return;
    }
    if (key == SDLK_F9) {
      playback.dock = (playback.dock + 1) % 3;
      return;
    }
    if (key == SDLK_F10) {
      ResetTools(*this, renderer);
      return;
    }
    if (key == SDLK_F12) {
      playback.ToggleTool((e.keysym.mod & KMOD_CTRL) != 0, show_panels);
      return;
    }
    // 数字键仅在图层页生效，避免查看其它分页时无提示地隐藏演员或舞台。
    if (debug && show_panels && playback.tab == 4 && key >= SDLK_0 &&
        key <= SDLK_9) {
      playback.Layers(renderer, key == SDLK_0 ? 9 : int(key - SDLK_1), toon);
      return;
    }
    if (finished) {
      if (hud)
        Action(hud->ResultKey(key));
      return;
    }
    if (game && audio->Paused() && hud->PauseKey(key, offset, lyrics))
      return;
    if (key == SDLK_SPACE) {
      Pause(!audio->Paused());
      return;
    }
    if (key == SDLK_ESCAPE) {
      if (game)
        Pause(!audio->Paused());
      else
        leave = true;
      return;
    }
    if (game && audio->Paused()) {
      if (key == SDLK_UP || key == SDLK_DOWN)
        pause_choice = (pause_choice + (key == SDLK_DOWN ? 1 : 4)) % 5;
      if (key == SDLK_r)
        Retry();
      else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
        Action(hud->Activate(pause_choice));
      }
      return;
    }
    if (!game) {
      if (key == SDLK_c)
        fixed = !fixed;
      if (key == SDLK_l)
        lyrics = !lyrics;
      if (key == SDLK_h) {
        if (dragging_time && resume_after_drag)
          Pause(false);
        dragging_time = resume_after_drag = false;
        controls = !show_panels || !controls;
        show_panels = true;
      }
      if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
        Pause(!audio->Paused());
    }
  }
  if (!game && press)
    Navigate(key, e.keysym.mod);
}

// 设备层已经按原版映射合并了边沿。方向共用同一个来源时，必须同时保留在各路 HOLD 中。
void Show::QueueRhythm(const RhythmInput& input) {
  if (!game || finished || audio->Paused())
    return;
  down = input.down;
  frame_input.pressed = Lanes(input.pressed);
  frame_input.held = Lanes(input.down);
  frame_input.pressed_keys = input.pressed;
  frame_input.source_keys = input.down;
  for (int i = 0; i < 2; ++i)
    frame_input.slide_down[i] = input.slots & InputMapping::Sources(4 + i);
  for (int i = 0; i < 4; ++i) {
    const auto sources = InputMapping::Sources(i);
    frame_input.fresh[i] = input.fresh & sources;
    frame_input.down[i] = input.slots & sources;
  }
}

// 暂停时丢弃时钟基点，恢复首帧不会把菜单停留时间补进 HOLD。
// 消耗边沿后保留持键，避免没有新事件时重复加分或中止连滑。
void Show::AdvanceRhythm(double time) {
  const float dt =
      static_cast<float>(std::max(0., time - rhythm_clock.value_or(time)));
  rhythm_clock = time;
  if (hud->timing_adjusted) {
    game->FreezeScore();
    hud->timing_adjusted = false;
  }
  game->assist = hud->assist;
  frame_input.pv_end =
      timeline.end_time > 0. && time >= timeline.end_time - .00001;
  game->AdvanceFrame(time, dt, frame_input,
                     ClampTimingMs(offset) + ClampTimingMs(hud->song_offset));
  frame_input.pressed = frame_input.pressed_keys = 0;
  frame_input.fresh = {};
  // 24A340 同时更新人声通道和后续口型。未分配目标、无判定或保护中的漏键
  // 不派发指令，不能因队列前进而再次套用上一组的显示判定。
  if (auto singing = game->VocalCommand(); singing && audio->HasBacking()) {
    audio->SetSinging(*singing);
    if (actors)
      actors->SetSinging(time, *singing);
  }
  if (!hit || !hud->hit_sounds)
    return;
  for (auto cue : game->Cues()) {
    switch (cue) {
      case RhythmCue::kButton:
        hit->Tap(HitCue::kButton);
        break;
      case RhythmCue::kSlide:
        hit->Tap(HitCue::kSlide);
        break;
      case RhythmCue::kChainFirst:
        hit->Tap(HitCue::kChainFirst);
        break;
      case RhythmCue::kChainSub:
        hit->Tap(HitCue::kChainSub);
        break;
      case RhythmCue::kChainSuccess:
        hit->Tap(HitCue::kChainSuccess);
        break;
      case RhythmCue::kChainFailure:
        hit->Tap(HitCue::kChainFailure);
        break;
    }
  }
}

void Show::Navigate(SDL_Keycode key, Uint16 modifiers) {
  const bool inspecting = debug && show_panels;
  const double t = audio->Time();
  double target = -1;
  if (key == SDLK_LEFT || key == SDLK_RIGHT) {
    const int direction = key == SDLK_RIGHT ? 1 : -1;
    if (inspecting && !(modifiers & (KMOD_SHIFT | KMOD_CTRL)))
      target = playback.navigation.StepFrame(t, direction);
    else {
      const double step = inspecting && !(modifiers & KMOD_SHIFT) ? 1.0 : 5.0;
      target = std::max(0., t + direction * step);
    }
  } else if (inspecting && (key == SDLK_UP || key == SDLK_DOWN)) {
    target = playback.navigation.Neighbor(t, key == SDLK_DOWN,
                                          DebugTimeline::kCamera);
  } else if (inspecting && (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN)) {
    target = playback.navigation.Neighbor(t, key == SDLK_PAGEDOWN,
                                          DebugTimeline::kField);
  }
  if (target < 0)
    return;
  if (inspecting)
    Pause(true);
  Seek(target);
}

void Show::LiveEvent(const SDL_KeyboardEvent& e, Renderer& renderer,
                     Library& library) {
  const bool press = e.type == SDL_KEYDOWN;
  const auto key = e.keysym.sym;
  // 同一批 SDL 事件里的后续按键不能越过重试请求再次启动时钟。
  if (restart_pending)
    return;
  if (finished && !game) {
    if (press && !e.repeat && !leave)
      MovieResultKey(key);
    return;
  }
  if (press && e.repeat &&
      (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE ||
       key == SDLK_SPACE || (key >= SDLK_F1 && key <= SDLK_F12)))
    return;
  if (!live.HandleKey(e, library))
    Event(e, renderer);
}

}  // namespace anydiva::player
