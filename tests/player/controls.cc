#include <cfloat>
#include <cmath>
#include <iostream>
#include <memory>
#include <utility>

#include <imgui_impl_sdl2.h>
#include <imgui_internal.h>

#include "app/input.h"
#include "app/preferences.h"
#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "menu/library.h"
#include "menu/settings_layout.h"
#include "pipeline/pipeline.h"
#include "player/capture.h"
#include "player/checks.h"
#include "player/show.h"
#include "player/show_load.h"

namespace anydiva::player {
namespace {
// 独立曲库与内存偏好走正式 SDL 按键、ImGui 绘制和确认路径。不会创建配置文件，
// 也不会把测试中的语言、DLC 与选曲状态带入后续演出。
void CheckResourceKeys(const Rom& rom, const Options& source,
                       Renderer& renderer, Scores& scores) {
  Options options = source;
  options.mode = Mode::kLibrary;
  options.menu = "imgui";
  options.menu_language = "ja";
  options.assets.language = "base";
  options.assets.dlc = true;
  options.prefs = std::make_shared<Preferences>();
  auto& prefs = *options.prefs;
  prefs.system.auto_save = false;
  prefs.auto_preview = false;
  const auto mounted = rom.mount ? rom.mount->DlcCount() : 0;
  const auto songs = rom.songs.size();
  Library panel(rom, options, scores);
  int saves = 0;
  panel.SetSaveHandler([&] {
    panel.StorePreferences();
    ++saves;
    return true;
  });
  const auto draw = [&](const std::string& capture = {}) {
    if (!renderer.begin())
      throw std::runtime_error("No archive settings frame");
    panel.Draw(renderer);
    renderer.end(capture);
    if (!panel.error.empty())
      throw std::runtime_error(panel.error);
  };
  // 进入后同帧连续调整两行并确认。第二轮使用菜单手柄 Start 的映射值。
  const auto change = [&](SDL_Keycode open, SDL_Keycode step) {
    draw();
    panel.Key(open, false);
    draw();
    for (int i = 0; i < menu_settings::kLanguage; ++i)
      panel.Key(SDLK_DOWN, false);
    panel.Key(step, false);
    panel.Key(SDLK_DOWN, false);
    panel.Key(step, false);
    if (open == SDLK_o) {
      // 首轮记录实际的待提交设置。第二轮仍在切换当帧确认，覆盖连按路径。
      draw();
      draw(ShowLoad::PathText(source.output / "archive-settings"));
    }
    panel.Key(SDLK_RETURN, false);
    draw();
  };
  for (auto open : {SDLK_o, SDLK_SPACE}) {
    change(open, SDLK_RIGHT);
    auto request = panel.TakeAssetReload();
    if (!request || request->menu_language != "cn" || request->dlc ||
        !request->dlc_changed || panel.TakeAssetReload())
      throw std::runtime_error("Missing or repeated language/DLC request");
    panel.Key(SDLK_ESCAPE, false);
    if (!panel.AssetReloadCancelled())
      throw std::runtime_error("Cannot cancel resource reload");
    panel.RejectAssetReload();
    if (saves || !prefs.dlc_enabled || prefs.menu_language != "ja" ||
        panel.AssetReloadCancelled() || rom.songs.size() != songs ||
        (rom.mount && rom.mount->DlcCount() != mounted))
      throw std::runtime_error("Draft changed active resources");
  }
}
}  // namespace

void TestControls(const Rom& rom, const Options& opts, Renderer& renderer,
                  Library& library, Scores& scores) {
  CheckResourceKeys(rom, opts, renderer, scores);
  auto require = [](bool ok, const char* why) {
    if (!ok)
      throw std::runtime_error(why);
  };
  auto menu = [&] {
    require(renderer.begin(), "No menu frame");
    library.Draw(renderer);
    renderer.end();
    require(library.error.empty(), library.error.c_str());
  };
  const int id = opts.pv ? opts.pv : rom.songs.front().id;
  menu();
  library.Key(SDLK_F5, false);
  menu();
  require(library.GalleryOpen(), "Open gallery");
  library.Key(SDLK_RETURN, false);
  menu();
  require(library.GalleryPlaying(), "Play trailer");
  library.Key(SDLK_SPACE, false);
  menu();
  require(library.GalleryPaused(), "Pause trailer");
  library.Key(SDLK_RIGHT, false);
  menu();
  library.Key(SDLK_ESCAPE, false);
  menu();
  require(!library.GalleryPlaying() && library.GalleryOpen(),
          "Return from trailer");
  for (auto page : {SDLK_2, SDLK_3, SDLK_5, SDLK_6, SDLK_4}) {
    library.Key(page, false);
    menu();
    if (page == SDLK_5 || page == SDLK_6) {
      require(library.GalleryPlaying(), "Start gallery roll");
      library.Key(SDLK_ESCAPE, false);
      menu();
    }
  }
  library.Key(SDLK_ESCAPE, false);
  menu();
  require(!library.GalleryOpen(), "Close gallery");
  library.Key(SDLK_o, false);
  menu();
  const auto old_quality = renderer.Graphics().Settings();
  for (int i = 1; i <= 3; ++i) {
    library.Key(SDLK_F5, false);
    library.Key(SDLK_F6, false);
    menu();
    const auto& current = renderer.Graphics().Settings();
    require(current.aa == (old_quality.aa + i) % 3 &&
                current.scale == (old_quality.scale + i) % 3,
            "Menu quality switch");
  }
  // 同帧连续改变三行并立即关闭，先前的按键应全部写入下一次演出请求。
  auto change_display = [&](SDL_Keycode direction) {
    library.Key(SDLK_PAGEDOWN, false);
    for (int i = 0; i < 3; ++i)
      library.Key(SDLK_DOWN, false);
    for (int i = 0; i < 3; ++i) {
      library.Key(direction, false);
      if (i < 2)
        library.Key(SDLK_DOWN, false);
    }
    library.Key(SDLK_RETURN, false);
    menu();
  };
  // 新配置保持原画面亮度。右键只增加 5 个百分点，左键应恢复原值。
  constexpr float kOriginalDim = RhythmDisplay{}.dim;
  change_display(SDLK_RIGHT);
  library.Key(SDLK_v, false);
  auto changed_display = library.Take();
  require(changed_display && !changed_display->rhythm_display.lyrics &&
              !changed_display->rhythm_display.hit_sounds &&
              std::abs(changed_display->rhythm_display.dim -
                       (kOriginalDim + .05f)) < .0001f,
          "Rhythm settings were lost on close");
  library.ResumeMenu();
  menu();
  library.Key(SDLK_o, false);
  menu();
  change_display(SDLK_LEFT);
  library.Key(SDLK_p, false);
  menu();
  library.Key(SDLK_p, false);
  library.Key(SDLK_a, false);
  library.Next();
  auto request = library.Take();
  require(request && request->playlist && request->song.id == id,
          "Playlist did not preserve selection");
  require(request->rhythm_display.lyrics &&
              request->rhythm_display.hit_sounds &&
              request->rhythm_display.dim == kOriginalDim &&
              std::abs(changed_display->rhythm_display.dim -
                       (kOriginalDim + .05f)) < .0001f &&
              !changed_display->rhythm_display.lyrics,
          "Rhythm settings did not restore independently of prior request");
  auto key = [&](Show& show, SDL_Keycode code, bool release = false) {
    SDL_KeyboardEvent e{};
    e.type = release ? SDL_KEYUP : SDL_KEYDOWN;
    e.keysym.sym = code;
    e.timestamp = SDL_GetTicks();
    show.LiveEvent(e, renderer, library);
  };
  {
    Options movie = opts;
    Show show(std::move(*request), rom, movie, library.offset);
    key(show, SDLK_SPACE);
    require(!show.audio->Paused(), "MV resume");
    key(show, SDLK_SPACE);
    require(show.audio->Paused(), "MV pause");
    key(show, SDLK_RIGHT);
    require(show.audio->Time() >= 5, "MV seek");
    key(show, SDLK_c);
    key(show, SDLK_l);
    key(show, SDLK_h);
    require(show.fixed && !show.lyrics && show.controls == opts.clean,
            "MV toggles");
    key(show, SDLK_F1);
    key(show, SDLK_F4);
    require(show.playback.tab == (opts.debug_tab + 1) % 14, "F4 debug page");
    // 从非整帧发起定位，验证快捷键与定位面板共用 60 Hz 网格，不累积小数偏差。
    const double previous = show.audio->Time();
    show.Seek(3.004);
    key(show, SDLK_RIGHT);
    require(std::abs(show.audio->Time() - 181. / 60.) < .0001,
            "Debug frame grid");
    key(show, SDLK_LEFT);
    require(std::abs(show.audio->Time() - 3.) < .0001, "Debug frame rollback");
    for (auto [kind, button] :
         {std::pair{DebugTimeline::kCamera, SDLK_DOWN},
          std::pair{DebugTimeline::kField, SDLK_PAGEDOWN}}) {
      const double expected =
          show.playback.navigation.Neighbor(show.audio->Time(), true, kind);
      if (expected < 0)
        continue;
      key(show, button);
      require(show.audio->Paused() &&
                  std::abs(show.audio->Time() - expected) < .0001,
              "Debug next cue");
    }
    show.Seek(previous);
    SDL_KeyboardEvent pipeline_key{};
    pipeline_key.type = SDL_KEYDOWN;
    pipeline_key.keysym.sym = SDLK_F4;
    pipeline_key.keysym.mod = KMOD_CTRL;
    show.LiveEvent(pipeline_key, renderer, library);
    require(show.pipeline != opts.pipeline, "Pipeline window toggle");
    require(renderer.begin(), "No movie frame");
    show.Draw(renderer, scores, show.audio->Time());
    renderer.end();
    if (show.actors) {
      // Rebind the same paused pose after rebuilding multisampled targets.
      // Exercise both shading paths without re-uploading the skinned vertices.
      const bool style = show.toon;
      for (int i = 0; i < 3; ++i) {
        renderer.CycleMsaa();
        if (i != 1)
          key(show, SDLK_F2);
        require(renderer.begin(), "No frame after MSAA change");
        show.Draw(renderer, scores, show.audio->Time());
        renderer.end();
      }
      require(show.toon == style, "Shading mode toggle");
      show.live.Open(library, false);
      require(library.Casting(), "Open Live cast");
      require(renderer.begin(), "No cast frame");
      show.live.Draw(library, rom);
      renderer.end();
      library.Key(SDLK_ESCAPE, false);
      require(renderer.begin(), "No cancel frame");
      show.live.Draw(library, rom);
      renderer.end();
      require(!library.Casting(), "Close Live cast");
    }
    // 在暂停的 MV 上模拟无播放栏的手机。触摸调试按钮不能同时触发画面继续播放。
    movie.touch_scale = 2.f;
    movie.check = false;
    show.debug = show.controls = show.pipeline = false;
    show.Pause(true);
    FrameCapture capture(movie);
    auto frame = [&] {
      require(renderer.begin(), "No touch MV frame");
      const double time = show.audio->Time();
      show.Draw(renderer, scores, time);
      capture.Submit(renderer, &show, id, time);
    };
    auto& io = ImGui::GetIO();
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    frame();
    frame();
    auto* entry = ImGui::FindWindowByName("###TouchDebug");
    require(entry && entry->Active, "Missing touch debug button");
    const auto point = entry->Rect().GetCenter();
    io.AddMousePosEvent(point.x, point.y);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    require(show.debug && show.show_panels && show.audio->Paused(),
            "Touch debug gesture missed or resumed playback");
    io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    show.playback.show_dashboard = true;
    show.playback.record = show.debug = false;
    show.Pause(false);
    frame();
    auto& rate = show.playback.frame_rate;
    require(rate.Fps() == 0, "Paused time counted as an MV frame");
    frame();
    const float fps = rate.Fps();
    require(fps > 0, "No live FPS without CSV recording");
    capture.BreakInterval();
    frame();
    show.Pause(true);
    frame();
    require(rate.Fps() == fps, "Lost drawable or pause changed FPS");
    show.ResetRound();
    require(show.playback.show_dashboard && rate.Fps() == 0,
            "MV restart must keep the dashboard and clear old samples");
    movie.check = opts.check;
    key(show, SDLK_ESCAPE);
    require(show.leave, "Exit MV");
  }
  menu();
  library.Key(SDLK_t, false);
  request = library.Take();
  require(request && request->mode == Mode::kPractice && request->song.id == id,
          "Practice launch");
  auto playback =
      std::make_unique<Show>(std::move(*request), rom, opts, library.offset);
  auto& play = *playback;
  play.Pause(false);
  // 走正式 SDL 映射和帧采样，确认松手不会遗留在下一组，也不会在事件分发中提前判定。
  Input controls;
  auto sample = [&](SDL_Keycode code, bool pressed) {
    SDL_Event event{};
    event.type = pressed ? SDL_KEYDOWN : SDL_KEYUP;
    event.key.keysym.sym = code;
    event.key.state = pressed ? SDL_PRESSED : SDL_RELEASED;
    for (const auto& e : controls.Process(event, InputContext::kPlaying))
      play.LiveEvent(e, renderer, library);
    play.QueueRhythm(controls.TakeRhythmInput());
  };
  for (int i = 0; i < 16; ++i) {
    sample(kLaneKeys[i], true);
    require(Lanes(play.down) == Lanes(1u << i), "Lane key down");
    sample(kLaneKeys[i], false);
    require(!play.down, "Lane key up");
  }
  require(play.game->history.empty(), "Per-event judgement");
  // 在目标抵达的首个采样轮送出整组。时钟跳转时直接晚派发，剩余时间由队列下限保护。
  const auto& first = play.game->chart.groups.front();
  play.audio->Seek(first.hit + .02);
  for (int i = 0; i < 6; ++i) {
    if (!(first.Mask() & (1 << i)))
      continue;
    SDL_Event e{};
    e.type = SDL_KEYDOWN;
    e.key.keysym.sym = kLaneKeys[i];
    e.key.state = SDL_PRESSED;
    controls.Process(e, InputContext::kPlaying);
  }
  play.QueueRhythm(controls.TakeRhythmInput());
  play.Tick(scores);
  require(play.game->next == 1 && play.game->counts[0] == 1 &&
              play.game->history.size() == 1,
          "No real-time first chord");
  key(play, SDLK_ESCAPE);
  require(play.audio->Paused() && !play.leave, "Pause practice");
  require(renderer.begin(), "No pause frame");
  play.Draw(renderer, scores, 0);
  renderer.end();
  key(play, SDLK_r);
  key(play, SDLK_SPACE);
  TestRestart(playback, renderer, &library);
  require(!play.audio->Paused() &&
              std::abs(play.audio->Time() + play.game->chart.music_start) < .1,
          "Retry did not return to DSC zero");
  // 重试后改用 SDL 手柄。按整个判定组采样，确认虚拟键能进入真实谱面和暂停菜单。
  std::vector<SDL_KeyboardEvent> ignored;
  controls.ReleaseAll(ignored);
  auto pad = [&](SDL_GameControllerButton button, bool pressed) {
    SDL_Event event{};
    event.type = pressed ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
    event.cbutton.which = 42;
    event.cbutton.timestamp = SDL_GetTicks();
    event.cbutton.button = button;
    event.cbutton.state = pressed ? SDL_PRESSED : SDL_RELEASED;
    for (auto& e : controls.Process(event, LiveContext(&play, library)))
      play.LiveEvent(e, renderer, library);
  };
  constexpr SDL_GameControllerButton buttons[]{
      SDL_CONTROLLER_BUTTON_Y,
      SDL_CONTROLLER_BUTTON_B,
      SDL_CONTROLLER_BUTTON_A,
      SDL_CONTROLLER_BUTTON_X,
      SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
      SDL_CONTROLLER_BUTTON_RIGHTSHOULDER};
  const auto& group = play.game->chart.groups.front();
  play.audio->Seek(group.hit + .02);
  for (int i = 0; i < 6; ++i)
    if (group.Mask() & (1 << i))
      pad(buttons[i], true);
  play.QueueRhythm(controls.TakeRhythmInput());
  play.Tick(scores);
  require(play.game->next == 1 && play.game->counts[0] == 1,
          "Controller did not hit the first practice chord");
  pad(SDL_CONTROLLER_BUTTON_START, true);
  pad(SDL_CONTROLLER_BUTTON_START, false);
  require(play.audio->Paused(), "Controller pause");
  for (auto button : buttons)
    pad(button, false);
  require(!controls.TakeRhythmInput().down, "Stuck controller after pause");
  pad(SDL_CONTROLLER_BUTTON_START, true);
  pad(SDL_CONTROLLER_BUTTON_START, false);
  require(!play.audio->Paused(), "Controller resume");
  std::cout << "SDL controller practice chord, pause and resume passed\n";
  play.audio->Seek(play.audio->Duration());
  play.Tick(scores);
  require(play.finished && !play.new_best,
          "Practice should finish without saving");
  require(renderer.begin(), "No result frame");
  play.Draw(renderer, scores, play.audio->Time());
  renderer.end();
  key(play, SDLK_ESCAPE);
  require(play.leave, "Leave result");
  renderer.VerifyCaptures(1);
  std::cout << "Controls passed on " << renderer.Backend() << '\n';
}

}  // namespace anydiva::player
