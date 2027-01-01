#include <cmath>
#include <iostream>
#include <utility>

#include <imgui_impl_sdl2.h>

#include "actors/props.h"
#include "app/input.h"
#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "pipeline/pipeline.h"
#include "player/checks.h"
#include "player/show.h"
#include "player/show_load.h"

namespace anydiva::player {

namespace {
// PV268 在整个片段用原始 VP9 作为三维背景。复用实机非阻塞路径检查第一张已提交画面，
// 再同步取一次同一时刻，确认显示的确实是目标帧。拖动中只要求保留可见背景。
void CheckMovieSeek(const Song& song, const Rom& rom, const Options& opts,
                    Renderer& renderer, Scores& scores) {
  Options live = opts;
  live.check = false;
  live.muted = live.clean = true;
  live.action.clear();
  Request req{
      song.ForChart(*song.Choose()), Mode::kMovie, "", 0, false, false, 1};
  req.start = 9.7;
  Show show(std::move(req), rom, live, 0);
  const auto present = [&] {
    const double at = show.audio->Time();
    if (!renderer.begin())
      throw std::runtime_error("PV268 frame unavailable");
    show.Draw(renderer, scores, at);
    renderer.end();
    if (!show.movie || show.movie_layer != VideoLayer::kBack ||
        show.uploaded < 0)
      throw std::runtime_error("PV268 background missing at " +
                               std::to_string(at));
    if (show.dragging_time)
      return;
    const auto [time, display] = show.timeline.MovieAt(at);
    if (!display ||
        !show.movie->Sample(time, true, show.timeline.MovieCutDelay(at)) ||
        show.uploaded != show.movie->frame)
      throw std::runtime_error("PV268 stale video frame at " +
                               std::to_string(at));
  };
  present();
  // 主动落到分数帧，验证 GPU 上的背景与新镜头在同一拍才切换。
  show.Seek(35.642);
  present();
  if (show.uploaded != 2135)
    throw std::runtime_error("Background advanced before the DSC cut");
  show.Seek(35.650);
  present();
  if (show.uploaded != 2136)
    throw std::runtime_error("Background missed the DSC cut");
  show.Seek(9.9);
  present();
  show.dragging_time = true;
  show.Seek(90.);
  present();
  show.dragging_time = false;
  present();
  show.Seek(9.7);
  present();
  std::cout << "PV268 FT background at entry, seek, scrub and return passed\n";
}

// 实机检查窗口固定为 1280×720。按按钮中心依次悬停、按下、释放，让 ImGui 自行命中实际控件。
// 测试不访问操作系统的光标，不直接写入编辑器草稿，也不调用内部应用函数。
void CheckPointer(Show& show, Library& library, const auto& frame,
                  const auto& wait_for_model) {
  auto& io = ImGui::GetIO();
  if (io.DisplaySize.x != 1280 || io.DisplaySize.y != 720)
    throw std::runtime_error("Live pointer test requires 1280x720");
  const auto click = [&](float x, float y) {
    io.AddMousePosEvent(x, y);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    frame();
  };
  const auto original = show.request.cast;
  const auto* geometry = show.geometry.get();
  const auto* actor = show.actors.get();
  const bool original_style = show.toon;
  const double time = show.audio->Time();
  // 控制栏按当前字体排版。固定的 Windows 横坐标在 macOS 上会落入按钮间隙。
  const auto& style = ImGui::GetStyle();
  const auto width = [&](const char* label) {
    return ImGui::CalcTextSize(label).x + 2 * style.FramePadding.x;
  };
  const float row = io.DisplaySize.y - 12 - style.WindowPadding.y -
                    ImGui::GetFrameHeight() / 2;
  const float left = 12 + style.WindowPadding.x;
  const float characters = left + 105 + style.ItemSpacing.x;
  const float wardrobe =
      characters + width("Live 角色 F3") + style.ItemSpacing.x;
  const float panels = wardrobe + width("服装 F4") + style.ItemSpacing.x;
  click(left + 105.f / 2, row);
  if (show.toon == original_style)
    throw std::runtime_error("Live pointer: style");
  click(characters + width("Live 角色 F3") / 2, row);
  if (!library.Casting())
    throw std::runtime_error("Live pointer: open editor");
  click(610, 258);  // 角色页第二项，镜音铃。
  click(535, 105);  // 服装页。
  click(610, 258);  // 服装页第二套。
  click(1120, 67);  // 在当前舞台预览。
  wait_for_model();
  if (!show.live.Previewing() || !show.request.cast.starts_with("RIN:") ||
      show.request.cast.starts_with("RIN:001"))
    throw std::runtime_error("Live pointer: preview costume: " +
                             show.request.cast);
  frame();
  click(535, 686);  // 试穿中切回进入编辑器前的风格。
  if (show.toon != original_style)
    throw std::runtime_error("Live pointer: preview style");
  click(733, 686);  // 取消，返回进入编辑器前的阵容与时刻。
  if (library.Casting() || show.live.Previewing() || show.live.Pending() ||
      show.request.cast != original || show.geometry.get() != geometry ||
      show.actors.get() != actor || !show.audio->Paused() ||
      std::abs(show.audio->Time() - time) > .0001)
    throw std::runtime_error("Live pointer: rollback");
  click(wardrobe + width("服装 F4") / 2, row);
  if (!library.Casting())
    throw std::runtime_error("Live pointer: open wardrobe");
  click(1047, 679);  // 编辑器的取消按钮。
  if (library.Casting() || show.request.cast != original)
    throw std::runtime_error("Live pointer: close wardrobe");
  click(panels + width("ImGui F7") / 2, row);  // 恢复时由调用方发送 F7。
  if (show.show_panels)
    throw std::runtime_error("Live pointer: hide toolbar");
  io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
  frame();
  std::cout << "Live mouse controls passed" << std::endl;
}
}  // namespace

// 在同一个窗口验证 MV、练习、主唱变体和多人阵容，期间禁止重启时钟或偷偷重建整场演出。
void TestLive(const Rom& rom, const Options& opts, Renderer& renderer,
              Library& library, Scores& scores, Input& input) {
  auto require = [](bool ok, const std::string& reason) {
    if (!ok)
      throw std::runtime_error("Live: " + reason);
  };
  const auto* song = rom.Find(opts.pv ? opts.pv : 832);
  require(song && song->Choose(), "Live test song unavailable");
  if (song->id == 268 && opts.video)
    CheckMovieSeek(*song, rom, opts, renderer, scores);
  const bool custom_song = song->id != 832;
  size_t shots = 0;
  for (bool practice : {false, true}) {
    Request request{song->ForChart(*song->Choose()),
                    practice ? Mode::kPractice : Mode::kMovie,
                    custom_song ? "" : "MIK:001",
                    0,
                    false,
                    true,
                    1};
    if (practice)
      request.start = 5.;
    Show show(std::move(request), rom, opts, 0);
    if (practice) {
      const auto first = show.game->next;
      const auto& groups = show.game->chart.groups;
      const double start = 5. - show.game->chart.music_start;
      require(show.audio->Time() == start && show.request.start == start &&
                  (!first || groups[first - 1].spawn < start) &&
                  (first == groups.size() || groups[first].spawn >= start),
              "practice opening missed the selected time");
      show.audio->Seek(6.);
      show.ResetRound();
      require(show.audio->Time() == start && show.game->next == first &&
                  show.game->history.empty() && !show.game->score,
              "practice retry lost the selected time");
    }
    show.Seek(custom_song && opts.start > 0 ? opts.start : 5.767);
    const auto* clock = show.audio.get();
    const double at = clock->Time();
    // 所有操作均在原 Show 上推进。更换过程中不允许重启演出或更换时钟。
    auto frame = [&](const std::string& file = std::string{}) {
      require(renderer.begin(), "cannot start frame");
      double t = show.audio->Time();
      show.LiveFrame(renderer, scores, t, library, rom);
      if (!file.empty()) {
        show.ExportFrame(file, t, renderer);
        renderer.Graphics().Log(file);
      }
      renderer.end(file);
      require(show.warning.empty(), show.warning);
      require(!show.leave && show.audio.get() == clock, "show was restarted");
    };
    // 发送完整按下、松开序列，复用玩家键位映射，禁止直接调用控制器内部提交。
    auto press = [&](SDL_Keycode code) {
      for (auto type : {SDL_KEYDOWN, SDL_KEYUP}) {
        SDL_Event e{};
        e.type = type;
        e.key.timestamp = SDL_GetTicks();
        e.key.state = type == SDL_KEYDOWN ? SDL_PRESSED : SDL_RELEASED;
        e.key.keysym.sym = code;
        e.key.keysym.scancode = SDL_GetScancodeFromKey(code);
        ImGui_ImplSDL2_ProcessEvent(&e);
        for (auto& k : input.Process(e, LiveContext(&show, library)))
          show.LiveEvent(k, renderer, library);
      }
      frame();
    };
    // 给 GPU 至少一帧预热，确认缩略图已由主线程上传，再捕获静态画面。
    auto shot = [&](const char* name) {
      frame();
      auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(8);
      while (library.Casting() && !show.live.Previewing() &&
             !library.CastPortraitsReady()) {
        require(std::chrono::steady_clock::now() < deadline,
                "portrait timeout");
        SDL_Delay(2);
        frame();
      }
      frame(ShowLoad::PathText(opts.output / name));
      ++shots;
      require(show.audio->Paused() && std::abs(clock->Time() - at) < .0001,
              "paused clock changed");
      std::cout << name << "  " << (show.toon ? "MM" : "FT") << "  "
                << show.request.cast << "  t=" << at << std::endl;
    };
    auto wait_for_model = [&] {
      auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(40);
      while (show.live.Pending()) {
        require(std::chrono::steady_clock::now() < deadline,
                "replacement timeout");
        SDL_Delay(4);
        frame();
      }
    };
    auto apply = [&] {
      press(SDLK_F3);
      wait_for_model();
      require(!library.Casting(), "editor did not close");
    };
    frame();
    if (custom_song) {
      const auto looks = LoadWardrobe({}, rom.root);
      auto lineup = [&] {
        return ResolveCast(show.request.song, looks, show.request.cast);
      };
      const auto initial = lineup();
      require(!initial.empty(), "supply a PV with a playable 3D cast");
      if (initial.size() == 1) {
        // 尝试临时改换主角，验证只有实际引用了另一组 chreff 资源才需要重建舞台。
        auto* stage = show.stages.get();
        auto* actor = show.actors.get();
        press(SDLK_F7);
        press(SDLK_F2);
        shot("solo-original");
        press(SDLK_F3);
        press(SDLK_RIGHT);
        press(SDLK_RETURN);
        press(SDLK_F7);
        wait_for_model();
        require(show.live.Previewing() && lineup() != initial,
                "solo preview did not replace actor");
        const auto updated = lineup();
        const bool variant = CastEffects(rom, show.request.song, initial) !=
                             CastEffects(rom, show.request.song, updated);
        require((show.stages.get() != stage) == (variant && stage),
                "incorrect stage cache ownership");
        shot("solo-preview");
        press(SDLK_ESCAPE);
        require(show.stages.get() == stage && show.actors.get() == actor &&
                    lineup() == initial,
                "cancel failed to restore original stage and actor");
        shot("solo-rollback");
        press(SDLK_F3);
        press(SDLK_RIGHT);
        press(SDLK_RETURN);
        apply();
        require(lineup() == updated, "accepted solo cast differs from preview");
        shot("solo-applied");
        const auto* retained_stage = show.stages.get();
        press(SDLK_F4);
        press(SDLK_RIGHT);
        press(SDLK_RETURN);
        apply();
        require(show.stages.get() == retained_stage,
                "clothes-only edit replaced stage cache");
        shot("solo-outfit");
        press(SDLK_F3);
        press(SDLK_DELETE);
        apply();
        require(lineup() == initial, "solo restoration");
        shot("solo-restored");
        std::cout << "Stage variation " << (variant ? "reloaded" : "reused")
                  << std::endl;
        break;
      }
      auto second = std::next(initial.begin())->first;
      // 用实际换装前后的 ROM 代号推导复用位掩码，避免写死六人曲目的顺序。
      auto check_kept = [&](const SlotNames& a, const SlotNames& b) {
        unsigned expected = 0;
        for (const auto& [slot, name] : a)
          if (name == b.at(slot))
            expected |= 1u << slot;
        require(show.live.Retained().slots == expected,
                "unexpected performer reload");
        if (expected)
          require(show.live.Retained().draws && show.live.Retained().images,
                  "resident GPU data missing");
      };
      press(SDLK_F7);
      shot("group-mm");
      press(SDLK_F2);
      shot("group-ft");
      press(SDLK_F3);
      press(SDLK_TAB);
      shot("group-positions");
      auto original = show.actors.get();
      auto gpu = show.geometry.get();
      auto* original_stage = show.stages.get();
      press(SDLK_RIGHT);
      press(SDLK_RETURN);
      press(SDLK_F7);
      wait_for_model();
      require(show.live.Previewing() && lineup() != initial,
              "missing stage preview");
      check_kept(initial, lineup());
      shot("group-preview");
      press(SDLK_F2);
      require(show.toon, "preview style");
      shot("group-preview-mm");
      press(SDLK_F2);
      press(SDLK_ESCAPE);
      require(!library.Casting() && !show.live.Previewing() &&
                  lineup() == initial && show.actors.get() == original &&
                  show.geometry.get() == gpu &&
                  show.stages.get() == original_stage,
              "preview cancel lost resources");
      shot("group-rollback");
      press(SDLK_F3);
      press(SDLK_TAB);
      press(SDLK_RIGHT);
      press(SDLK_RETURN);
      apply();
      auto updated = lineup();
      check_kept(initial, updated);
      require(
          updated.at(second).substr(0, 3) != initial.at(second).substr(0, 3) &&
              updated.begin()->second == initial.begin()->second,
          "P2 edit changed the wrong actor");
      shot("group-actor");
      press(SDLK_F4);
      press(SDLK_TAB);
      press(SDLK_RIGHT);
      press(SDLK_RETURN);
      shot("group-wardrobe");
      apply();
      check_kept(updated, lineup());
      require(lineup().at(second) != updated.at(second) &&
                  lineup().begin()->second == initial.begin()->second,
              "P2 wardrobe edit changed the wrong actor");
      shot("group-outfit");
      press(SDLK_F2);
      shot("group-outfit-mm");
      press(SDLK_F2);
      shot("group-outfit-return");
      press(SDLK_F3);
      press(SDLK_DELETE);
      apply();
      require(lineup() == initial, "group restoration");
      shot("group-restored");
      break;
    }
    if (practice) {
      shot("practice-rom");
      press(SDLK_F7);
      // 演奏使用原始 HUD。F7 不得切到已移除的备用界面，F1 复用 MV 调试面板。
      require(show.hud->use_rom, "F7 replaced the ROM HUD");
      press(SDLK_F1);
      require(show.debug && show.show_panels && show.hud->use_rom,
              "practice debug overlay");
      shot("practice-debug");
      press(SDLK_F1);
      require(!show.debug && show.hud->use_rom, "restore practice HUD");
      auto* game = show.game.get();
      press(SDLK_F3);
      require(library.Casting(), "practice editor");
      press(SDLK_RIGHT);
      press(SDLK_RETURN);
      apply();
      require(
          show.game.get() == game && show.request.cast.starts_with("RIN:001"),
          "practice model swap");
      shot("practice-rin");
      continue;
    }
    shot("live-toolbar");
    press(SDLK_F7);
    require(!show.show_panels, "hide ImGui");
    shot("live-mm");
    press(SDLK_F2);
    require(!show.toon, "FT did not activate");
    shot("live-ft");
    press(SDLK_F2);
    require(show.toon, "MM did not activate");
    shot("live-mm-return");
    press(SDLK_F2);
    press(SDLK_F7);
    require(show.show_panels, "restore ImGui");
    auto* original = show.actors.get();
    auto* original_gpu = show.geometry.get();
    // 从实际编辑器发起更换，第一帧结束后立刻取消，确认 GPU 资源尚未转移。
    press(SDLK_F3);
    press(SDLK_RIGHT);
    press(SDLK_RETURN);
    press(SDLK_F3);
    require(show.live.Pending(), "no asynchronous replacement to cancel");
    press(SDLK_ESCAPE);
    wait_for_model();
    require(!library.Casting() && original == show.actors.get() &&
                original_gpu == show.geometry.get() &&
                show.request.cast == "MIK:001" && clock->Paused(),
            "in-flight cancellation");
    press(SDLK_F3);
    require(library.Casting(), "open character grid");
    shot("live-characters");
    press(SDLK_RIGHT);
    press(SDLK_RETURN);
    press(SDLK_F7);
    wait_for_model();
    require(show.live.Previewing() && show.request.cast == "RIN:001",
            "character preview");
    shot("live-preview");
    press(SDLK_F7);
    require(!show.live.Previewing() && library.Casting() &&
                show.actors.get() == original &&
                show.geometry.get() == original_gpu &&
                show.request.cast == "MIK:001",
            "preview back did not restore original");
    press(SDLK_F7);
    wait_for_model();
    require(show.live.Previewing() && show.request.cast == "RIN:001",
            "lost staged selection");
    auto* preview_actor = show.actors.get();
    apply();
    require(show.actors.get() == preview_actor, "preview reloaded on accept");
    require(original != show.actors.get() &&
                show.request.cast.starts_with("RIN:001"),
            "actor not replaced");
    shot("live-rin");
    press(SDLK_F4);
    require(library.Casting(), "open wardrobe");
    shot("live-outfits");
    press(SDLK_RIGHT);
    press(SDLK_RETURN);
    apply();
    auto changed = show.request.cast;
    require(changed.starts_with("RIN:") && !changed.starts_with("RIN:001"),
            "costume not replaced");
    shot("live-changed");
    press(SDLK_F2);
    shot("live-changed-mm");
    press(SDLK_F2);
    shot("live-changed-return");
    press(SDLK_F3);
    press(SDLK_DELETE);
    press(SDLK_ESCAPE);
    require(!library.Casting() && show.request.cast == changed,
            "cancel discarded active costume");
    press(SDLK_F3);
    press(SDLK_DELETE);
    apply();
    require(show.request.cast.empty() || show.request.cast.starts_with("-"),
            "default cast");
    shot("live-default");
    CheckPointer(show, library, frame, wait_for_model);
    press(SDLK_F7);
    require(show.show_panels, "restore after mouse hide");
    show.Pause(false);
    press(SDLK_F2);
    require(show.toon && !clock->Paused() && clock->Time() >= at,
            "running style switch");
    press(SDLK_F3);
    require(clock->Paused(), "edit did not pause");
    press(SDLK_ESCAPE);
    require(!clock->Paused(), "cancel did not resume");
    press(SDLK_F3);
    press(SDLK_RIGHT);
    press(SDLK_RETURN);
    apply();
    require(!clock->Paused() && show.request.cast.starts_with("RIN:"),
            "apply did not resume");
  }
  renderer.VerifyCaptures(shots);
  std::cout << "Live passed, " << shots << " captures on " << renderer.Backend()
            << std::endl;
}

}  // namespace anydiva::player
