#include <algorithm>
#include <cmath>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <thread>

#include <imgui_internal.h>

#include "actors/assets.h"
#include "actors/costume.h"
#include "menu/library.h"
#include "menu/library_catalog.h"
#include "pipeline/pipeline.h"
#include "sprites/sprites.h"
#include "sprites/sprites_canvas.h"

namespace anydiva::player {
struct MenuProbe {
  static int PracticeStart(const Library& library) {
    return library.practice_start_;
  }
};
}  // namespace anydiva::player

namespace {
using namespace anydiva;

void Check(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

void CheckVolumes(const Preferences& p) {
  auto close = [](float x, float y) { return std::abs(x - y) < .00001f; };
  Check(close(p.music_volume, .17f) && close(p.sfx_volume, .27f) &&
            close(p.stage_volume, .37f) && close(p.voice_volume, .47f),
        "Independent volume controls");
}

// 在无窗口 ImGui 上操作真实弹窗和分页选择器，使用临时偏好，不初始化 bgfx 或音频输出。
void TestLiveCast(const Rom& rom, const Options& defaults, Scores& scores) {
  Options o = defaults;
  o.menu = "rom";
  o.pv = 832;
  o.prefs = std::make_shared<Preferences>(*defaults.prefs);
  auto& p = *o.prefs;
  Library library(rom, o, scores);
  auto* context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {1280, 720};
  unsigned char* pixels;
  int width, height;
  io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
  auto frame = [&](const char* action = nullptr,
                   LiveCastTools* tools = nullptr) {
    if (action) {
      auto* popup = ImGui::FindWindowByName("演出阵容");
      Check(popup, "Live cast dialog failed to open");
      ImGui::ActivateItemByID(popup->GetID(action));
    }
    ImGui::NewFrame();
    auto candidate = library.EditLiveCast(tools);
    ImGui::EndFrame();
    return candidate;
  };
  // 无需初始化 bgfx，只等待可见页的原始精灵完成 CPU 解码。
  auto wait_portraits = [&](size_t expected) {
    auto deadline = Clock::now() + std::chrono::seconds(10);
    size_t count = 0;
    while (!library.CastPortraitsReady(&count)) {
      Check(Clock::now() < deadline, "Visible Live portraits timed out");
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    Check(count == expected, "Visible Live portraits did not all decode");
  };
  // 选曲键帽与演出快捷键共用部分键码。F2 只提示，F3 切换画风，
  // R 进入 ROM 自定义。F4 仍保留 ImGui 编辑器，在编辑器内 F3 负责提交。
  Check(library.MenuPage() == "songs", "Expected the ROM selector");
  library.StorePreferences();
  const auto initial_style = p.style;
  library.Key(SDLK_F2, false);
  library.StorePreferences();
  Check(p.style == initial_style && !library.Casting(),
        "Selector help changed style or opened the wardrobe");
  library.Key(SDLK_F3, false);
  library.StorePreferences();
  Check(p.style != initial_style && !library.Casting(),
        "Selector F3 must switch rendering style");
  library.Key(SDLK_F3, false);
  library.Key(SDLK_r, false);
  Check(library.MenuPage() == "custom" && !library.Casting(),
        "R did not open ROM custom");
  // 单曲自定义的两个快捷键都只准备草稿。PV832 推荐 173 号衣装，角色标准为 001。
  library.Key(SDLK_p, false);
  Check(library.Casting(), "PV recommendation did not open a draft");
  frame();
  const auto recommended = frame("应用");
  Check(recommended && recommended->empty(),
        "PV recommendation retained a manual override");
  library.CommitLiveCast(832, *recommended);
  library.Key(SDLK_s, false);
  Check(library.Casting(), "Standard lineup did not open a draft");
  frame();
  library.StorePreferences();
  Check(p.cast_by_pv.at(832).empty(), "Standard outfit saved before Apply");
  const auto standard = frame("应用");
  Check(standard && *standard == "MIK:001", "Standard outfit for Miku");
  library.CommitLiveCast(832, *standard);
  library.Key(SDLK_ESCAPE, false);
  Check(library.MenuPage() == "songs",
        "Returning from custom changed the selector");
  library.Key(SDLK_F4, false);
  library.Key(SDLK_F4, false);
  Check(library.Casting(), "F4 must open the cast editor from song selection");
  frame();
  wait_portraits(10);
  frame("PV 推荐造型");
  auto candidate = frame("应用");
  Check(candidate && candidate->empty(), "Live cast reset was not staged");
  // 模拟加载被拒绝，跳过提交后保存，确保未应用的草稿不会写入偏好。
  library.StorePreferences();
  Check(p.cast_by_pv.at(832) == "MIK:001" && p.cast == "MIK:001",
        "Uncommitted cast was saved");
  library.CommitLiveCast(832, *candidate);
  library.StorePreferences();
  Check(p.cast_by_pv.at(832) == *candidate && p.cast == *candidate,
        "Committed cast was not saved");
  auto key = [&](SDL_Keycode k) { library.Key(k, false); };
  // 最小窗口中点击 Live 顶栏。临时预览后返回必须保留草稿，正式提交前不能写入偏好。
  io.DisplaySize = {920, 560};
  key(SDLK_F4);
  key(SDLK_F4);
  LiveCastTools tools{true};
  frame(nullptr, &tools);
  frame("MM  |  F2", &tools);
  Check(tools.toggle_style && library.Casting(),
        "Live style button must preserve the editor");
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  tools = {false};
  auto temporary = frame("舞台预览  F7", &tools);
  Check(tools.preview && temporary && temporary->starts_with("RIN:001") &&
            library.Casting(),
        "Live preview must keep the draft open");
  library.StorePreferences();
  Check(p.cast_by_pv.at(832).empty(), "Temporary preview changed saved cast");
  tools = {false};
  frame(nullptr, &tools);
  key(SDLK_F3);
  Check(frame(nullptr, &tools) == temporary && !library.Casting(),
        "Return from preview lost the draft");
  library.StorePreferences();
  Check(p.cast_by_pv.at(832).empty(),
        "Failed replacement must not commit a staged preview");
  key(SDLK_F4);
  frame(nullptr, &tools);
  tools.preview = true;
  Check(frame(nullptr, &tools).has_value() && library.Casting(),
        "Live preview hotkey must keep the draft");
  library.EndLivePreview();
  size_t after_close = 100;
  Check(!library.Casting() && library.CastPortraitsReady(&after_close) &&
            after_close == 0,
        "Leaving the stage preview kept hidden portrait work");
  Check(library.OpenLiveCast(*rom.Find(832), "MIK:001"),
        "Open the active MV's actual cast");
  frame();
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  key(SDLK_F3);
  Check(library.Casting(), "Apply must be consumed by the editor frame");
  auto rin = frame();
  Check(!library.Casting() && rin && rin->starts_with("RIN:001"),
        "Character keyboard selection");
  library.CommitLiveCast(832, *rin);
  key(SDLK_F4);
  Check(library.Casting(), "F4 must open the wardrobe directly");
  io.DisplaySize = {920, 560};
  frame();
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  key(SDLK_F3);
  auto second = frame();
  Check(second && second->starts_with("RIN:") && second != rin,
        "Wardrobe must retain the actor");
  auto look = second->substr(0, second->find(','));
  int module = CostumeModule(rom, look);
  Check(module >= 0, "Selected outfit must have a ROM module");
  auto atlas =
      sprites::Load(rom.root, "sel_md" + sprites::PvCode(module) + "cmn");
  Check(atlas.contains("md_img") && !atlas.at("md_img").Decode().rgba.empty(),
        "Original ROM outfit thumbnail");
  Check(library.OpenLiveCast(*rom.Find(832), "MIK:001", true),
        "Wardrobe entry in Live mode");
  frame();
  key(SDLK_PAGEDOWN);
  key(SDLK_RETURN);
  key(SDLK_F3);
  auto page = frame();
  Check(page && page->starts_with("MIK:") && !page->starts_with("MIK:001"),
        "Wardrobe page selection");
  key(SDLK_F4);
  key(SDLK_F4);
  frame();
  key(SDLK_F4);
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  key(SDLK_ESCAPE);
  Check(library.Casting() && !frame() && !library.Casting(),
        "Esc must discard changes in the editor frame");
  library.StorePreferences();
  Check(p.cast_by_pv.at(832) == *rin,
        "Cancel must retain the last successful change");
  auto multiple =
      std::find_if(rom.songs.begin(), rom.songs.end(), [](const Song& s) {
        return !s.MusicOnly() &&
               std::count_if(s.cast.begin(), s.cast.end(),
                             [&](const auto& item) {
                               return item.first >= 0 && item.first < 6 &&
                                      s.parts.contains(item.first);
                             }) >= 2;
      });
  Check(
      multiple != rom.songs.end() &&
          library.OpenLiveCast(*multiple, "MIK:001,MIK:001"),
      "Direct Live entry must use the playing PV, independent of the library cursor");
  frame();
  key(SDLK_TAB);
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  key(SDLK_F3);
  auto pair = frame();
  Check(pair && pair->starts_with("MIK:001,RIN:001"),
        "Tab must edit only the second slot");
  Check(library.OpenLiveCast(*multiple, *pair), "Reopen the current wardrobe");
  frame();
  key(SDLK_DELETE);
  key(SDLK_F3);
  auto reset = frame();
  Check(reset && reset->empty(), "Restore defaults for all positions");
  // PV413 的推荐主唱是 MIK:044。标准操作必须从原演员表恢复两人，
  // 不能把第一位的标准服装复制给其余位置或沿用手动换过的角色。
  const auto* duet = rom.Find(413);
  Check(duet && library.OpenLiveCast(*duet, "RIN:002,LEN:002"),
        "Open a duet with a manually replaced cast");
  frame();
  frame("角色标准造型");
  const auto duet_standard = frame("应用");
  Check(duet_standard && *duet_standard == "MIK:001,LUK:001" &&
            *duet_standard == StandardCast(*duet),
        "Standard lineup must use each original role");
  library.CommitLiveCast(413, *duet_standard);
  library.StorePreferences();
  Check(p.cast_by_pv.at(413) == *duet_standard && p.cast_by_pv.at(832) == *rin,
        "Changing another song changed the active song");
  Check(library.OpenLiveCast(*duet, *duet_standard), "Reopen duet lineup");
  frame();
  key(SDLK_p);
  key(SDLK_ESCAPE);
  Check(!frame() && !library.Casting(), "Cancel PV recommendation");
  library.StorePreferences();
  Check(p.cast_by_pv.at(413) == *duet_standard,
        "Cancelling the recommendation erased the standard lineup");
  Check(library.OpenLiveCast(*rom.Find(832), "MIK:001"), "Mouse entry");
  frame();
  frame();
  auto* popup = ImGui::FindWindowByName("演出阵容");
  ImGuiWindow* choices = nullptr;
  for (auto* window : ImGui::GetCurrentContext()->Windows)
    if (window->ParentWindow == popup &&
        std::string_view(window->Name).find("##choices") !=
            std::string_view::npos)
      choices = window;
  Check(choices && choices->Active, "Character choices must be visible");
  // 在最小窗口尺寸下点击首行第二张卡片。
  io.AddMousePosEvent(choices->Pos.x + .3f * choices->Size.x,
                      choices->Pos.y + .38f * choices->Size.y);
  frame();
  io.AddMouseButtonEvent(0, true);
  frame();
  io.AddMouseButtonEvent(0, false);
  frame();
  auto mouse = frame("应用");
  Check(mouse && mouse->starts_with("RIN:001"),
        "Mouse selection on the character grid");
  auto wardrobe_list = LoadWardrobe({}, rom.root);
  std::vector<std::string> miku;
  for (auto& [name, label] : wardrobe_list)
    if (name.starts_with("MIK:"))
      miku.push_back(name);
  Check(miku.size() > 30, "Expected more than three costume pages");
  auto open_wardrobe = [&] {
    Check(library.OpenLiveCast(*rom.Find(832), "MIK:001", true),
          "Open Miku wardrobe");
    frame();
    frame();
  };
  auto use_cursor = [&] {
    key(SDLK_RETURN);
    key(SDLK_F3);
    return frame();
  };
  open_wardrobe();
  wait_portraits(10);
  key(SDLK_PAGEDOWN);
  frame();
  wait_portraits(11);  // Current look plus ten page cards.
  key(SDLK_PAGEUP);
  frame();
  size_t decoded = 0;
  Check(library.CastPortraitsReady(&decoded) && decoded == 10,
        "Previous page was not reused");
  for (int i = 0; i < 60; ++i)
    key(SDLK_PAGEDOWN);
  key(SDLK_HOME);
  key(SDLK_PAGEDOWN);
  key(SDLK_PAGEDOWN);
  frame();
  wait_portraits(11);
  Check(use_cursor() == miku[20], "Rapid paging returned a stale appearance");
  open_wardrobe();
  for (int i = 0; i < 5; ++i)
    key(SDLK_PAGEDOWN);
  key(SDLK_ESCAPE);
  frame();
  Check(!library.Casting() && library.CastPortraitsReady(&decoded) && !decoded,
        "Close left pending portraits");
  Check(library.OpenLiveCast(*rom.Find(832), "MIK:001"),
        "Reopen characters during a pending wardrobe page");
  frame();
  wait_portraits(10);
  key(SDLK_ESCAPE);
  frame();
  open_wardrobe();
  io.AddMouseWheelEvent(0, -3);
  frame();
  Check(use_cursor() == miku[30],
        "Multiple wheel notches must not be collapsed");
  open_wardrobe();
  for (int i = 0; i < 4; ++i) {
    io.AddMouseWheelEvent(0, -.25f);
    frame();
  }
  Check(use_cursor() == miku[10], "Fractional wheel movement must accumulate");
  open_wardrobe();
  key(SDLK_LEFT);
  key(SDLK_PAGEDOWN);
  key(SDLK_PAGEUP);
  Check(use_cursor() == miku.back(), "Last partial wardrobe page");
  open_wardrobe();
  for (int i = 0; i < 9; ++i)
    key(SDLK_RIGHT);
  key(SDLK_PAGEUP);
  key(SDLK_PAGEDOWN);
  Check(use_cursor() == miku[9],
        "Short pages must retain the original column when returning");
  auto open_pages = [&] {
    ImGui::ActivateItemByID(choices->GetID("##wardrobePage"));
    frame();
    frame();
    Check(ImGui::GetCurrentContext()->OpenPopupStack.Size == 2,
          "Wardrobe page list must open");
  };
  open_wardrobe();
  open_pages();
  key(SDLK_DOWN);
  key(SDLK_ESCAPE);
  frame();
  Check(
      library.Casting() && ImGui::GetCurrentContext()->OpenPopupStack.Size == 1,
      "Esc must close only the page list");
  open_pages();
  key(SDLK_DOWN);
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  frame();
  Check(use_cursor() == miku[20], "Jump directly to the third wardrobe page");
  auto print = std::find_if(miku.begin(), miku.end(), [](const std::string& s) {
    return s.find(':', 4) != std::string::npos;
  });
  Check(
      print != miku.end() && library.OpenLiveCast(*rom.Find(832), *print, true),
      "T-shirt print selection");
  frame();
  key(SDLK_PAGEUP);
  key(SDLK_HOME);
  Check(use_cursor() == *print,
        "Locate must preserve the selected T-shirt print");
  Check(library.OpenLiveCast(*multiple, "RIN:001,MIK:999"),
        "Invalid stored outfit must not block editing");
  frame();
  key(SDLK_F3);
  Check(frame() == "RIN:001",
        "A missing outfit must not erase other performers");
  auto* six = rom.Find(268);
  Check(
      six && library.OpenLiveCast(
                 *six, "RIN:001,LEN:001,LUK:001,MEI:001,KAI:001,MIK:001", true),
      "Six-position wardrobe");
  frame();
  key(SDLK_6);
  key(SDLK_RIGHT);
  Check(use_cursor() == "RIN:001,LEN:001,LUK:001,MEI:001,KAI:001," + miku[1],
        "Wardrobe switch must only change the selected position");
  Check(library.OpenLiveCast(
            *six, "RIN:001,LEN:001,LUK:001,MEI:001,KAI:001,MIK:001", true),
        "Reopen six-position wardrobe");
  frame();
  key(SDLK_3);
  key(SDLK_BACKSPACE);
  key(SDLK_F3);
  Check(frame() == "RIN:001,LEN:001,-,MEI:001,KAI:001,MIK:001",
        "Restore just one position");
  Check(library.OpenLiveCast(
            *six, "RIN:001,LEN:001,LUK:001,MEI:001,KAI:001,MIK:001", true),
        "Reopen six-position wardrobe for mouse reset");
  tools = {true};
  frame(nullptr, &tools);
  key(SDLK_3);
  frame("位置默认", &tools);
  Check(frame("应用", &tools) == "RIN:001,LEN:001,-,MEI:001,KAI:001,MIK:001",
        "Slot reset button must retain the five other performers");
  // ROM 开局设置仍显示阵容卡。点击后打开原生编辑器，确认或取消后仍停留在开局页。
  library.CommitLiveCast(832, "MIK:001");
  RomMenu nav(library, true);
  // 7344 的选曲底栏没有 F7 和 F4。按键仍然可用，旧的透明热区不能截获点击。
  Check(!nav.Pointer(50, 1048, 0, true, false) &&
            !nav.Pointer(310, 1048, 0, true, false) && !library.Casting(),
        "Invisible selector footer intercepted the pointer");
  key(SDLK_F4);
  Check(library.Casting(), "Selector F4 must open the wardrobe");
  frame();
  key(SDLK_RIGHT);
  Check(use_cursor() == miku[1] && nav.Page() == "songs",
        "Selector F4 opened the wrong tab");
  nav.Key(SDLK_RETURN);
  Check(nav.Pointer(1677, 838, 0, true, false) && nav.Page() == "custom" &&
            !library.Casting(),
        "Start window ignored the cast card");
  nav.Key(SDLK_ESCAPE);
  Check(nav.Page() == "start", "Opening the cast card closed start settings");
  Check(!nav.Pointer(310, 1048, 0, true, false) &&
            !nav.Pointer(490, 1048, 0, true, false) && !library.Casting(),
        "Invisible start shortcuts intercepted the pointer");
  Check(nav.Pointer(1866, 888, 0, true, false) && library.Casting(),
        "Start window ignored the wardrobe keycap");
  frame();
  key(SDLK_ESCAPE);
  frame();
  Check(!library.Casting() && nav.Page() == "start",
        "Closing the wardrobe dismissed start settings");
  nav.Key(SDLK_r);
  Check(nav.Page() == "custom" && !library.Casting(),
        "Start window ignored the actor shortcut");
  nav.Key(SDLK_ESCAPE);
  Check(nav.Page() == "start", "Start window did not resume after ROM custom");
  ImGui::DestroyContext(context);
}

// 存档里一个缺失造型不能阻塞多角色曲目，临时回退不得污染下一次挂载的阵容。
void TestSavedCast(const Rom& rom, const Options& defaults, Scores& scores) {
  Options o = defaults;
  o.pv = 268;
  o.check = true;
  o.menu = "rom";
  o.prefs = std::make_shared<Preferences>(*defaults.prefs);
  auto& p = *o.prefs;
  auto file = o.home / "saved-cast.json";
  const std::string stale = "RIN:001,LEN:001,MIK:999,MEI:001,KAI:001,MIK:001";
  const std::string repaired = "RIN:001,LEN:001,-,MEI:001,KAI:001,MIK:001";
  p.playlist = {268, 832};
  p.cast_by_pv[268] = stale;
  {
    // 同一失效键若由命令行明确指定，必须在第一次自动保存之前拒绝，
    // 不能像旧存档那样静默退回默认演员，也不能污染已有的其他位置。
    auto bad = o;
    bad.mode = Mode::kMovie;
    bad.cast = "MIK:999";
    const auto previous = p.cast;
    bool rejected = false;
    try {
      Library l(rom, bad, scores);
      l.StorePreferences();
    } catch (const std::invalid_argument& e) {
      rejected = std::string(e.what()).find(bad.cast) != std::string::npos;
    }
    Check(rejected && p.cast_by_pv.at(268) == stale && p.cast == previous,
          "Invalid CLI cast overwrote the saved lineup");
  }
  {
    Library l(rom, o, scores);
    l.Next();
    auto req = l.Take();
    Check(req && req->song.id == 268 && req->cast == repaired,
          "Unavailable outfit blocked the playlist");
    l.ResumeMenu();
    l.StorePreferences();
    Check(p.cast_by_pv.at(268) == stale && p.cast == stale,
          "Temporary outfit fallback overwrote preferences");
    Check(p.Save(file), "Saved lineup write failed");
  }
  p = Preferences::Load(file);
  {
    Library l(rom, o, scores);
    l.Key(SDLK_v, false);
    l.Key(SDLK_RETURN, false);
    auto req = l.Take();
    Check(req && req->cast == repaired,
          "Selector and playlist must use the same available cast");
    l.ResumeMenu();
    l.CommitLiveCast(268, repaired);
    l.StorePreferences();
    Check(p.Save(file), "Committed lineup write failed");
  }
  auto restored = Preferences::Load(file);
  Check(restored.cast_by_pv.at(268) == repaired &&
            restored.cast_by_pv.at(832) == "MIK:001" &&
            restored.playlist == std::vector<int>({268, 832}),
        "Per-PV choices changed after restarting");
  fs::remove(file);
}

// 只接管静音 CPU 数据，不启动窗口、上传纹理或推进音频时钟。
void TestGalleryLifetime(const Rom& rom, const Options& defaults,
                         Scores& scores) {
  using Page = Gallery::Page;
  Options o = defaults;
  o.muted = o.check = true;
  Gallery gallery(rom, o, scores);
  gallery.Play(Page::kTheater, 0);
  gallery.Pause();
  auto film = gallery.PreparePlayback();
  Check(film && film->page == Page::kTheater && film->movie == 0 &&
            film->duration > 0 && gallery.Paused() && gallery.Playing() &&
            gallery.PreparePlayback() == film,
        "Pending pause or completed film was lost");
  gallery.Key(SDLK_ESCAPE);
  Check(!gallery.Active() && !gallery.Playing() && !gallery.PreparePlayback(),
        "Direct movie did not close");
  gallery.Open(Page::kStaff, 1);
  auto staff = gallery.PreparePlayback();
  Check(staff && staff->page == Page::kStaff && staff->movie == -1 &&
            staff->duration > 0,
        "Wrong staff roll loaded");
  gallery.Key(SDLK_ESCAPE);
  Check(gallery.Active() && !gallery.Playing(),
        "Stopping staff roll should retain its page");
  gallery.Play(Page::kLicense);
  auto license = gallery.PreparePlayback();
  Check(license && license->page == Page::kLicense && license->movie == -1 &&
            license->duration > 0,
        "License roll did not replace staff");
  gallery.Close();

  // 快速切换期间允许后台完成旧任务，但下一次显式接管必须返回最后选择的节目。
  const auto begin = Clock::now();
  for (int i = 0; i < 20; ++i) {
    gallery.Play(Page::kTheater, i % 5);
    gallery.Key(SDLK_ESCAPE);
    Check(!gallery.Active() && !gallery.Playing(),
          "Cancelled movie stayed active");
    gallery.Open(Page::kStaff, 1);
    gallery.Key(SDLK_ESCAPE);
    Check(gallery.Active() && !gallery.Playing(),
          "Cancelled credits left their page");
  }
  const auto elapsed =
      std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
  gallery.Play(Page::kLicense);
  Check(gallery.PreparePlayback() == license,
        "An older movie or staff job replaced the final license request");
  std::cout << "Gallery 40 cancellations in " << elapsed << " ms, durations "
            << film->duration << " / " << staff->duration << " / "
            << license->duration << '\n';
  gallery.Open(Page::kRecords, 1);
  gallery.Key(SDLK_RETURN);
  gallery.Close();
  Check(!gallery.Take(), "Closed gallery returned a stale selection");

  // 实时分支逐帧轮询。五个节目逐一覆盖，先排入另一部影片，再请求目标影片并保留暂停意图。
  Options realtime = o;
  realtime.check = false;
  Gallery theater(rom, realtime, scores);
  for (int index = 0; index < 5; ++index) {
    theater.Play(Page::kTheater, (index + 1) % 5);
    theater.Play(Page::kTheater, index);
    theater.Pause();
    const auto deadline = Clock::now() + std::chrono::seconds(15);
    auto program = theater.PreparePlayback();
    while (!program && Clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      program = theater.PreparePlayback();
    }
    Check(program && program->page == Page::kTheater &&
              program->movie == index && program->duration > 0 &&
              theater.Paused(),
          "Wrong film received after rapid theater reentry");
    theater.Close();
    Check(!theater.Active() && !theater.Playing() && !theater.Paused(),
          "Closing theater retained active state");
  }

  // 暂时挂载空目录，等待任务完整交付错误后再恢复有效挂载点。两次请求共用同一个后台线程。
  Rom missing;
  missing.root = o.home;
  Gallery retry(missing, o, scores);
  retry.Play(Page::kTheater, 0);
  bool failed = false;
  try {
    (void)retry.PreparePlayback();
  } catch (const std::exception&) {
    failed = true;
  }
  Check(failed && !retry.Playing() && !retry.PreparePlayback(),
        "Gallery failure left a pending job");
  missing.root = rom.root;
  retry.Play(Page::kStaff);
  Check(retry.PreparePlayback() == staff,
        "Gallery failed to recover after missing program");
  retry.Play(Page::kTheater,
             2);  // 析构时仍有任务，必须在 ROM 引用失效前完成回收。
}

// 模拟同一批 SDL 事件先确认再取消、切歌或关闭窗口。Take() 前的请求必须全部由曲库管理。
void TestLaunchRecovery(const Rom& full, const Options& defaults,
                        Scores& scores) {
  Rom subset;
  subset.root = full.root;
  subset.songs = {*full.Find(45), *full.Find(832)};
  Options o = defaults;
  o.check = true;
  o.pv = 45;
  o.menu = "rom";
  o.prefs = std::make_shared<Preferences>();
  o.prefs->playlist = {45, 832};
  o.prefs->auto_preview = false;
  Library library(subset, o, scores);
  auto key = [&](SDL_Keycode code) { library.Key(code, false); };
  auto launch = [&] {
    key(SDLK_v);
    key(SDLK_RETURN);
  };

  launch();
  key(SDLK_ESCAPE);
  Check(!library.Take() && library.MenuPage() == "songs",
        "Esc leaked a queued load into the player");
  launch();
  key(SDLK_F4);
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  auto request = library.Take();
  library.StorePreferences();
  Check(request && request->song.id == 45 && !library.Casting() &&
            o.prefs->pv == 45,
        "Buffered controls changed an accepted load");
  library.error = "simulated worker failure";
  library.ResumeMenu();
  Check(!library.error.empty() && !library.Take(),
        "Cancelled or failed load lost its diagnostic");
  key(SDLK_DOWN);
  launch();
  request = library.Take();
  Check(request && request->song.id == 832 && library.error.empty(),
        "New selection reused failed request");
  library.ResumeMenu();

  // F5、Esc、P 在同帧到达。关闭画廊后应立即恢复菜单试听，无需等到下一帧绘制。
  key(SDLK_F5);
  Check(library.GalleryOpen(), "Could not enter gallery after retry");
  key(SDLK_ESCAPE);
  key(SDLK_p);
  Check(!library.GalleryOpen() && library.error.empty(),
        "Gallery left the selector audio suspended");
  key(SDLK_p);

  // 仅替换内存中这首歌的路径，确认缺少必需文件时可重试，原始 ROM 不作改动。
  auto& song = subset.songs.back();
  const auto original = song.audio_path;
  song.audio_path = o.home / "missing-song.ogg";
  launch();
  Check(!library.Take() && !library.error.empty() &&
            library.MenuPage() == "start",
        "Missing audio should leave start settings open for retry");
  song.audio_path = original;
  key(SDLK_RETURN);
  request = library.Take();
  Check(
      request && request->song.audio_path == original && library.error.empty(),
      "Restored file failed retry");
  library.ResumeMenu();
  library.Next();
  library.Next();
  request = library.Take();
  Check(request && request->song.id == 45 && request->playlist,
        "Double dispatch skipped a queued song");
  library.ResumeMenu();
  library.Next();
  library.Close();
  Check(!library.Take() && library.MenuPage() == "exit",
        "Window close left a request behind the exit prompt");
}

// 未挂载的音轨占用表中原槽位。不能把其他音轨挤到该槽位，也不能在恢复槽位时丢失用户选择。
void TestMissingTrack(const Rom& full, const Options& defaults,
                      Scores& scores) {
  Rom subset;
  subset.root = full.root;
  subset.songs = {*full.Find(45)};
  auto& song = subset.songs.front();
  const auto second = full.Find(832)->audio_path;
  song.vocal_files = {{0, defaults.home / "missing-vocal.ogg"}};
  song.alternate_files = {{0, second}};
  Options o = defaults;
  o.check = true;
  o.pv = 45;
  o.menu = "rom";
  o.prefs = std::make_shared<Preferences>();
  auto& prefs = *o.prefs;
  prefs.playlist = {45};
  auto selected = [&] {
    Library library(subset, o, scores);
    library.Next();
    auto request = library.Take();
    Check(bool(request), "Missing track must fall back to original audio");
    library.ResumeMenu();
    library.StorePreferences();
    return request->song.audio_path;
  };
  prefs.track_by_pv[45] = 1;
  Check(selected() == song.audio_path && prefs.track_by_pv.at(45) == 1,
        "Unavailable slot chose a different track");
  prefs.track_by_pv[45] = 2;
  Check(selected() == second && prefs.track_by_pv.at(45) == 2,
        "Missing earlier slot shifted an available track");
  song.vocal_files[0] = full.Find(203)->audio_path;
  Check(selected() == second && prefs.track_by_pv.at(45) == 2,
        "Remount changed a saved track");
}

void TestPartialMount(const Rom& full, const Options& defaults, Scores& scores,
                      int missing) {
  // 仅从内存目录中移除条目，ROM 文件保持原样。
  Rom partial;
  partial.root = full.root;
  partial.songs = {*full.Find(45), *full.Find(832)};
  partial.songs.front().vocal_files.clear();
  partial.songs.front().alternate_files.clear();
  Options o = defaults;
  o.prefs = std::make_shared<Preferences>();
  o.pv = 45;
  auto& p = *o.prefs;
  p.auto_preview = false;
  p.playlist = {45, missing, 832};
  // 模拟本次命令行临时跳过 DLC，此时退出或自动保存都不应修改下次启动策略。
  o.assets.dlc = false;
  p.dlc_enabled = true;
  p.pv = missing;
  p.alternate_track = 1;
  p.cast = "MIK:001";
  p.track_by_pv[45] = 1;
  {
    // 模拟语言重载时隐藏了原曲，且旧搜索文本在新语言中已无结果。保留旧曲的
    // 收藏、造型、歌单位置与替代音轨，重启设置仍使用保存值而非临时 --no-dlc。
    Options next = o;
    next.prefs = std::make_shared<Preferences>(p);
    auto& prefs = *next.prefs;
    prefs.favorites = {missing};
    prefs.system.auto_save = false;
    next.menu = "imgui";
    next.menu_language = "cn";
    next.assets.language = "cn";
    AssetReload change;
    change.menu_language = next.menu_language;
    change.pv = missing;
    change.page = "imgui";
    change.dlc = false;
    change.level = 2;
    change.search = "no-matching-title-in-this-language";
    Library changed(partial, next, scores);
    changed.RestoreAssetReload(change);
    changed.StorePreferences();
    Check(changed.MenuPage() == "imgui" && !changed.AutoSave() &&
              prefs.menu_language == "cn" && prefs.dlc_enabled &&
              partial.Find(prefs.pv) &&
              prefs.favorites == std::vector<int>{missing} &&
              prefs.playlist == p.playlist &&
              prefs.track_by_pv.at(missing) == 1 &&
              prefs.cast_by_pv.at(missing) == p.cast,
          "Language reload lost hidden song data or persisted --no-dlc");
    // 只有显式提交关闭 DLC 才更新该偏好，且只在新菜单中体现。原 PV 仍在时
    // 回到原来的 ROM 开始设置，不在重载时自动开始播放。
    change.page = "start";
    change.dlc_changed = true;
    change.search.clear();
    auto active = next;
    active.menu = "rom";
    {
      // 当前曲目随 DLC 被移除时，不在旧曲的开始页停留，下一首从可见曲中取得。
      Library fallback(partial, active, scores);
      fallback.RestoreAssetReload(change);
      Check(fallback.MenuPage() == "songs" && !fallback.Take(),
            "DLC removal kept the missing song's start page");
      fallback.Next();
      auto play = fallback.Take();
      Check(play && play->song.id == 45 && play->menu_language == "cn",
            "Unavailable DLC blocked the next playable song");
    }
    change.pv = 832;
    const int length = int(OggDuration(partial.Find(change.pv)->audio_path));
    change.practice_start = length - 12;
    Library switched(partial, active, scores);
    switched.RestoreAssetReload(change);
    switched.StorePreferences();
    Check(!prefs.dlc_enabled && prefs.pv == 832 &&
              switched.MenuPage() == "start" && !switched.Take() &&
              player::MenuProbe::PracticeStart(switched) == length - 12 &&
              prefs.playlist == p.playlist &&
              prefs.cast_by_pv.at(missing) == p.cast,
          "DLC reload lost start page or hidden song data");
    change.practice_start = length + 1;
    switched.RestoreAssetReload(change);
    Check(player::MenuProbe::PracticeStart(switched) == length - 30,
          "DLC reload kept a practice start outside the song");
  }
  {
    Library l(partial, o, scores);
    l.StorePreferences();
    Check(p.dlc_enabled, "Temporary --no-dlc changed the saved launch policy");
    Check(p.playlist == std::vector<int>({45, missing, 832}),
          "Uninstalled DLC must retain its position");
    Check(p.track_by_pv.at(45) == 1 && p.track_by_pv.at(missing) == 1 &&
              p.cast_by_pv.at(missing) == "MIK:001",
          "Absent track or legacy PV settings lost");
    l.Key(SDLK_a, false);
    l.StorePreferences();
    Check(p.playlist == std::vector<int>({missing, 832}),
          "Removing a visible song deleted a hidden song");
    l.Key(SDLK_a, false);
    l.StorePreferences();
    l.StorePreferences();
    Check(p.playlist == std::vector<int>({missing, 832, 45}),
          "Playlist merge must be idempotent");
    for (int id : {832, 45}) {
      l.Next();
      auto play = l.Take();
      Check(play && play->song.id == id,
            "Unavailable playlist entries must not be played");
      l.ResumeMenu();
    }
    l.Next();
    Check(!l.Take(), "Partial playlist must end");
  }
  {
    Library l(full, o, scores);
    l.Next();
    auto play = l.Take();
    Check(
        play && play->song.id == missing &&
            play->song.audio_path ==
                full.Find(missing)->vocal_files.begin()->second,
        "Remount must restore the first playlist song and its alternate track");
    l.ResumeMenu();
  }
  Rom one;
  one.root = full.root;
  one.songs = {*full.Find(missing)};
  auto& vocals = one.songs.front().vocal_files;
  vocals.erase(std::next(vocals.begin()), vocals.end());
  one.songs.front().alternate_files.clear();
  o.pv = missing;
  Library l(one, o, scores);
  l.Key(SDLK_RETURN, false);
  l.Key(SDLK_c, false);
  l.StorePreferences();
  l.StorePreferences();
  Check(!p.track_by_pv.contains(missing) && p.alternate_track == 0,
        "Explicit return to original track was ignored");
}

// 原始退出窗口仅有两个选项。任一方向按一次都应反转，按两次应回到默认的否。
void TestExitDirections(const Rom& rom, const Options& defaults,
                        Scores& scores) {
  Options options = defaults;
  options.menu = "rom";
  options.check = true;
  for (auto key : {SDLK_UP, SDLK_DOWN, SDLK_LEFT, SDLK_RIGHT}) {
    Library library(rom, options, scores);
    for (int count : {2, 1}) {
      library.Close();
      for (int i = 0; i < count; ++i)
        library.Key(key, false);
      library.Key(SDLK_RETURN, false);
      Check(library.quit == (count == 1),
            "Exit prompt direction did not toggle");
    }
  }
}

// 以原版 9161 和 9915 抓帧中的同一首 HARD 为样本。检查提交到 AET 的真实图块，
// 并在窗口滑入后用设计坐标点击左右箭头，无需声卡、图形设备或游戏窗口。
void TestSelectorLayout(const Rom& rom, const Options& defaults,
                        Scores& scores) {
  Options options = defaults;
  options.check = true;
  options.menu = "rom";
  options.pv = 413;
  options.difficulty = "HARD";
  options.prefs = std::make_shared<Preferences>();
  // 难度在列表切换，6F81FF 对应的练习首行独立调整起点。
  options.prefs->play_mode = 2;
  Library library(rom, options, scores);
  library.SetMenuFrame(0);
  RomMenu menu(library, true, "ja");
  auto context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigInputTrickleEventQueue = false;
  io.DisplaySize = {1920, 1080};
  unsigned char* pixels;
  int width, height;
  io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
  const auto atlas = sprites::Load(rom.root, "nswgam_songselector");
  auto tile = [&](const std::string& name) {
    auto image = atlas.at(name).Decode();
    sprites::Premultiply(image, sprites::Pixels::kColor);
    return image;
  };
  const auto zero = tile("score_num24x28_00");
  const auto arrow = tile("startsetting_arrow_left");
  const auto slide = tile("icon_sld");
  const auto track = tile("scrl_base");
  auto last_digit = [&](int level) {
    const int count = std::count_if(rom.songs.begin(), rom.songs.end(),
                                    [level](const Song& song) {
                                      return catalog::StandardSelection(song) &&
                                             catalog::FindChart(&song, level);
                                    });
    return tile("song_num40x34_0" + std::to_string(count % 10));
  };
  auto frame = [&](int tick, float x = 0, bool click = false) {
    library.SetMenuFrame(tick);
    io.AddMousePosEvent(x, 533);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, click);
    ImGui::NewFrame();
    auto sample = menu.Compose(PipelineSettings{}, 0);
    ImGui::Render();
    return sample;
  };
  // Quad 的逆变换以 1280×720 像素中心为原点，下面还原到 1920×1080 排版坐标。
  auto contains = [](RomMenuFrame sample, const SceneImage& image, float x,
                     float y, float width = 0) {
    return std::any_of(
        sample.draws.begin(), sample.draws.end(), [&](const auto& draw) {
          const auto& q = draw.sprite;
          const auto& m = q.inverse;
          if (!q.image || q.image->width != image.width ||
              q.image->height != image.height || q.image->rgba != image.rgba)
            return false;
          float cx = ((image.width * .5f - m.x) / m.a + .5f) * 1.5f;
          float cy = ((image.height * .5f - m.y) / m.d + .5f) * 1.5f;
          return std::abs(cx - x) < .1f && std::abs(cy - y) < .1f &&
                 (!width || std::abs(1.5f * image.width / m.a - width) < .1f);
        });
  };
  auto check_digits = [&](RomMenuFrame sample) {
    for (float x : {435, 455, 475, 495, 515, 535, 555, 725, 757, 777})
      Check(contains(sample, zero, x, 410.5f), "Selected result digit anchor");
  };
  // 7536 的 EID 694 用 100×312 斜线遮罩，只有交集中的白色短条可见。
  // 返回实际游标顶点，以便在连按和退场时核对它与底板的独立生命周期。
  auto thumb_top = [](RomMenuFrame sample) {
    for (const auto& draw : sample.draws) {
      const auto& q = draw.sprite;
      if (!draw.mask.image || draw.mask.image->width != 100 ||
          draw.mask.image->height != 312 || !q.image || q.image->width != 102 ||
          q.image->height != 314)
        continue;
      const auto& m = q.inverse;
      const float height = 1.5f * q.image->height / m.d;
      // EX EXTREME 的曲数为 HARD 的约一半，可视比例对应原始 AET 第六帧。
      Check(height > 26.f && height < 28.f,
            "Scrollbar used cursor position as fill percentage");
      return (.5f - m.y / m.d) * 1.5f;
    }
    return -1.f;
  };
  frame(0);
  auto stable = frame(24);
  check_digits(stable);
  // 7344 的 EID 741 / 765 / 796 采用普通槽中心。高亮不能推开相邻标签。
  const auto tab = tile("sort_chara_base");
  Check(contains(stable, tab, 160, 66) && contains(stable, tab, 695, 66) &&
            contains(stable, tile("sort_name_base_sel"), 782, 66),
        "Selector category focus shifted the resting tab positions");
  // 7344 的 EID 662、665、781、790、796 使用两种键帽宽度，边片保持原始尺寸。
  Check(contains(stable, tile("tab_pc_bs_l"), 27, 58, 20) &&
            contains(stable, tile("tab_pc_bs_r"), 955, 58, 20) &&
            contains(stable, tile("shadow_pc_bs_c"), 1257, 60, 14) &&
            contains(stable, tile("info_set_pc_bs_r"), 1886, 888, 26) &&
            contains(stable, tile("shadow_pc_bs2_l"), 33, 955, 26),
        "Selector keycaps lost their GPU layout or stretched the side tiles");
  Check(contains(stable, last_digit(2), 130, 845) &&
            contains(stable, last_digit(2), 142, 875) &&
            !contains(stable, track, 84, 663) && thumb_top(stable) < 0,
        "Stationary selector must show totals without a scrollbar");
  Check(rom.Find(272) && rom.Find(272)->slide &&
            !contains(stable, slide, 218, 413),
        "Shared slide metadata or per-chart HARD badge");
  menu.Key(SDLK_LEFT);
  library.StorePreferences();
  Check(options.prefs->level == 1, "Selector did not select NORMAL");
  auto normal = frame(25);
  Check(contains(normal, last_digit(1), 130, 845) &&
            contains(normal, last_digit(1), 142, 875),
        "NORMAL did not refresh the available song count");
  menu.Key(SDLK_RIGHT);
  library.StorePreferences();
  Check(options.prefs->level == 2, "Selector did not restore HARD");
  frame(26);
  menu.Key(SDLK_RETURN);
  check_digits(frame(44));
  frame(45, 605, true);
  frame(46, 605);
  library.StorePreferences();
  Check(options.prefs->level == 2 &&
            player::MenuProbe::PracticeStart(library) ==
                int(OggDuration(rom.Find(options.pv)->audio_path)) - 30,
        "Left practice arrow did not wrap to the last start time");
  // 普通态没有循环段。若按整个 12 帧入口循环，首尾会有两帧找不到箭头。
  for (int tick = 47; tick < 59; ++tick)
    Check(contains(frame(tick, 605), arrow, 370, 736),
          "Inactive start arrow blinked");
  frame(59, 784, true);
  frame(60, 784);
  library.StorePreferences();
  Check(options.prefs->level == 2 && menu.Page() == "start" && !library.Take() &&
            player::MenuProbe::PracticeStart(library) == 0,
        "Right practice arrow did not wrap to zero or changed difficulty");
  menu.Key(SDLK_ESCAPE);
  frame(80);
  // 此曲的滑动标志只属于 EX EXTREME，改变难度也不能唤醒滚动条。
  menu.Key(SDLK_RIGHT);
  menu.Key(SDLK_RIGHT);
  auto extra = frame(90);
  Check(contains(extra, slide, 218, 413) && thumb_top(extra) < 0,
        "EX EXTREME slide badge or difficulty-only scrollbar");
  menu.Key(SDLK_DOWN);
  auto first = frame(102);
  float y = thumb_top(first);
  Check(contains(first, track, 84, 663) && y >= 507 &&
            contains(first, last_digit(4), 130, 845),
        "Scrolling changed the result count or lost the thumb");
  menu.Key(SDLK_DOWN);
  float next = thumb_top(frame(103));
  Check(next > y && next - y < 3,
        "Consecutive navigation must translate a short scrollbar thumb");
  auto outgoing = frame(137);
  Check(contains(outgoing, track, 84, 663) && thumb_top(outgoing) < 0,
        "Scrollbar thumb must disappear before the track");
  Check(!contains(frame(148), track, 84, 663),
        "Settled selector retained the scrollbar");
  ImGui::DestroyContext(context);
}

void TestRomNavigation(const Rom& rom, const Options& defaults,
                       Scores& scores) {
  Options o = defaults;
  o.check = true;
  o.menu = "rom";
  o.pv = 832;
  o.prefs = std::make_shared<Preferences>(*defaults.prefs);
  auto& p = *o.prefs;
  p.selector_theme = 1;
  p.playlist = {832, 45, 203};
  {
    Library l(rom, o, scores);
    auto key = [&](SDL_Keycode k) { l.Key(k, false); };
    auto selected = [&] {
      l.StorePreferences();
      return p.pv;
    };
    key(SDLK_F1);
    key(SDLK_e);
    key(SDLK_DOWN);
    Check(selected() == 832 && p.favorites == std::vector<int>{832} &&
              p.playlist.size() == 3,
          "Favorites should be independent of the MV playlist");
    key(SDLK_F1);
    Check(selected() == 832 && p.favorites.empty() && p.playlist.size() == 3,
          "Last favorite lost selection");
    key(SDLK_b);
    key(SDLK_HOME);
    Check(selected() == 832 && p.selector_theme == 1,
          "Playlist starts in playback order and preserves BGM");
    key(SDLK_DOWN);
    Check(selected() == 45, "Playlist order is independent of PV number");
    key(SDLK_a);
    Check(selected() == 203, "Removing a song selects the next playlist item");
    key(SDLK_a);
    Check(selected() == 832,
          "Removing the last item preserves the previous selection");
    key(SDLK_a);
    Check(selected() == 832 && p.playlist.empty(),
          "Empty playlist filter returns to all songs");
    key(SDLK_DOWN);
    Check(selected() != 832,
          "All songs must be navigable after clearing the playlist filter");
  }
  p.playlist = {832, 45, 203};
  {
    Library l(rom, o, scores);
    RomMenu nav(l, true);
    nav.Key(SDLK_HOME);
    auto wheel = [&](float step) {
      Check(nav.Pointer(400, 300, step, false, false),
            "Unconsumed mouse wheel");
    };
    auto back = [&] {
      Check(nav.Pointer(400, 300, 0, false, true), "Unconsumed right click");
    };
    auto selected = [&] {
      l.StorePreferences();
      return p.pv;
    };
    // ROM 选曲按角色和读音排列。以实际列表的方向键顺序为准，不依赖挂载顺序。
    const int first = selected();
    nav.Key(SDLK_DOWN);
    const int second = selected();
    nav.Key(SDLK_DOWN);
    const int third = selected();
    Check(first != second && first != third && second != third,
          "Expected three different selector entries");
    nav.Key(SDLK_HOME);
    wheel(-2);
    Check(selected() == third, "Wheel must respect multiple detents");
    wheel(.25f);
    wheel(.25f);
    wheel(.25f);
    Check(selected() == third, "Trackpad substeps moved too early");
    wheel(.25f);
    Check(selected() == second, "Trackpad substeps lost");
    nav.Key(SDLK_RETURN);
    Check(nav.Page() == "start", "Enter must open start settings");
    back();
    Check(nav.Page() == "songs", "Right click closes the start window");
    back();
    Check(nav.Page() == "main", "Right click returns to main menu");
    wheel(-2);
    nav.Key(SDLK_RETURN);
    Check(nav.Page() == "playlist", "Main menu pointer navigation");
    Check(!nav.Pointer(50, 1045, 0, true, false),
          "Hidden footer button intercepted the playlist");
    nav.Key(SDLK_END);
    nav.Key(SDLK_a);
    l.StorePreferences();
    Check(p.playlist == std::vector<int>({832, 45}),
          "End and L3 must remove only the final item");
    nav.Key(SDLK_q);
    l.StorePreferences();
    Check(p.playlist == std::vector<int>({45, 832}),
          "Playlist move did not follow selected row");
    nav.Key(SDLK_INSERT);
    Check(nav.Page() == "songs", "Registration must enter the selector");
    nav.Key(SDLK_HOME);
    Check(selected() == first, "Registration changed the sort order");
    // 选取尚未入队的第一首，已有曲目应定位到原行，不会追加。
    for (int i = 0; i < 2 && (p.pv == 45 || p.pv == 832); ++i) {
      nav.Key(SDLK_DOWN);
      l.StorePreferences();
    }
    const auto added = p.pv;
    nav.Key(SDLK_RETURN);
    nav.Key(SDLK_RETURN);
    l.StorePreferences();
    Check(nav.Page() == "playlist" && !l.Take() &&
              p.playlist == std::vector<int>({45, 832, added}),
          "Registration must add the selected song without launching a show");
    back();
    Check(nav.Pointer(50, 1045, 0, true, false),
          "Main menu F7 target must consume clicks");
    RomMenu title(l, false);
    Check(title.Pointer(1800, 1045, 0, true, false) && title.Page() == "title",
          "Title F7 click leaked to confirm");
  }
  o.pv = 0;
  constexpr int unmounted = 999999;
  p.playlist = {45, unmounted, 832};
  for (bool accept : {false, true}) {
    Library l(rom, o, scores);
    auto key = [&](SDL_Keycode k) { l.Key(k, false); };
    key(SDLK_F4);
    Check(!l.Casting(), "Title must ignore the wardrobe shortcut");
    key(SDLK_RETURN);
    key(SDLK_DOWN);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    Check(l.MenuPage() == "playlist", "Expected playlist page");
    key(SDLK_F4);
    Check(!l.Casting(), "Playlist must ignore the wardrobe shortcut");
    l.Key(SDLK_DELETE, true);
    if (accept)
      key(SDLK_RIGHT);
    key(SDLK_RETURN);
    key(SDLK_RETURN);  // Held confirm must not launch a movie after cancelling.
    Check(!l.Take() && !l.quit,
          "Confirmation input leaked to the underlying menu");
    l.StorePreferences();
    const auto expected = accept ? std::vector<int>{unmounted}
                                 : std::vector<int>{45, unmounted, 832};
    Check(p.playlist == expected && p.cast_by_pv.at(45) == "MIK:002",
          "Clear confirmation damaged offline songs or cast");
  }
}

void Test(const fs::path& source, const fs::path& temporary) {
  auto rom = Rom::Open(source);
  Check(rom.Find(832) && rom.Find(45), "Required test songs missing");
  Options o;
  o.home = temporary;
  o.muted = true;
  o.prefs = std::make_shared<Preferences>();
  auto& p = *o.prefs;
  p.pv = 832;
  p.level = 0;
  p.menu = "rom";
  p.play_mode = 2;
  p.cast_by_pv = {{832, "MIK:001"}, {45, "MIK:002"}};
  p.cast = "RIN:001";
  p.music_volume = .17f;
  p.sfx_volume = .27f;
  p.stage_volume = .37f;
  p.voice_volume = .47f;
  p.auto_preview = false;
  p.playlist = {45, 832, 203};
  std::map<int, int> tracks;
  for (auto& s : rom.songs) {
    if (!s.vocal_files.empty() &&
        fs::is_regular_file(s.vocal_files.begin()->second))
      tracks[s.id] = 1;
    if (tracks.size() == 3)
      break;
  }
  p.track_by_pv = tracks;
  Scores scores(temporary / "scores.json");
  TestLiveCast(rom, o, scores);
  TestSavedCast(rom, o, scores);
  TestExitDirections(rom, o, scores);
  TestSelectorLayout(rom, o, scores);
  TestRomNavigation(rom, o, scores);
  TestLaunchRecovery(rom, o, scores);
  TestGalleryLifetime(rom, o, scores);
  TestMissingTrack(rom, o, scores);
  for (auto [id, track] : tracks)
    if (id != 45 && id != 832) {
      TestPartialMount(rom, o, scores, id);
      break;
    }
  {
    Library l(rom, o, scores);
    Check(l.MenuPage() == "title",
          "Restoring PV must preserve the title screen");
    l.Key(SDLK_RETURN, false);
    l.Key(SDLK_KP_ENTER, false);
    l.Key(SDLK_DOWN, false);
    l.Key(SDLK_ESCAPE, false);
    Check(l.MenuPage() == "title" && !l.quit,
          "Esc cancels pending confirmation without opening exit");
    l.StorePreferences();
    Check(p.pv == 832 && p.level == 0 && p.cast == "MIK:001" &&
              p.cast_by_pv.at(45) == "MIK:002",
          "Song selection");
    Check(p.track_by_pv == tracks && tracks.size() == 3,
          "Multiple track selections");
    CheckVolumes(p);
    Check(!p.auto_preview && p.play_mode == 2, "Preview and last mode");
    Check(p.playlist == std::vector<int>({45, 832, 203}), "Playlist");
    l.Key(SDLK_F7, false);
    l.StorePreferences();
    Check(p.menu == "imgui", "F7 selects ImGui");
    l.Key(SDLK_F7, false);
    l.StorePreferences();
    Check(p.menu == "rom" && l.MenuPage() == "songs", "F7 returns to selector");
    l.Key(SDLK_RETURN, false);
    l.Key(SDLK_KP_ENTER, false);
    l.Key(SDLK_g, false);
    l.Key(SDLK_ESCAPE, false);
    l.StorePreferences();
    Check(l.MenuPage() == "start" && !l.Take() && p.play_mode == 2,
          "Esc cancels launch and ignores buffered mode keys");
    l.Key(SDLK_ESCAPE, false);
    Check(l.MenuPage() == "songs", "Second Esc closes only the start window");
    l.Key(SDLK_SPACE, false);
    l.Key(SDLK_ESCAPE, false);
    Check(l.MenuPage() == "songs" && !l.Take(),
          "Reopening the closing window must not launch");
    l.ApplyPlayback(false, 2, -170);
    l.StorePreferences();
    Check(p.style == "ft" && p.branch == 2 && p.offset == -150,
          "Playback sync must clamp legacy timing at the original lower limit");
    l.ApplyPlayback(false, 2, 125);
    l.StorePreferences();
    Check(p.offset == 125, "Playback sync lost an in-range timing value");
    l.ApplyPlayback(false, std::nullopt, 125);
    l.StorePreferences();
    Check(p.branch == 2, "Playlist branch overwrote the next song's default");
    Check(p.Save(temporary / "preferences.json"), "Save preferences");
    for (int id : p.playlist) {
      l.Next();
      auto request = l.Take();
      Check(request && request->playlist && request->song.id == id,
            "Playlist order");
      l.ResumeMenu();
    }
    l.Next();
    Check(!l.Take(), "Playlist must stop at its end");
    l.StorePreferences();
    Check(p.playlist == std::vector<int>({45, 832, 203}),
          "Playback must not remove playlist entries");
  }
  p = Preferences::Load(temporary / "preferences.json");
  CheckVolumes(p);
  {
    Options menu = o;
    menu.check = true;
    menu.menu = "rom";
    Library l(rom, menu, scores);
    auto key = [&](SDL_Keycode k) { l.Key(k, false); };
    auto page = [&](std::string_view name) {
      Check(l.MenuPage() == name, "ROM subpage navigation");
    };
    page("title");
    key(SDLK_RETURN);
    page("main");
    key(SDLK_DOWN);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    page("playlist");
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    auto request = l.Take();
    Check(request && request->playlist && request->song.id == 832,
          "Playlist start position");
    l.ResumeMenu();
    page("playlist");
    key(SDLK_ESCAPE);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    page("gallery");
    key(SDLK_DOWN);
    key(SDLK_DOWN);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    page("theater");
    key(SDLK_ESCAPE);
    page("gallery");
    key(SDLK_ESCAPE);
    page("main");
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    page("content");
    key(SDLK_RETURN);
    page("songs");
    key(SDLK_ESCAPE);
    page("main");
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    page("options");
    key(SDLK_ESCAPE);
    page("main");
  }
  {
    Options check_menu = o;
    check_menu.check = true;
    check_menu.pv = 832;
    Library l(rom, check_menu, scores);
    RomMenu nav(l, true);
    nav.Key(SDLK_RETURN);
    nav.Key(SDLK_g);
    nav.Key(SDLK_DOWN);
    nav.Key(SDLK_RETURN);
    Check(nav.Page() == "start" && !l.Take(),
          "Selecting insurance must not start gameplay");
    nav.Key(SDLK_UP);
    nav.Key(SDLK_RETURN);
    auto play = l.Take();
    Check(play && play->mode == Mode::kRhythm && play->no_fail,
          "Insurance wrongly switched to practice");
    l.ResumeMenu();
    nav.Key(SDLK_RETURN);
    nav.Key(SDLK_t);
    nav.Key(SDLK_RETURN);
    auto practice = l.Take();
    Check(practice && practice->mode == Mode::kPractice && !practice->no_fail,
          "Practice inherited normal insurance");
  }
  o.pv = 45;
  o.difficulty = "HARD";
  o.cast = "LUK:003";
  o.mode = Mode::kPractice;
  {
    Library l(rom, o, scores);
    auto request = l.Take();
    Check(request && request->song.id == 45 && request->cast == "LUK:003" &&
              request->level == 2,
          "CLI precedence");
    l.ResumeMenu();
    l.StorePreferences();
    Check(p.pv == 45 && p.cast_by_pv.at(832) == "MIK:001" &&
              p.cast_by_pv.at(45) == "LUK:003",
          "Independent selections");
  }
  Check(!fs::exists(temporary / "scores.json"),
        "Navigation must not write scores");
  Check(!fs::exists(temporary / "menu-mode.txt"),
        "Unexpected legacy menu preference");
  std::cout
      << "Navigation: gallery lifetime, cancellation, retry, missing tracks, partial ROM remount, tracks, "
         "per-PV outfits, Live F2/F7 preview, missing outfit fallback, volumes, selector theme, ordered "
         "playlist, clear confirmation, ROM pointer and keyboard navigation, F7 and CLI overrides passed\n";
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 2)
    return 2;
  namespace fs = std::filesystem;
  auto temp =
      fs::current_path() /
      ("navigation-test-" +
       std::to_string(anydiva::Clock::now().time_since_epoch().count()));
  if (!fs::create_directory(temp))
    return 1;
  try {
    Test(argv[1], temp);
    fs::remove(temp / "preferences.json");
    fs::remove(temp);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
