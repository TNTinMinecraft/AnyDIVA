#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <utility>

#include <imgui_impl_sdl2.h>
#include <imgui_internal.h>

#include "app/input.h"
#include "gameplay/hud.h"
#include "gameplay/hud_rom.h"
#include "gameplay/progression.h"
#include "gameplay/rhythm.h"
#include "pipeline/pipeline.h"
#include "player/capture.h"
#include "player/checks.h"
#include "player/scene_upload.h"
#include "player/show.h"
#include "player/show_load.h"

namespace anydiva::player {

namespace {
// 自动检查在 Release 配置下也必须执行，失败说明由命令行原样报告。
void Require(bool ok, const std::string& why) {
  if (!ok)
    throw std::runtime_error(why);
}

// 在同一暂停帧上逐页核验。通过主流程提供的按键和截图入口操作，避免重复创建窗口。
void CheckDebugPages(Show& show, Renderer& renderer, Library& library,
                     const Scores& scores, const auto& press,
                     const auto& shot) {
  // 使用玩家的快捷键打开每一页。直接写 tab 会漏掉 F4 与服装编辑器的输入冲突。
  if (!show.debug)
    press(SDLK_F1);
  if (show.controls)
    press(SDLK_h);
  const int initial = show.playback.tab;
  for (int i = 0; i < initial; ++i)
    press(SDLK_F4, KMOD_SHIFT);
  auto visible = [](const char* name) {
    auto* window = ImGui::FindWindowByName(name);
    return window && window->Active && !window->Collapsed;
  };
  for (int i = 0; i < 14; ++i) {
    if (i)
      press(SDLK_F4);
    show.playback.rig.SetPreset(i == 1 || i == 10);
    if (i == 13)
      press(SDLK_F12, KMOD_CTRL);
    shot("debug-" + std::to_string(i), show.audio->Time());
    Require(visible("###PlaybackDebug") && !library.Casting() &&
                show.playback.tab == i,
            "F4 could not reach debug tab " + std::to_string(i));
  }
  const auto original = renderer.Graphics().Settings();
  press(SDLK_F5);
  Require(show.notice.find("超采样") != std::string::npos, "Missing F5 notice");
  press(SDLK_F6);
  Require(show.notice.find("抗锯齿") != std::string::npos, "Missing F6 notice");
  shot("mv-quality", show.audio->Time());
  press(SDLK_F4);
  Require(show.playback.tab == 0, "Last page did not wrap to playback");
  press(SDLK_F4, KMOD_SHIFT);
  Require(show.playback.tab == 13, "Shift-F4 did not wrap to render");

  // 看板独立于调试窗口和 F7，原有放大镜与 F12 叠加仍各自受控。
  show.playback.show_dashboard = true;
  auto tool_frame = [&] {
    Require(renderer.begin(), "No debug tool frame");
    show.Draw(renderer, scores, show.audio->Time());
    renderer.end();
    Require(!visible("###Transport") && !visible("###PlaybackDebug"),
            "F12 restored the hidden playback panels");
    Require(visible("###MvFrameRate"), "Hiding debug also hid MV performance");
  };
  const char* zoom = "像素放大镜  Ctrl+F12";
  press(SDLK_F1);
  tool_frame();
  press(SDLK_F1);
  press(SDLK_F7);
  tool_frame();
  Require(!visible(zoom), "F7 left the magnifier visible");
  press(SDLK_F12);
  tool_frame();
  Require(visible("###DebugOverlay") && !visible(zoom), "F12 under hidden F7");
  press(SDLK_F12);
  press(SDLK_F12, KMOD_CTRL);
  tool_frame();
  Require(!visible("###DebugOverlay") && visible(zoom),
          "Ctrl-F12 under hidden F7");
  press(SDLK_F12, KMOD_CTRL);
  press(SDLK_F7);
  press(SDLK_h);
  press(SDLK_F1, KMOD_CTRL);
  Require(show.debug && show.playback.tab == 8, "Ctrl-F1 overlay tab");
  press(SDLK_1);
  Require(show.playback.draw_stage, "Layer key leaked into another debug tab");
  for (int i = 0; i < 4; ++i)
    press(SDLK_F4, KMOD_SHIFT);
  Require(show.playback.tab == 4, "Layers tab unavailable");
  press(SDLK_F9);
  press(SDLK_F12);
  press(SDLK_1);
  Require(show.playback.overlay && !show.playback.draw_stage,
          "Debug shortcuts failed");
  // F10 恢复临时屏蔽的图层，保留 F5/F6 刚选的画质，退出时也不能回写默认值。
  press(SDLK_F10);
  const auto& quality = renderer.Graphics().Settings();
  Require(!show.playback.overlay && !show.playback.show_dashboard &&
              show.playback.draw_stage &&
              quality.scale == (original.scale + 1) % 3 &&
              quality.aa == (original.aa + 1) % 3 &&
              show.notice.find("恢复") != std::string::npos,
          "F10 changed image quality or did not restore layers");
  renderer.Graphics().Settings() = original;
}
}  // namespace

// 只推进菜单的 60 Hz 时钟，避免磁盘上传速度左右采样相位。临时曲库不接触正式选曲及偏好。
static void CheckMenuAnimations(const Rom& rom, const Options& opts,
                                Renderer& renderer, Scores& scores,
                                const auto& capture) {
  Library menu(rom, opts, scores);
  double tick = 0;
  menu.SetMenuFrame(tick);
  auto sample = [&](double delta, const std::string& name,
                    const char* expected) {
    tick += delta;
    menu.SetMenuFrame(tick);
    capture("anim-" + name, [&] { menu.Draw(renderer); });
    Require(menu.MenuPage() == expected, "Animation " + name +
                                             " unexpectedly reached " +
                                             std::string(menu.MenuPage()));
    Require(menu.error.empty(), menu.error);
  };
  auto press = [&](SDL_Keycode key) { menu.Key(key, false); };
  sample(6, "title-in", "title");
  sample(144, "title-loop", "title");
  press(SDLK_RETURN);
  sample(6, "title-confirm", "title");
  sample(10, "main-first", "main");
  sample(6, "main-in", "main");
  sample(55, "main-loop", "main");
  press(SDLK_DOWN);
  sample(2, "main-scroll", "main");
  sample(15, "main-next", "main");
  press(SDLK_UP);
  sample(16, "main-back", "main");
  press(SDLK_RETURN);
  sample(7, "main-confirm", "main");
  sample(9, "songs-first", "songs");
  sample(6, "songs-in", "songs");
  sample(54, "songs-loop", "songs");
  press(SDLK_DOWN);
  sample(3, "songs-scroll", "songs");
  sample(24, "songs-next", "songs");
  // 遍历所有排序模式，保留同一首歌。额外检查两套难度相关页签的选中态。
  for (const auto* order : {"kana", "artist", "bpm", "stars", "grade", "id"}) {
    press(SDLK_f);
    sample(24, std::string("songs-sort-") + order, "songs");
  }
  press(SDLK_RETURN);
  sample(5, "start-in", "start");
  sample(19, "start-loop", "start");
  press(SDLK_DOWN);
  sample(25, "start-option", "start");
  press(SDLK_UP);
  sample(30, "start-button", "start");
  press(SDLK_ESCAPE);
  sample(5, "start-out", "songs");
  sample(12, "start-back", "songs");
  press(SDLK_ESCAPE);
  sample(5, "songs-out", "songs");
  sample(12, "songs-back", "main");
  sample(40, "main-restored", "main");
  // 窗口关闭与标题 Esc 共用退出确认。返回时必须完整播放退场，不能把取消当退出。
  menu.Close();
  sample(0, "exit-first", "exit");
  sample(6, "exit-in", "exit");
  sample(24, "exit-loop", "exit");
  press(SDLK_ESCAPE);
  sample(0, "exit-cancel", "exit");
  sample(6, "exit-out", "exit");
  sample(12, "exit-back", "main");
  Require(!menu.quit, "Cancelling the animated prompt closed the player");
}

// 只在回归检查内注入跨过 69 点的示例。真实菜单事件和 ImGui 时钟推进原始
// 图层，不能调用成绩提交接口，也不改变本地账户。缺表时仍可检查原有流程。
static void CheckRankResult(const Rom& rom, Show& show, Renderer& renderer,
                            Scores& scores, const auto& press,
                            const auto& shot) {
  const auto table = RankTable::Load(rom.root);
  if (!table.At(0).available)
    return;
  if (show.hud->ResultPage() == 0)
    press(SDLK_RETURN);
  show.hud->SetRank({table.At(65), table.At(85)});
  show.hud->SetVpResult(10, 15870);
  press(SDLK_RETURN);
  Require(show.hud->ResultPage() == 3 && !show.leave, "Missing rank result");
  const auto start = ImGui::GetTime();
  auto advance = [&](double seconds, const char* name) {
    const auto deadline = Clock::now() + std::chrono::seconds(15);
    while (ImGui::GetTime() - start < seconds) {
      Require(Clock::now() < deadline && renderer.begin(),
              "Rank animation stalled");
      show.Draw(renderer, scores, show.audio->Time());
      renderer.end();
      SDL_Delay(12);
    }
    shot(name, show.audio->Time());
  };
  advance(3.15, "rhythm-rank-up");
  if (table.At(65).level != table.At(85).level)
    Require(show.hud->RankEffectFrame() >= 0, "Missing level-up effect");
  advance(7.65, "rhythm-rank");
  Require(show.hud->RankEffectFrame() < 0 && !show.hud->RankGrowing(),
          "Stale level-up effect");
}

void TestRestart(std::unique_ptr<Show>& show, Renderer& renderer,
                 Library* library, bool keep_paused) {
  const double start = show->game ? -show->game->chart.music_start : 0.;
  auto* audio = show->audio.get();
  auto* geometry = show->geometry.get();
  Require(show->restart_pending && audio->Paused() && audio->Time() == start,
          "Restart played before the opening");
  auto job = std::make_shared<ShowLoad>(0, show->request, show->opts);
  PreparedShow prepared(std::move(show), job);
  const auto limit =
      std::chrono::steady_clock::now() + std::chrono::seconds(45);
  while (!prepared.Advance(std::chrono::milliseconds(2))) {
    Require(std::chrono::steady_clock::now() < limit && audio->Paused() &&
                !prepared.CanStart(),
            "Restart timed out or skipped upload");
    SDL_Delay(1);
  }
  while (!prepared.CanStart()) {
    Require(std::chrono::steady_clock::now() < limit && renderer.begin(),
            "Restart opening stalled");
    prepared.SubmitOpening(renderer, [&] {
      if (library)
        Require(library->DrawLoading(renderer, job->pv, 3, job->Elapsed()),
                "Missing restart artwork");
      else
        renderer.LoadingBackground();
    });
    Require(audio->Paused() && audio->Time() == start, "Restart clock drifted");
  }
  show = prepared.TakeOpening(keep_paused);
  Require(!show->restart_pending && show->audio.get() == audio &&
              audio->Paused() == keep_paused &&
              (!geometry || show->geometry.get() == geometry),
          "Restart failed to reuse audio or geometry");
}

// 完整流程另存关键动画相位。快速菜单冒烟测试仍使用稳定帧，方便比较布局。
void TestMenuFlow(const Rom& rom, const Options& opts, Renderer& renderer,
                  Library& library, Scores& scores, bool launch) {
  size_t shots = 0;
  auto capture = [&](std::string name, auto draw) {
    for (int i = 0; i < 2; ++i) {
      Require(renderer.begin(), "No frame for " + name);
      draw();
      renderer.end(i ? ShowLoad::PathText(opts.output / name) : "");
    }
    ++shots;
  };
  auto page = [&](std::string expected) {
    capture("menu-" + expected, [&] { library.Draw(renderer); });
    Require(library.MenuPage() == expected,
            "Expected " + expected + " got " + std::string(library.MenuPage()));
    Require(library.error.empty(), library.error);
  };
  auto key = [&](SDL_Keycode k) {
    auto page = library.MenuPage();
    library.Key(k, false);
    // Drive the same quarter-second confirmation as an interactive
    // launch. A stuck transition must fail instead of hanging a check.
    if (launch && k == SDLK_RETURN &&
        (page == "title" || page == "main" || page == "start")) {
      auto start = Clock::now();
      while (library.MenuPage() == page && library.error.empty() &&
             !library.quit) {
        Require(Clock::now() - start < std::chrono::seconds(5),
                "Menu confirmation stalled");
        Require(renderer.begin(), "Missing transition frame");
        library.Draw(renderer);
        renderer.end();
        SDL_Delay(8);
      }
    }
  };
  if (launch)
    CheckMenuAnimations(rom, opts, renderer, scores, capture);
  page("title");
  key(SDLK_RETURN);
  page("main");
  key(SDLK_RETURN);
  page("songs");
  key(SDLK_F7);
  page("imgui");
  key(SDLK_F7);
  page("songs");
  // 自定义走与用户相同的输入路径。等后台实际完成上传才采样，避免把回退图
  // 当成三维预览。只浏览和撤回，不写入造型或改变随后待验证的游戏请求。
  const auto* selected = rom.Find(opts.pv);
  if (selected && !selected->cast.empty() && !selected->MusicOnly() &&
      !selected->AnimationOnly()) {
    key(SDLK_r);
    Require(library.MenuPage() == "custom", "Missing ROM customization");
    // 至少绘制一次才能提交新请求，不能误用上一个造型的就绪标志。
    auto wait_for_preview = [&] {
      const auto deadline = Clock::now() + std::chrono::seconds(15);
      do {
        Require(Clock::now() < deadline, "Custom preview timed out");
        Require(renderer.begin(), "Missing preview frame");
        library.Draw(renderer);
        renderer.end();
        Require(library.error.empty(), library.error);
        SDL_Delay(5);
      } while (!opts.cpu_aet && !library.CustomPreviewReady());
    };
    wait_for_preview();
    page("custom");
    auto custom_shot = [&](const char* name) {
      capture(name, [&] { library.Draw(renderer); });
      Require(library.MenuPage() == "custom" && library.error.empty(),
              "Custom page lost focus or failed to render");
    };
    // 用真实演出位置键检查主副衣装与参演者标签，返回首页前恢复首位。
    if (selected->cast.size() > 1) {
      const auto count = std::min<std::size_t>(6, selected->cast.size());
      key(SDLK_1 + static_cast<int>(count) - 1);
      wait_for_preview();
      custom_shot("custom-role");
      key(SDLK_RETURN);
      custom_shot("custom-role-list");
      key(SDLK_ESCAPE);
      key(SDLK_1);
      wait_for_preview();
    }
    // 依次轮转四套配置后回到原范围。不能把测试中的临时选择带入下一局。
    key(SDLK_F4);
    wait_for_preview();
    custom_shot("custom-preset");
    for (int i = 0; i < 3; ++i)
      key(SDLK_F4);
    wait_for_preview();
    for (const auto* entry : {"modules", "hair", "accessories"}) {
      key(SDLK_RETURN);
      capture(std::string("custom-") + entry, [&] { library.Draw(renderer); });
      Require(library.error.empty() && library.MenuPage() == "custom",
              "Customization list unavailable");
      if (std::string_view(entry) == "modules") {
        key(SDLK_RIGHT);
        key(SDLK_RETURN);
        capture("custom-confirm", [&] { library.Draw(renderer); });
        key(SDLK_RIGHT);
        key(SDLK_RETURN);
        wait_for_preview();
        capture("custom-try", [&] { library.Draw(renderer); });
        for (int i = 0; i < 4; ++i) {
          key(SDLK_RIGHT);
          key(SDLK_UP);
        }
        capture("custom-angle", [&] { library.Draw(renderer); });
        key(SDLK_HOME);
        key(SDLK_ESCAPE);
        key(SDLK_ESCAPE);
        wait_for_preview();
        const int before = library.CustomVp();
        key(SDLK_t);
        custom_shot("custom-owned");
        key(SDLK_t);
        custom_shot("custom-unowned");
        key(SDLK_b);
        custom_shot("custom-price");
        key(SDLK_ESCAPE);
        Require(before == library.CustomVp(), "Cancelled purchase changed VP");
      }
      key(SDLK_ESCAPE);
      key(SDLK_DOWN);
    }
    // 客串角色可能没有 T 恤模板，只有进入真实画布后才能继续发翻面与试穿按键。
    key(SDLK_RETURN);
    custom_shot("custom-designs");
    key(SDLK_x);
    if (library.ShirtEditorActive()) {
      custom_shot("custom-front");
      // 系统关闭时，干净的画布须让出前景层，撤销关闭后才能继续收取鼠标。
      library.Close();
      capture("custom-exit", [&] { library.Draw(renderer); });
      Require(library.MenuPage() == "exit" && library.ShirtEditorActive(),
              "Clean canvas blocked the application prompt");
      key(SDLK_ESCAPE);
      custom_shot("custom-resumed");
      key(SDLK_EQUALS);
      key(SDLK_EQUALS);
      key(SDLK_RIGHT);
      custom_shot("custom-zoom");
      key(SDLK_HOME);
      key(SDLK_TAB);
      custom_shot("custom-back");
      key(SDLK_c);
      custom_shot("custom-colors");
      key(SDLK_ESCAPE);
      key(SDLK_p);
      wait_for_preview();
      custom_shot("custom-fitting");
      key(SDLK_e);
      wait_for_preview();
      custom_shot("custom-model");
      key(SDLK_q);
      wait_for_preview();
      custom_shot("custom-model-return");
      key(SDLK_ESCAPE);
      // 临时重置背面。先取消草稿提示，再撤销重置，不能写入用户设计。
      key(SDLK_DELETE);
      key(SDLK_UP);
      key(SDLK_RETURN);
      library.Close();
      custom_shot("custom-draft-exit");
      key(SDLK_ESCAPE);
      Require(!library.quit && library.ShirtEditorActive(),
              "Cancel dropped the working design");
      key(SDLK_z);
      key(SDLK_ESCAPE);
      Require(!library.ShirtEditorActive(), "Editor did not return to designs");
      key(SDLK_ESCAPE);
    }
    // 试听和校准均以取消结束，确认退出后仍使用原始输入补偿。
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    capture("custom-sounds", [&] { library.Draw(renderer); });
    key(SDLK_RETURN);
    key(SDLK_DOWN);
    key(SDLK_t);
    capture("custom-listen", [&] { library.Draw(renderer); });
    key(SDLK_ESCAPE);
    key(SDLK_ESCAPE);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    capture("custom-settings", [&] { library.Draw(renderer); });
    const int saved_offset = library.offset;
    for (int row = 0; row < 5; ++row)
      key(SDLK_DOWN);
    key(SDLK_LEFT);
    capture("custom-symbols", [&] { library.Draw(renderer); });
    key(SDLK_RIGHT);
    key(SDLK_DOWN);
    key(SDLK_DOWN);
    capture("custom-scroll", [&] { library.Draw(renderer); });
    key(SDLK_RETURN);
    key(SDLK_RIGHT);
    capture("custom-calibration", [&] { library.Draw(renderer); });
    key(SDLK_ESCAPE);
    Require(library.offset == saved_offset && library.MenuPage() == "custom",
            "Cancelled calibration changed the input offset");
    key(SDLK_ESCAPE);
    key(SDLK_ESCAPE);
    page("songs");
  }
  key(SDLK_RETURN);
  page("start");
  key(SDLK_ESCAPE);
  page("songs");
  uint64_t seq = 0;
  for (auto [choice, mode] :
       {std::pair{SDLK_t, Mode::kPractice}, std::pair{SDLK_v, Mode::kMovie},
        std::pair{SDLK_g, Mode::kRhythm}}) {
    key(SDLK_RETURN);
    key(choice);
    key(SDLK_RETURN);
    auto req = library.Take();
    Require(req && req->mode == mode,
            "Missing launch request: " + library.error);
    Require(!opts.pv || req->song.id == opts.pv,
            "PV changed during navigation");
    if (launch) {
      if (mode == Mode::kPractice) {
        auto broken = *req;
        broken.song.audio_path = opts.output / "missing-regression.ogg";
        bool rejected = false;
        try {
          CheckResources(broken, opts);
        } catch (const std::exception& ex) {
          rejected = std::string(ex.what()).find("missing-regression") !=
                     std::string::npos;
        }
        Require(rejected, "Missing track was not identified");
        ShowLoad cancel(++seq, *req, opts);
        auto pending = std::async(std::launch::async, [&] {
          return std::make_unique<Show>(*req, rom, opts, library.offset,
                                        &cancel);
        });
        while (cancel.phase.load() < ShowLoad::kSound &&
               pending.wait_for(std::chrono::milliseconds(1)) !=
                   std::future_status::ready) {
        }
        cancel.Cancel();
        bool cancelled = false;
        try {
          auto discarded = pending.get();
          cancelled = cancel.cancelled.load();
        } catch (const LoadCancelled&) {
          cancelled = true;
        }
        Require(cancelled, "Stale launch was not discarded");
      }
      auto progress = std::make_shared<ShowLoad>(++seq, *req, opts);
      // 固定背景和动画相位，使载入画面可和录屏逐像素对照。真实等待时间不受影响。
      if (mode == Mode::kMovie) {
        for (int tick : {0, 98, 239, 240}) {
          capture("loading-" + std::to_string(tick), [&] {
            Require(library.DrawLoading(renderer, req->song.id, 3, tick / 60.),
                    "Missing ROM loading screen");
          });
        }
      }
      auto pending = std::async(std::launch::async, [&] {
        auto next = std::make_unique<Show>(*req, rom, opts, library.offset,
                                           progress.get());
        return std::make_unique<PreparedShow>(std::move(next), progress);
      });
      auto staged = pending.get();
      Require(
          progress->phase == ShowLoad::kUpload && staged->show->audio->Paused(),
          "CPU preparation started playback");
      Require(!staged->CanStart(), "Playback before scene upload");
      while (!staged->Advance(std::chrono::milliseconds(2))) {
        Require(!staged->CanStart() && staged->show->audio->Paused(),
                "First frame started before GPU upload");
      }
      // 预热必须和首次演出使用同一时刻。脚本可以在放音前就有音符和动作。
      const auto& candidate = *staged->show;
      const double frozen = candidate.audio->Time();
      Require(staged->upload.Ready() && frozen == candidate.request.start,
              "Stage and opening clocks differ");
      if (candidate.game)
        Require(std::abs(frozen + candidate.game->chart.music_start) < 1e-6,
                "Opening did not start at DSC zero");
      constexpr int ticks[] = {0, 98, 239};
      unsigned overlays = 0;
      while (!staged->CanStart()) {
        Require(overlays < 120, "Opening did not settle");
        Require(progress->phase == ShowLoad::kFirstFrame && !staged->CanStart(),
                "Premature ready signal");
        bool rejected = false;
        try {
          auto early = staged->TakeOpening(false);
        } catch (const std::logic_error&) {
          rejected = true;
        }
        Require(rejected, "Opening without backend submission");
        Require(renderer.begin(), "Missing launch frame");
        const auto tick = ticks[overlays % 3];
        const auto name = "loading-over-" + std::to_string(int(mode)) + "-" +
                          std::to_string(tick);
        staged->SubmitOpening(
            renderer,
            [&] {
              Require(
                  library.DrawLoading(renderer, req->song.id, 3, tick / 60.),
                  "Missing loading cover during warmup");
              ++overlays;
            },
            ShowLoad::PathText(opts.output / name));
        ++shots;
        if (candidate.game)
          Require(!candidate.game->score && !candidate.game->next &&
                      !candidate.game->finished,
                  "HUD priming advanced gameplay");
        Require(staged->show->audio->Paused() &&
                    staged->show->audio->Time() == frozen,
                "Opening clock drifted");
      }
      Require(overlays >= PreparedShow::kRequiredFrames &&
                  progress->phase == ShowLoad::kComplete && staged->CanStart(),
              "Incomplete covered opening");
      const bool lost_focus = mode == Mode::kPractice;
      auto show = staged->TakeOpening(lost_focus);
      Require(!staged->CanStart() && progress->phase == ShowLoad::kComplete,
              "Launch gate did not close");
      Require(show->audio->Paused() == lost_focus, "Launch pause policy");
      staged.reset();
      auto press = [&](SDL_Keycode code, Uint16 mods = 0) {
        SDL_KeyboardEvent e{};
        e.type = SDL_KEYDOWN;
        e.keysym.sym = code;
        e.keysym.mod = mods;
        e.timestamp = SDL_GetTicks();
        show->LiveEvent(e, renderer, library);
      };
      auto shot = [&](std::string name, double t) {
        if (name == "debug-13")
          for (int i = 0; i < 3; ++i) {
            Require(renderer.begin(), "No pixel readback frame");
            show->Draw(renderer, scores, t);
            renderer.end();
          }
        capture(name, [&] { show->Draw(renderer, scores, t); });
      };
      if (lost_focus)
        show->Pause(false);
      if (mode == Mode::kPractice) {
        if (show->request.song.id == 832 && show->level == "EASY")
          Require(
              std::abs(show->game->chart.groups.front().hit - 2.81194) < .0001,
              "PV832 first hit mismatch");
        shot("practice-opening", -show->lead);
        shot("practice-active", 2.5);
        press(SDLK_ESCAPE);
        Require(show->audio->Paused(), "Pause failed");
        shot("practice-pause", 2.5);
        press(SDLK_DOWN);
        press(SDLK_DOWN);
        press(SDLK_RETURN);
        int old = show->offset;
        press(old == kTimingLimitMs ? SDLK_LEFT : SDLK_RIGHT);
        shot("practice-timing", 2.5);
        press(SDLK_ESCAPE);
        Require(show->offset != old && show->audio->Paused(),
                "Timing submenu did not consume input");
        press(SDLK_DOWN);
        press(SDLK_KP_ENTER);
        bool sounds = show->hud->hit_sounds;
        press(SDLK_LEFT);
        shot("practice-option", 2.5);
        // 同批事件内修改歌词并退出，不能依赖下一次绘制再提交修改。
        const bool original_lyrics = show->lyrics;
        press(SDLK_DOWN);
        press(SDLK_RIGHT);
        press(SDLK_ESCAPE);
        Require(show->hud->hit_sounds != sounds && show->audio->Paused(),
                "Options submenu did not consume input");
        press(SDLK_UP);
        press(SDLK_UP);
        press(SDLK_RETURN);
        Require(show->lyrics != original_lyrics, "Lost pause lyrics change");
        TestRestart(show, renderer, &library);
        Require(!show->audio->Paused() &&
                    std::abs(show->audio->Time() +
                             show->game->chart.music_start) < .1,
                "Retry did not return to DSC zero");
        show->audio->Seek(show->audio->Duration());
        show->Tick(scores);
        Require(show->finished && !show->new_best, "Practice saved a score");
        shot("practice-result", show->audio->Time());
        press(SDLK_ESCAPE);
      } else if (mode == Mode::kMovie) {
        press(SDLK_SPACE);
        show->Seek(5.766667);
        CheckDebugPages(*show, renderer, library, scores, press, shot);
        // 拖动到尾端仍可暂停检查，只有恢复播放后才进入独立的 MV 操作页。
        const auto end = show->Duration();
        Require(end > 0 && end <= show->audio->Duration(), "Invalid MV end");
        show->Pause(true);
        show->Seek(end + 3.);
        show->Tick(scores);
        Require(!show->finished && show->audio->Time() == end,
                "Paused seek triggered MV result");
        show->Pause(false);
        show->Tick(scores);
        Require(show->finished && !show->leave && show->audio->Paused() &&
                    show->movie_choice == 0 && show->movie_actions &&
                    LiveContext(show.get(), library) == InputContext::kResult,
                "MV did not stop on the replay action");
        shot("movie-replay", end);
        Require(!show->movie_actions->Draws().empty() &&
                    show->movie_actions->ResultAt(640, 310) == 0 &&
                    show->movie_actions->ResultAt(640, 408) == 1,
                "Missing ROM replay buttons");
        press(SDLK_RETURN);
        TestRestart(show, renderer, &library);
        Require(!show->finished && !show->leave && !show->audio->Paused() &&
                    show->audio->Time() < 1.,
                "MV replay did not rewind");
        show->Seek(end);
        show->Tick(scores);
        press(SDLK_DOWN);
        Require(show->movie_choice == 1, "MV action navigation failed");
        shot("movie-back", end);
        press(SDLK_KP_ENTER);
      } else {
        // 用同一音符和同一时刻检查四种显示方式，绘制不能推进判定时钟。
        Require(!show->game->chart.groups.empty(), "Empty playable chart");
        const auto& first = show->game->chart.groups.front();
        const double flight = first.spawn + .7 * (first.hit - first.spawn);
        const double sampled = show->game->SampledUntil();
        const int saved_modifier = show->hud->modifier;
        for (int modifier = 0; modifier < 4; ++modifier) {
          show->hud->modifier = modifier;
          shot("rhythm-option-" + std::to_string(modifier), flight);
          Require(show->game->SampledUntil() == sampled,
                  "Note display advanced judgement time");
        }
        show->hud->modifier = saved_modifier;
        // 在安全期末尾模拟连续漏键，走实际重试入口后再验证全连与失败结算。
        if (show->level == "NORMAL") {
          show->game->Advance(35., 0, 0);
          Require(show->game->SafetyAt(35.) && !show->game->SafetyAt(40.) &&
                      !show->game->failed,
                  "NORMAL safety interval did not protect missed notes");
          shot("rhythm-safety", 35.);
          show->Retry();
          TestRestart(show, renderer, &library);
          Require(show->hud->modifier == saved_modifier,
                  "Retry changed note display");
        }
        // 检查模式即使全连也不允许写入个人最高分。
        FrameCapture::ReplayRhythm(*show, show->Duration());
        Require(show->game->next == show->game->chart.groups.size(),
                "Real-time replay did not reach the final group");
        show->audio->Seek(show->audio->Duration());
        show->Tick(scores);
        Require(show->finished && show->game->Grade() == "PERFECT" &&
                    !show->new_best,
                "Clean replay did not reach a read-only perfect result");
        shot("rhythm-perfect", show->audio->Time());
        CheckRankResult(rom, *show, renderer, scores, press, shot);
        press(SDLK_r);
        TestRestart(show, renderer, &library);
        Require(!show->finished && !show->game->score &&
                    std::abs(show->audio->Time() +
                             show->game->chart.music_start) < .1,
                "Result retry failed");
        show->audio->Seek(show->audio->Duration());
        show->Tick(scores);
        Require(show->finished && show->game->Grade() == "MISSxTAKE" &&
                    !show->new_best,
                "Missed chart did not reach a read-only failed result");
        shot("rhythm-missed", show->audio->Time());
        // 横幅允许按时间自行完成。确认成绩后才允许选择重开或返回。
        if (show->hud->ResultPage() == 0)
          press(SDLK_RETURN);
        Require(show->hud->ResultPage() == 1 && !show->leave,
                "Result detail was skipped");
        shot("rhythm-detail", show->audio->Time());
        // 使用原始抓帧中的示例金额，只走显示路径，不发放 VP 或写入测试者存档。
        show->hud->SetVpResult(10, 15870);
        press(SDLK_RETURN);
        Require(show->hud->ResultPage() == 3 && !show->leave,
                "Missing VP result");
        shot("rhythm-vp-enter", show->audio->Time());
        const auto vp_end = Clock::now() + std::chrono::milliseconds(1200);
        while (Clock::now() < vp_end) {
          Require(renderer.begin(), "Missing VP animation frame");
          show->Draw(renderer, scores, show->audio->Time());
          renderer.end();
          SDL_Delay(12);
        }
        shot("rhythm-vp", show->audio->Time());
        press(SDLK_RETURN);
        Require(show->hud->ResultPage() == 2 && !show->leave,
                "Missing result actions");
        shot("rhythm-actions", show->audio->Time());
        press(SDLK_UP);
        press(SDLK_RETURN);
        TestRestart(show, renderer, &library);
        Require(!show->finished && !show->leave, "Result menu retry failed");
        press(SDLK_ESCAPE);
        press(SDLK_UP);
        press(SDLK_RETURN);
        Require(!show->new_best, "Aborted play saved a score");
      }
      Require(show->leave, "Show did not accept return");
      progress->Log("return");
    }
    library.ResumeMenu();
    page("songs");
  }
  key(SDLK_ESCAPE);
  page("main");
  for (int i = 1; i <= 5; ++i) {
    key(SDLK_DOWN);
    if (i == 1)
      continue;
    key(SDLK_RETURN);
    page(i == 2   ? "playlist"
         : i == 3 ? "gallery"
         : i == 4 ? "content"
                  : "options");
    if (i == 5) {
      auto option_frame = [&](const char* name) {
        capture(name, [&] { library.Draw(renderer); });
        page("options");
      };
      option_frame("options-top");
      key(SDLK_RETURN);
      option_frame("menu-settings");
      key(SDLK_r);
      option_frame("options-sound-reset");
      key(SDLK_y);
      option_frame("options-sound-keep");
      key(SDLK_n);
      key(SDLK_ESCAPE);
      key(SDLK_DOWN);
      key(SDLK_RETURN);
      option_frame("options-display");
      key(SDLK_DOWN);
      key(SDLK_RIGHT);
      key(SDLK_ESCAPE);
      option_frame("options-discard");
      key(SDLK_y);
      key(SDLK_DOWN);
      key(SDLK_RETURN);
      option_frame("options-graphics");
      const auto original_quality = renderer.Graphics().Settings().quality;
      key(SDLK_DOWN);
      key(SDLK_LEFT);
      key(SDLK_RETURN);
      Require(library.PreviewingOptions() &&
                  renderer.Graphics().Settings().quality != original_quality,
              "graphics preview was not applied");
      option_frame("options-graphics-keep");
      key(SDLK_ESCAPE);
      Require(!library.PreviewingOptions() &&
                  renderer.Graphics().Settings().quality == original_quality,
              "graphics rollback failed");
      // 来自系统的关闭事件也必须撤销预览。拒绝退出后仍停留在图形设置。
      key(SDLK_LEFT);
      key(SDLK_RETURN);
      Require(library.PreviewingOptions(), "graphics preview on second entry");
      library.Close();
      Require(!library.PreviewingOptions() &&
                  renderer.Graphics().Settings().quality == original_quality,
              "close failed to restore preview");
      key(SDLK_ESCAPE);
      option_frame("options-graphics-restored");
      key(SDLK_ESCAPE);
      key(SDLK_DOWN);
      key(SDLK_DOWN);
      key(SDLK_DOWN);
      key(SDLK_RETURN);
      option_frame("options-save");
      key(SDLK_ESCAPE);
      page("options");
    }
    if (i == 3) {
      key(SDLK_RETURN);
      capture("gallery-records", [&] { library.Draw(renderer); });
      key(SDLK_ESCAPE);
      for (int j = 0; j < 3; ++j)
        key(SDLK_DOWN);
      key(SDLK_RETURN);
      page("theater");
      key(SDLK_ESCAPE);
      page("gallery");
    }
    key(SDLK_ESCAPE);
    page("main");
  }
  key(SDLK_ESCAPE);
  page("exit");
  key(SDLK_RETURN);
  page("main");
  Require(!library.quit, "Exit default was destructive");
  key(SDLK_ESCAPE);
  page("exit");
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  Require(library.quit, "Exit confirmation failed");
  renderer.VerifyCaptures(shots);
  // 结算状态能正常翻页时，终场淡出仍可能遮住整个 HUD。等 GPU 回读完毕，
  // 再核对同一曲末时刻的成绩详情与重开菜单确实呈现了不同画面。
  if (launch && bgfx::getRendererType() != bgfx::RendererType::Noop) {
    std::ifstream detail(opts.output / "rhythm-detail.png", std::ios::binary);
    std::ifstream actions(opts.output / "rhythm-actions.png", std::ios::binary);
    Require(detail && actions, "Missing rhythm result screenshots");
    using Bytes = std::istreambuf_iterator<char>;
    Require(!std::equal(Bytes(detail), Bytes(), Bytes(actions), Bytes()),
            "Rhythm result and retry menu rendered identical frames");
  }
  std::cout << (launch ? "Full flow" : "Menu") << " passed, " << shots
            << " captured frames on " << renderer.Backend() << '\n';
}

}  // namespace anydiva::player
