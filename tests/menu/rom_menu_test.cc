#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>

#include <imgui.h>

#include "actors/costume.h"
#include "actors/shirt.h"
#include "menu/kana.h"
#include "menu/library.h"
#include "menu/library_catalog.h"
#include "menu/menu_locale.h"
#include "menu/rom_menu_art.h"
#include "menu/selector_groups.h"
#include "pipeline/pipeline.h"
#include "sprites/sprites_canvas.h"

namespace {
using namespace anydiva;

// 失败时向 CTest 报告具体控件，避免只留下页面切换异常。
void Check(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 仅分配 ImGui 的 CPU 字形表。无需打开窗口、初始化 bgfx、读取播放器存档或创建设备。
struct HeadlessMenu {
  ImGuiContext* context = ImGui::CreateContext();

  HeadlessMenu() {
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigInputTrickleEventQueue = false;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
  }

  ~HeadlessMenu() { ImGui::DestroyContext(context); }
};

// 原始图集的切换应同时发生在 AET 指令和纹理缓存中。比对预乘后的图块，避免只验证标签文字。
struct MenuFrameSample {
  std::uint64_t first = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t last{};
  std::vector<SceneImage> expected_images;
  std::vector<std::size_t> order;
  bool matched{};
  int alpha{};
  int right{}, top{};

  // 只在绘制帧内检查源纹理，切换语言之后不能保留 SceneImage 的指针。
  void Observe(const sprites::Draw& command) {
    const auto& image = *command.sprite.image;
    first = std::min(first, image.revision);
    last = std::max(last, image.revision);
    for (std::size_t i = 0; i < expected_images.size(); ++i) {
      const auto& expected = expected_images[i];
      if (image.width == expected.width && image.height == expected.height &&
          image.rgba == expected.rgba) {
        matched = true;
        order.push_back(i);
        alpha = command.alpha;
        right = command.sprite.right;
        top = command.sprite.top;
      }
    }
  }
};

struct Screen {
  float width, height, dpi;

  // SDL 鼠标坐标和 DisplaySize 都用逻辑像素。物理像素只通过 FramebufferScale 传入。
  ImVec2 Project(float x, float y) const {
    const float scale = std::min(width / 1920.f, height / 1080.f);
    return {width * .5f + (x - 960) * scale, height * .5f + (y - 540) * scale};
  }

  // 模拟一帧真实 ImGui 事件并检查原始菜单图块。所有命令在下一帧前完成检查。
  bool Frame(RomMenu& menu, ImVec2 mouse, bool pressed = false, int button = 0,
             MenuFrameSample* sample = nullptr) const {
    auto& io = ImGui::GetIO();
    io.DisplaySize = {width, height};
    io.DisplayFramebufferScale = {dpi, dpi};
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(button, pressed);
    ImGui::NewFrame();
    auto output = menu.Compose(PipelineSettings{}, 0);
    Check(!output.draws.empty(), "Empty menu AET batch");
    for (const auto& cmd : output.draws) {
      auto& q = cmd.sprite;
      Check(q.image && q.Visible() && q.left >= 0 &&
                q.right <= sprites::kScreenW && q.top >= 0 &&
                q.bottom <= sprites::kScreenH,
            "Unbound or unclipped menu draw");
      if (sample)
        sample->Observe(cmd);
    }
    ImGui::Render();
    // 纯 ImGui 辅助窗口的首次布局帧只测量自适应尺寸，原始 AET 页面始终绘制按键提示。
    auto page = menu.Page();
    if (page == "title" || page == "main" || page == "songs" || page == "start")
      Check(ImGui::GetDrawData()->TotalVtxCount > 0,
            "Menu keyboard labels missing");
    return output.switch_menu;
  }

  // 按下和释放分帧送入，检查切换请求不会在抬键帧重复触发。
  bool Click(RomMenu& menu, float x, float y, int button = 0) const {
    auto mouse = Project(x, y);
    bool swap = Frame(menu, mouse, true, button);
    Check(!Frame(menu, mouse, false, button),
          "Menu switch repeated after release");
    return swap;
  }
};

// 仅构造内存偏好，禁止菜单试听和用户存档写入。PV832 覆盖单人阵容和四个可选难度。
Options MakeOptions(const fs::path& temporary, int pv = 832) {
  Options o;
  o.home = temporary;
  o.pv = pv;
  o.check = o.muted = true;
  o.menu = "rom";
  o.prefs = std::make_shared<Preferences>();
  o.prefs->pv = pv;
  o.prefs->menu = "rom";
  o.prefs->level = 3;
  o.prefs->auto_preview = false;
  o.prefs->writable = false;
  return o;
}

// 6F2DB9 在确认演奏时清除当前谱面标志。不能在浏览、取消、MV 和练习时提前清除。
void NewChartHistory(const Rom& rom, Scores& scores,
                     const fs::path& temporary) {
  auto o = MakeOptions(temporary, 272);
  o.prefs->level = 2;
  for (auto mode : {SDLK_v, SDLK_t, SDLK_g}) {
    Library library(rom, o, scores);
    library.Key(SDLK_RETURN, false);
    library.Key(SDLK_ESCAPE, false);
    library.StorePreferences();
    Check(o.prefs->started_charts.empty(), "Cancelled start changed NEW");
    library.Key(SDLK_RETURN, false);
    library.Key(mode, false);
    library.Key(SDLK_RETURN, false);
    auto request = library.Take();
    Check(request && request->song.id == 272,
          "Expected confirmed chart request");
    library.StorePreferences();
    if (mode == SDLK_g)
      Check(o.prefs->started_charts.at(272) == (1 << 2),
            "NEW changed the wrong difficulty");
    else
      Check(o.prefs->started_charts.empty(), "MV or practice cleared NEW");
  }
}

// 7344 的角色页先按首位角色分类，组内按读音排列。翻页不应改变选择的难度。
void PerformerSelector(const Rom& rom, Scores& scores,
                       const fs::path& temporary) {
  Song sample;
  sample.charts.resize(2);
  sample.charts[0].exists = true;
  Check(catalog::StandardSelection(sample),
        "Unknown chart version should be selectable");
  sample.charts[0].version = 0;
  Check(!catalog::StandardSelection(sample), "Only version zero");
  sample.mod_definition = true;
  sample.audio_path = "song.ogg";
  Check(catalog::StandardSelection(sample), "Mod chart with version zero");
  sample.audio_path.clear();
  Check(!catalog::StandardSelection(sample), "Mod without audio");
  sample.mod_definition = false;
  sample.charts[1].exists = true;
  sample.charts[1].version = 1;
  Check(catalog::StandardSelection(sample), "Mixed chart versions");
  sample.tutorial = true;
  Check(!catalog::StandardSelection(sample), "Tutorial in regular selection");
  auto o = MakeOptions(temporary, 272);
  o.prefs->level = 2;
  Library library(rom, o, scores);
  library.Key(SDLK_UP, false);
  library.Key(SDLK_UP, false);
  for (int id : {251, 4, 272, 265, 24, 209, 6}) {
    library.StorePreferences();
    Check(o.prefs->pv == id && o.prefs->level == 2,
          "Original GPU 7344 performer order");
    library.Key(SDLK_DOWN, false);
  }
  // 录屏 224–230 s，NORMAL 删除缺谱的两首，焦点仍在同一首，下一行保留读音顺序。
  auto normal = MakeOptions(temporary, 272);
  normal.prefs->level = 2;
  Library filtered(rom, normal, scores);
  filtered.Key(SDLK_LEFT, false);
  filtered.Key(SDLK_UP, false);
  for (int id : {251, 272, 265, 24, 209, 39}) {
    filtered.StorePreferences();
    Check(normal.prefs->pv == id && normal.prefs->level == 1,
          "NORMAL list included an unavailable chart or changed difficulty");
    filtered.Key(SDLK_DOWN, false);
  }
}

// 原版 4B8D77 / 4B93D3 有任意一种替代资源就开放第三行。
// 通过实际按键提交请求，检查原歌、默认场表、声音和演奏模式彼此隔离。
void ChangeVideo(const Rom& rom, Scores& scores, const fs::path& temporary) {
  for (int id : {29, 30}) {
    auto options = MakeOptions(temporary, id);
    const auto* original = rom.Find(id);
    const auto* chart = catalog::FindChart(original, options.prefs->level);
    Check(chart && original->HasAlternateVideo(*chart),
          "ROM alternate field did not enable Change Video");
    const auto stages = original->fields;
    Library library(rom, options, scores);
    const auto key = [&](SDL_Keycode k) { library.Key(k, false); };
    key(SDLK_v);
    key(SDLK_UP);
    key(SDLK_RIGHT);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    auto alternate = library.Take();
    Check(
        alternate && alternate->mode == Mode::kMovie &&
            alternate->song.id == id &&
            alternate->song.audio_path == original->audio_path &&
            alternate->song.Choose()->path == chart->path &&
            alternate->song.fields.at(1) ==
                (id == 29 ? "STGNS084_SNOW" : "STGNS087"),
        "Change Video did not switch the stage or changed the underlying song");
    if (id == 29)
      Check(alternate->song.fields.at(2) == stages.at(2) &&
                alternate->song.field_auth.at(2).at(0) == "STGPV067S01_EFF_001",
            "Alternative effect lost its original stage");
    library.ResumeMenu();
    key(SDLK_v);
    key(SDLK_g);
    key(SDLK_RETURN);
    auto play = library.Take();
    Check(play && play->mode == Mode::kRhythm && play->song.fields == stages,
          "Movie-only selection leaked into rhythm play");
    library.ResumeMenu();
    key(SDLK_v);
    key(SDLK_UP);
    key(SDLK_LEFT);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    auto restored = library.Take();
    Check(restored && restored->mode == Mode::kMovie &&
              restored->song.fields == stages &&
              restored->song.field_auth == original->field_auth &&
              original->fields == stages && alternate->song.fields != stages,
          "Alternative request or ROM catalog was mutated while restoring");
    // 6F80A9 在普通演奏第三行优先显示更换 PV。练习第三行仍是歌者。
    library.ResumeMenu();
    key(SDLK_g);
    key(SDLK_UP);
    key(SDLK_RIGHT);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    play = library.Take();
    Check(play && play->mode == Mode::kRhythm &&
              play->song.fields == alternate->song.fields,
          "Rhythm third row did not select the alternate scene");
    library.ResumeMenu();
    key(SDLK_RETURN);
    key(SDLK_t);
    key(SDLK_RETURN);
    auto practice = library.Take();
    Check(practice && practice->mode == Mode::kPractice &&
              practice->song.fields == stages,
          "Rhythm alternate scene leaked into practice");
  }

  // 列表的 length 不代表有效内容。替代整组时不要保留原来的第二个槽。
  Song sample;
  Chart chart;
  chart.exists = true;
  chart.label = "NORMAL";
  chart.field_length = 2;
  chart.field_overrides[2] = {{"stage", "BASE"},
                              {"auth_3d_list.0", "A"},
                              {"auth_3d_list.1", "B"},
                              {"ex_auth_3d_list.length", "1"}};
  chart.field_overrides[3]["ex_stage"] = "OUTSIDE";
  Check(!sample.HasAlternateVideo(chart), "Empty or out-of-range alternative");
  chart.field_overrides[2]["ex_auth_3d_list.0"] = "C";
  sample.charts.push_back(chart);
  sample.field_data = chart.field_overrides;
  sample.field_length = chart.field_length;
  const auto variant = sample.ForChart(chart, true);
  Check(variant.field_auth.at(2) == SlotNames{{0, "C"}} &&
            variant.fields.at(2) == "BASE" && !variant.fields.contains(3),
        "Alternative animation slots merged with the original set");
}

// 6F81FF 和 6F8AF4。起点只属于当前歌曲的练习，取消设置不会丢失同曲起点。
void PracticeStart(const Rom& rom, Scores& scores, const fs::path& temporary) {
  auto o = MakeOptions(temporary);
  o.prefs->play_mode = 2;
  Library library(rom, o, scores);
  auto key = [&](SDL_Keycode code) { library.Key(code, false); };
  auto launch = [&](int expected) {
    key(SDLK_RETURN);
    auto request = library.Take();
    Check(request && request->mode == Mode::kPractice &&
              request->level == 3 && request->start == expected,
          "Incorrect practice start time or difficulty");
    library.ResumeMenu();
  };
  key(SDLK_RETURN);
  key(SDLK_DOWN);
  key(SDLK_LEFT);
  key(SDLK_PAGEDOWN);
  key(SDLK_UP);
  launch(int(OggDuration(rom.Find(o.pv)->audio_path)) - 30);
  key(SDLK_RETURN);
  key(SDLK_DOWN);
  key(SDLK_RIGHT);
  key(SDLK_PAGEUP);
  key(SDLK_PAGEDOWN);
  key(SDLK_RIGHT);
  key(SDLK_ESCAPE);
  key(SDLK_RETURN);
  launch(11);
  key(SDLK_v);
  key(SDLK_RETURN);
  auto movie = library.Take();
  Check(movie && movie->mode == Mode::kMovie && movie->start == 0,
        "Practice start leaked into movie");
  library.ResumeMenu();
  key(SDLK_DOWN);
  key(SDLK_UP);
  key(SDLK_RETURN);
  key(SDLK_t);
  launch(0);
}

// 6F8B74 登记的最后一行只有在没有替代 PV 时才切换 401–405 的两张谱面。
void RegisterVersion(const Rom& rom, Scores& scores, const fs::path& temporary) {
  for (int id : {401, 29}) {
    auto o = MakeOptions(temporary, id);
    const int level = id == 401 ? 1 : 3;
    o.prefs->level = level;
    Library library(rom, o, scores);
    auto key = [&](SDL_Keycode code) { library.Key(code, false); };
    key(SDLK_ESCAPE);
    key(SDLK_DOWN);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    key(SDLK_INSERT);
    key(SDLK_RETURN);
    key(SDLK_UP);
    key(SDLK_RIGHT);
    key(SDLK_DOWN);
    // PV401 在设置页往返保留 HARD，PV029 在选人页往返保留替代场景。
    key(id == 401 ? SDLK_o : SDLK_r);
    Check(library.MenuPage() == (id == 401 ? "options" : "custom"),
          "Registration did not open the requested subpage");
    key(SDLK_ESCAPE);
    Check(library.MenuPage() == "start", "Registration did not resume");
    key(SDLK_RETURN);
    library.StorePreferences();
    Check(library.MenuPage() == "playlist" && o.prefs->level == level &&
              o.prefs->playlist == std::vector<int>{id},
          "Registration changed the selector or playlist");
    key(SDLK_RETURN);
    auto request = library.Take();
    Check(request && request->playlist && request->song.id == id,
          "Registered song did not launch");
    if (id == 401)
      Check(request->level == 2 && request->song.Choose() &&
                request->song.Choose()->label == "HARD",
            "Returning from options lost the registered difficulty");
    else
      Check(request->song.fields.at(1) == "STGNS084_SNOW",
            "Returning from custom lost the registered alternate scene");
  }
}

// 原始 4.5 s 三个 PV 选项都禁用，230 s 打歌则跳过最后一行。
// 验证选择、偏好和演出请求使用同一份修改器，并覆盖页眉键帽的实际分派。
void StartSettings(const Rom& rom, Scores& scores, const fs::path& temporary) {
  auto o = MakeOptions(temporary, 272);
  auto& p = *o.prefs;
  p.offsets_by_pv = {{272, -72}, {268, 149}};
  p.rhythm_display.assist = false;
  p.level = 2;
  p.play_mode = 1;
  Library library(rom, o, scores);
  auto key = [&](SDL_Keycode code) {
    library.Key(code, false);
    library.StorePreferences();
  };
  key(SDLK_RETURN);
  auto style = p.style;
  key(SDLK_F2);
  Check(p.style == style && library.MenuPage() == "start",
        "Start F2 changed style");
  key(SDLK_F3);
  Check(p.style != style && !library.Casting(), "Start F3 opened wardrobe");
  key(SDLK_UP);
  key(SDLK_LEFT);
  Check(p.play_mode == 0 && p.level == 2, "Disabled MV row took focus");
  key(SDLK_UP);
  key(SDLK_LEFT);
  Check(p.rhythm_display.modifier == 3, "Modifier reverse wrap");
  for (int expected = 0; expected <= 2; ++expected) {
    key(SDLK_RIGHT);
    Check(p.rhythm_display.modifier == expected, "Modifier order");
  }
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  auto request = library.Take();
  Check(request && request->mode == Mode::kRhythm &&
            request->rhythm_display.modifier == 2,
        "Confirmed modifier missing from playback");
  library.ApplyRhythm(272, -999, true);
  library.StorePreferences();
  Check(request->song_offset == -72 && !request->rhythm_display.assist &&
            p.offsets_by_pv.at(272) == -150 && p.offsets_by_pv.at(268) == 149 &&
            p.rhythm_display.assist,
        "Playback timing snapshot changed with the library");
  library.ApplyRhythm(272, 0, false);
  library.StorePreferences();
  Check(!p.offsets_by_pv.contains(272) && library.SongOffset(272) == 0 &&
            p.offsets_by_pv.at(268) == 149 && !p.rhythm_display.assist,
        "Resetting one song affected other entries");

  // 230 s 的 F2 和双向切换键在同一行。指针移出选项后不能丢失当前焦点。
  auto click_options = MakeOptions(temporary, 272);
  click_options.prefs->level = 1;
  click_options.prefs->play_mode = 0;
  Library click_library(rom, click_options, scores);
  RomMenu menu(click_library, true, "cn");
  const Screen screen{1920, 1080, 1};
  menu.Key(SDLK_RETURN);
  menu.Key(SDLK_UP);
  screen.Click(menu, 1360, 1048);
  click_library.StorePreferences();
  Check(click_options.prefs->rhythm_display.modifier == 3,
        "Left footer arrow did not adjust the focused modifier");
  screen.Click(menu, 1420, 1048);
  click_library.StorePreferences();
  Check(click_options.prefs->rhythm_display.modifier == 0,
        "Right footer arrow did not adjust the focused modifier");
}

// 录屏 2.783–3.250 s，先平移行、等待封面资源，再重叠两组 AET。
// 通过实际提交的封面图块检查快速折返时不会短暂绘制途经曲目的大图。
void SongArtTiming(const Rom& rom, Scores& scores, const fs::path& temporary) {
  auto o = MakeOptions(temporary, 4);
  o.prefs->level = 2;
  Library library(rom, o, scores);
  library.SetMenuFrame(0);
  RomMenu menu(library, true);
  const Screen screen{1920, 1080, 1};
  MenuFrameSample sample;
  for (auto id : {4, 272, 265}) {
    const auto code = sprites::PvCode(id);
    auto jacket =
        sprites::Load(rom.root, "sel_pv" + code).at("song_jk" + code).Decode();
    sprites::Premultiply(jacket, sprites::Pixels::kColor);
    sample.expected_images.push_back(std::move(jacket));
  }
  auto draw = [&](int frame) {
    sample.order.clear();
    library.SetMenuFrame(frame);
    screen.Frame(menu, screen.Project(960, 540), false, 0, &sample);
  };
  auto has = [&](std::size_t i) {
    return std::find(sample.order.begin(), sample.order.end(), i) !=
           sample.order.end();
  };
  draw(0);
  draw(30);
  Check(has(0), "Missing initial jacket");
  menu.Key(SDLK_DOWN);
  draw(32);
  draw(42);
  Check(has(0) && !has(1), "Jacket changed before the row settled");
  draw(48);
  Check(has(0) && has(1), "Missing jacket crossfade");
  draw(55);
  Check(!has(0) && has(1), "Old jacket survived the transition");
  menu.Key(SDLK_DOWN);
  draw(57);
  menu.Key(SDLK_UP);
  for (int frame : {59, 69, 75, 90}) {
    draw(frame);
    Check(has(1) && !has(2), "Transient jacket during rapid reversal");
  }
}

// 以 20261224_154132 的 10220 帧复核「深海少女」前后的读音顺序。
// 验证点击、键盘切组和收藏走不同类别，曲名本身仍显示原字形。
void KanaSelector(const Rom& rom, Scores& scores, const fs::path& temporary) {
  Check(kana::Group("ガラス") == 2 && kana::Group("ぱ") == 6 &&
            kana::Group("わ") == 10,
        "Kana group boundaries");
  Check(!kana::Group("") && !kana::Group("ABC") && !kana::Group("\xff"),
        "Unknown title reading");
  Check(!kana::Less("が", "か") && !kana::Less("か", "が") &&
            kana::Less("しーく", "しん"),
        "Voicing and long vowel comparison");
  auto o = MakeOptions(temporary, 219);
  o.prefs->favorites = {219};
  Library library(rom, o, scores);
  RomMenu menu(library, true);
  const Screen screen{1920, 1080, 1};
  auto current = [&] {
    library.StorePreferences();
    return o.prefs->pv;
  };
  menu.Key(SDLK_f);
  Check(current() == 219, "Changing the sort order moved the selection");
  for (int n = 0; n < 3; ++n)
    menu.Key(SDLK_UP);
  for (int pv : {417, 218, 234, 219, 238, 408, 247, 642}) {
    Check(current() == pv, "Original GPU 10220 song order");
    menu.Key(SDLK_DOWN);
  }
  screen.Frame(menu, screen.Project(960, 540));
  screen.Click(menu, 246, 60);
  menu.Key(SDLK_HOME);
  Check(kana::Group(rom.Find(current())->reading) == 3,
        "Kana tab did not filter by reading");
  menu.Key(SDLK_e);
  Check(kana::Group(rom.Find(current())->reading) == 4,
        "Kana keyboard tab order");
  for (int n = 0; n < 8; ++n)
    menu.Key(SDLK_e);
  Check(current() == 219, "Favorite tab after the tenth kana group");
  menu.Key(SDLK_e);
  Check(kana::Group(rom.Find(current())->reading) == 1,
        "Kana tab did not wrap");
}

// 按真实曲库统计第一个有歌的分组。空成绩组应跳过，换难度不沿用旧的星级筛选。
void ChartSelector(const Rom& rom, Scores& scores, const fs::path& temporary) {
  namespace groups = anydiva::selector;
  Check(groups::Stars(3).Tile(2) == "sort_ext_lv6_5" &&
            groups::Stars(1).Tile(8) == "sort_nml_lv6_5",
        "Half-star slot labels");
  Best best{1000, 100, "PERFECT"};
  Check(groups::Grade(nullptr) == 1 && groups::Grade(&best) == 5,
        "Result group limits");
  auto o = MakeOptions(temporary);
  Library library(rom, o, scores);
  RomMenu menu(library, true);
  const Screen screen{1920, 1080, 1};
  auto selected = [&] {
    library.StorePreferences();
    return rom.Find(o.prefs->pv);
  };
  for (int i = 0; i < 4; ++i)
    menu.Key(SDLK_f);
  Check(selected()->id == 832 && o.prefs->level == 3,
        "Switching to stars moved the selection");
  int first = 21;
  for (const auto& song : rom.songs) {
    if (song.tutorial)
      continue;
    int value = groups::HalfStars(catalog::FindChart(&song, 3));
    if (value)
      first = std::min(first, value);
  }
  menu.Key(SDLK_e);
  screen.Frame(menu, screen.Project(960, 540));
  menu.Key(SDLK_END);
  Check(first <= 20 &&
            groups::HalfStars(catalog::FindChart(selected(), 3)) == first,
        "First populated star group");
  menu.Key(SDLK_LEFT);
  auto changed = selected();
  Check(o.prefs->level != 3 && catalog::FindChart(changed, o.prefs->level),
        "Difficulty change in star view");
  menu.Key(SDLK_f);
  menu.Key(SDLK_e);
  screen.Frame(menu, screen.Project(960, 540));
  menu.Key(SDLK_END);
  auto unplayed = selected();
  Check(!unplayed->tutorial &&
            catalog::FindChart(unplayed, o.prefs->level) != nullptr,
        "No-chart entry in result group");
  menu.Key(SDLK_e);
  menu.Key(SDLK_f);
  menu.Key(SDLK_HOME);
  // 离开成绩页回到角色排序，不能再假设编号最小的曲目排在首位。
  std::set<int> available;
  for (size_t i = 0; i < rom.songs.size(); ++i) {
    available.insert(selected()->id);
    menu.Key(SDLK_DOWN);
  }
  Check(available.size() ==
            size_t(std::count_if(rom.songs.begin(), rom.songs.end(),
                                 catalog::StandardSelection)),
        "Result view did not release its filter");
}

// 模拟一次未通关组中的结算。仅操作本次临时目录，检查新成绩使排序和可用页签
// 同时生效，以及取消演出时不会清空仍然匹配的成绩分组。
void GradeAfterPlay(const Rom& rom, const fs::path& temporary) {
  const auto file = temporary / "grade-sort.json";
  Scores scores(file);
  auto o = MakeOptions(temporary, 272);
  o.prefs->level = 2;
  Library library(rom, o, scores);
  auto key = [&](SDL_Keycode code) { library.Key(code, false); };
  auto current = [&]() {
    library.StorePreferences();
    return o.prefs->pv;
  };
  for (int i = 0; i < selector::kByGrade; ++i)
    key(SDLK_t);
  key(SDLK_e);  // 无通关记录
  Check(current() == 272, "Initial grade group changed the selected PV");
  key(SDLK_g);
  key(SDLK_RETURN);
  auto request = library.Take();
  Check(request && request->mode == Mode::kRhythm && request->level == 2,
        "Missing rhythm launch from grade filter");
  Check(scores.Save(request->song.id, request->level, {500, 100, "PERFECT"}),
        "Temporary grade fixture");
  library.ResumeMenu();
  Check(current() == 272, "Updated grade lost the selection");
  key(SDLK_HOME);
  Check(current() != 272, "Old grade filter was not released");
  key(SDLK_END);
  Check(current() == 272, "Updated grade did not reorder the list");
  key(SDLK_q);  // 从全部切到唯一一条 PERFECT。
  key(SDLK_RETURN);
  key(SDLK_RETURN);
  key(SDLK_ESCAPE);  // 取消刚提交的请求，最高分保持不变。
  key(SDLK_HOME);
  Check(current() == 272 && !library.Take(),
        "Cancelled play lost grade filter");
  fs::remove(file);
}

// 同一画幅中按先后顺序验证底行、缩略图、难度、返回和换人。相对位移从同一首歌开始。
void SongSelector(const Rom& rom, Scores& scores, const fs::path& temporary,
                  const Screen& screen) {
  auto o = MakeOptions(temporary);
  auto& p = *o.prefs;
  Library library(rom, o, scores);
  RomMenu menu(library, true);
  auto selected = [&] {
    library.StorePreferences();
    return p.pv;
  };
  screen.Frame(menu, screen.Project(960, 540));
  Check(selected() == 832 && p.level == 3, "ROM selector initial slot");
  // 末行 y=897 仍处于列表裁剪区，不能落在 NORMAL 难度上。
  for (int i = 0; i < 4; ++i)
    menu.Key(SDLK_DOWN);
  auto row9 = selected();
  for (int i = 0; i < 4; ++i)
    menu.Key(SDLK_UP);
  screen.Click(menu, 378, 897);
  Check(row9 != 832 && selected() == row9 && p.level == 3,
        "Last row selected a difficulty tab");

  // 普通行缩略图的左侧超出底板，但与键盘向下一行等价。
  for (int i = 0; i < 4; ++i)
    menu.Key(SDLK_UP);
  menu.Key(SDLK_DOWN);
  auto row6 = selected();
  menu.Key(SDLK_UP);
  screen.Click(menu, 60, 522);
  Check(row6 != 832 && selected() == row6, "Thumbnail did not select its row");
  menu.Key(SDLK_UP);
  screen.Click(menu, 378, 912);
  Check(selected() == 832 && p.level == 3,
        "Gap below clipped list received a click");

  // 非选中标签在 5 段动画中横向移动，当前选中图块的透明边不能遮挡其他标签。
  auto choose = [&](float x, int level) {
    screen.Click(menu, x, 954);
    Check(selected() == 832 && p.level == level && menu.Page() == "songs",
          "AET difficulty tab mismatch");
  };
  choose(378, 1);
  choose(184, 0);
  choose(722, 2);
  choose(916, 3);
  choose(1109, 3);  // 此曲没有 EX EXTREME。
  screen.Click(menu, 53, 955);
  Check(selected() == 832 && p.level == 2,
        "Left keycap did not decrease difficulty");
  menu.Key(SDLK_RIGHT);
  Check(selected() == 832 && p.level == 3,
        "Keyboard no longer matched the level keycap");

  // 角色头像上沿与大封面重叠。头像进入 ROM 自定义，F4 保留 ImGui 快捷编辑器。
  auto cast = [&](float x, float y, std::string_view page) {
    screen.Click(menu, x, y);
    if (y == 740) {
      Check(!library.Casting() && menu.Page() == "custom",
            "Portrait did not open ROM custom");
      menu.Key(SDLK_ESCAPE);
      Check(menu.Page() == page,
            "Closing ROM custom did not restore source page");
      return;
    }
    Check(library.Casting() && menu.Page() == page,
          "Cast or wardrobe click fell through to jacket");
    library.EndLivePreview();
  };
  screen.Click(menu, 1516, 740);
  Check(!library.Casting() && menu.Page() == "start",
        "Single cast received a group-only portrait click");
  menu.Key(SDLK_ESCAPE);
  cast(1678, 740, "songs");
  cast(1866, 888, "songs");
  screen.Click(menu, 310, 1048);
  Check(!library.Casting(), "Invisible shortcut in blank footer");
  Check(selected() == 832 && p.cast.empty(),
        "Opening the cast editor changed a saved costume");

  // 原版 7344 的 F2 只打开帮助，F3 切换风格。点击风格按钮不能同时关闭开始设置。
  auto style = p.style;
  screen.Click(menu, 1257, 60);
  Check(selected() == 832 && p.style != style,
        "Song selector F3 keycap did not toggle style");
  library.Key(SDLK_F2, false);
  Check(selected() == 832 && p.style != style, "F2 help changed style");
  library.Key(SDLK_F3, false);
  Check(selected() == 832 && p.style == style,
        "F3 keyboard and keycap disagreed");
  screen.Click(menu, 1580, 435);
  Check(menu.Page() == "start", "Jacket must open start settings");
  screen.Click(menu, 1383, 60);
  Check(selected() == 832 && p.style != style && menu.Page() == "start",
        "Style click closed start settings");
  cast(1678, 740, "start");
  cast(1866, 888, "start");
  screen.Click(menu, 310, 1048);
  screen.Click(menu, 490, 1048);
  Check(!library.Casting() && menu.Page() == "start",
        "Invisible start shortcut intercepted the pointer");
  screen.Click(menu, 700, 400, 1);
  Check(menu.Page() == "songs", "Right mouse click did not return to selector");
  menu.Key(SDLK_RETURN);
  Check(menu.Page() == "start", "Keyboard Enter and jacket click disagreed");
  menu.Key(SDLK_ESCAPE);
  Check(menu.Page() == "songs", "Escape and right mouse click disagreed");

  // 超宽或竖屏黑边、异常鼠标坐标都不能触发底栏、返回或改变滚轮余量。
  if (screen.width * 9 != screen.height * 16) {
    Check(!screen.Frame(menu, {0, 0}, true, 1),
          "Letterbox click switched menu");
    screen.Frame(menu, {0, 0}, false, 1);
    Check(menu.Page() == "songs", "Letterbox click closed the selector");
  }
  Check(
      menu.Pointer(std::numeric_limits<float>::quiet_NaN(), 60, 0, true, false),
      "Nonfinite mouse position");
  Check(menu.Pointer(500, 500, std::numeric_limits<float>::infinity(), false,
                     false),
        "Nonfinite wheel");
  Check(selected() == 832 && menu.Page() == "songs",
        "Invalid pointer input changed selection");
  Check(!screen.Click(menu, 95, 1048) && menu.Page() == "songs",
        "Invisible ImGui shortcut in selector footer");
}

// PV268 的六人卡片两端高于底板。切换人数后命中必须跟随 AET 中 59 帧的头像位置。
void GroupCard(const Rom& rom, Scores& scores, const fs::path& temporary,
               const Screen& screen) {
  auto o = MakeOptions(temporary, 268);
  Library library(rom, o, scores);
  RomMenu menu(library, true);
  screen.Frame(menu, screen.Project(960, 540));
  library.StorePreferences();
  Check(o.prefs->pv == 268, "Group cast selection unavailable");
  for (float x : {1516.f, 1582.f, 1645.f, 1710.f, 1771.f, 1836.f}) {
    screen.Click(menu, x, 740);
    Check(!library.Casting() && menu.Page() == "custom",
          "Group cast portrait missed");
    menu.Key(SDLK_ESCAPE);
  }
}

// 录屏 444–445 秒中两个位置都标歌者 1。用实际图块检查主副衣装、参演编号
// 及选装行的菱形标记，点击副衣装后只允许改变该位置的保存串。
void CustomRoles(const Rom& rom, Scores& scores, const fs::path& temporary) {
  enum Tile : size_t {
    kVocal,
    kGuest,
    kOne,
    kTwo,
    kMain,
    kSub,
    kVocalMark,
    kGuestMark
  };

  MenuLocale locale(rom, "cn");
  MenuFrameSample sample;
  locale.OpenPair("nswgam_custom", [&](const Rom& source) {
    auto atlas = sprites::Load(source.root, "nswgam_custom");
    for (auto tile : {"chara_base_main", "chara_base_sub", "chara_num_01",
                      "chara_num_02", "chara_main", "chara_sub",
                      "item_mdl_icon_v01", "item_mdl_icon_g01"}) {
      auto image = atlas.at(tile).Decode();
      sprites::Premultiply(image, sprites::Pixels::kColor);
      sample.expected_images.push_back(std::move(image));
    }
  });
  Screen screen{1920, 1080, 1};
  for (int pv : {51, 84, 268, 727}) {
    auto o = MakeOptions(temporary, pv);
    if (pv == 51)
      o.prefs->cast_by_pv[pv] = "MIK:001,MIK:001";
    Library library(rom, o, scores);
    RomMenu menu(library, true, "cn");
    auto draw = [&] {
      sample.order.clear();
      screen.Frame(menu, screen.Project(960, 540), false, 0, &sample);
      Check(library.error.empty() && menu.Page() == "custom",
            "Cannot inspect custom role badges");
    };
    auto count = [&](Tile tile) {
      return std::count(sample.order.begin(), sample.order.end(), tile);
    };
    menu.Key(SDLK_r);
    draw();
    if (pv == 51) {
      Check(sample.order ==
                std::vector<size_t>{kVocal, kOne, kSub, kVocal, kOne, kMain},
            "Default costume pair did not share vocal 1");
      screen.Click(menu, 695, 620);
      draw();
      Check(!sample.order.empty() && sample.order.back() == kSub,
            "Clicking the secondary costume did not move it to the center");
    } else if (pv == 84) {
      Check(count(kVocal) == 1 && count(kGuest) == 1 && count(kOne) == 2 &&
                !count(kMain) && !count(kSub),
            "Guest 1 and vocal 1 were treated as a costume pair");
      screen.Click(menu, 662, 364);
    } else if (pv == 268) {
      menu.Key(SDLK_6);
      draw();
      Check(count(kOne) == 6 && count(kMain) == 1 && count(kSub) == 5 &&
                sample.order.back() == kSub,
            "The sixth physical position lost the vocal 1 secondary badge");
    } else {
      menu.Key(SDLK_4);
      draw();
      Check(count(kOne) == 2 && count(kTwo) == 2 && count(kMain) == 2 &&
                count(kSub) == 2,
            "Explicit pseudo_same_id did not preserve the two vocal pairs");
    }
    menu.Key(SDLK_RETURN);
    draw();
    Check(count(pv == 84 ? kGuestMark : kVocalMark) == 1 &&
              sample.order.back() == (pv == 727 ? kTwo : kOne),
          "The costume list mark did not follow the selected performer");
    if (pv == 51) {
      menu.Key(SDLK_DOWN);
      menu.Key(SDLK_RETURN);
      menu.Key(SDLK_RETURN);
      draw();
      library.StorePreferences();
      Check(o.prefs->cast_by_pv.at(pv).starts_with("MIK:001,RIN:") &&
                count(kOne) == 3 && count(kSub) == 1,
            "Equipping another character changed the secondary role identity");
    }
  }
}

// 用真实双槽以上曲目验证每曲偏好。确认前允许预览和放弃，恢复位置不得清空其余人的替换串。
void Customize(const Rom& rom, Scores& scores, const fs::path& temporary) {
  auto o = MakeOptions(temporary, 268);
  auto& prefs = *o.prefs;
  prefs.cast_by_pv[268] = "MIK:001,MIK:001";
  Library library(rom, o, scores);
  RomMenu menu(library, true, "cn");
  Screen screen{1920, 1080, 1};
  auto draw = [&] {
    screen.Frame(menu, screen.Project(960, 540));
    Check(library.error.empty(), "ROM custom menu error");
  };
  auto saved = [&] {
    library.StorePreferences();
    return prefs.cast_by_pv.at(268);
  };
  auto key = [&](SDL_Keycode k) {
    menu.Key(k);
    draw();
  };
  key(SDLK_r);
  Check(menu.Page() == "custom" && !library.Casting(), "Missing custom home");
  key(SDLK_e);  // 保留第一位，编辑第二位。
  key(SDLK_RETURN);
  key(SDLK_DOWN);  // 镜音铃
  key(SDLK_RETURN);
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  Check(saved() == "MIK:001,MIK:001",
        "Preview wrote the candidate to preferences");
  // 144217 的第 12785 帧只显示旋转、缩小、放大和返回。这些文字在 08 号布局，
  // 误用 07 号布局时键帽仍会出现，但对应标签和点击区域为空。
  MenuLocale locale(rom, "cn");
  MenuFrameSample preview;
  locale.OpenPair("nswgam_custom", [&](const Rom& source) {
    auto atlas = sprites::Load(source.root, "nswgam_custom");
    for (auto key :
         {"keytxt_p_19", "keytxt_p_32", "keytxt_p_33", "keytxt_p_02"}) {
      auto image = atlas.at(key).Decode();
      sprites::Premultiply(image, sprites::Pixels::kColor);
      preview.expected_images.push_back(std::move(image));
    }
  });
  screen.Frame(menu, screen.Project(960, 540), false, 0, &preview);
  Check(preview.order == std::vector<std::size_t>{0, 1, 2},
        "Missing or extraneous ROM preview controls");
  key(SDLK_ESCAPE);
  key(SDLK_ESCAPE);
  Check(saved() == "MIK:001,MIK:001", "Cancel committed a wardrobe candidate");
  key(SDLK_RETURN);
  screen.Click(menu, 960, 461);
  auto pair = saved();
  Check(pair.starts_with("MIK:001,RIN:"),
        "ROM module choice changed the wrong slot");
  key(SDLK_ESCAPE);
  key(SDLK_DOWN);  // 发型
  key(SDLK_RETURN);
  key(SDLK_LEFT);  // 第 10000 帧的随机发型
  key(SDLK_RETURN);
  key(SDLK_ESCAPE);
  Check(saved() == pair, "Random hairstyle was applied before confirmation");
  key(SDLK_RETURN);
  key(SDLK_RETURN);
  auto hair = saved();
  auto look = hair.substr(hair.find(',') + 1);
  Check(hair != pair && CostumeSelection(look, CostumeSlot::kHair) >= 0,
        "ROM hairstyle was not equipped");
  key(SDLK_ESCAPE);
  key(SDLK_DOWN);  // 配件
  key(SDLK_RETURN);
  key(SDLK_DOWN);   // 脸
  key(SDLK_RIGHT);  // 卸下
  key(SDLK_RIGHT);  // 第一件可用配件
  key(SDLK_RETURN);
  key(SDLK_RETURN);
  auto selected = saved();
  auto updated = selected.substr(selected.find(',') + 1);
  Check(CostumeSelection(updated, CostumeSlot::kFace) >= 0 &&
            CostumeSelection(updated, CostumeSlot::kHair) ==
                CostumeSelection(look, CostumeSlot::kHair),
        "Face accessory removed a hairstyle");
  key(SDLK_ESCAPE);
  key(SDLK_DELETE);
  key(SDLK_RETURN);
  Check(saved() == "MIK:001", "Restoring one slot modified its neighbor");
  // 录屏 430 秒的按键音设定按四个类别排列。试听、取消、确定三条路径
  // 在静音模式也要完整运行，浏览只改变光标，不得改写已确认的编号。
  key(SDLK_DOWN);
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  auto hits = [&] {
    library.StorePreferences();
    return prefs.hits_by_pv.contains(268) ? prefs.hits_by_pv.at(268)
                                          : prefs.rhythm_display.hit_selection;
  };
  HitSelection choices{};
  for (int i = 0; i < 4; ++i) {
    if (i == 0) {
      key(SDLK_RETURN);
      // 11 号挂点中心在页脚内。按在这里不应更改光标或把条目确认到存档。
      screen.Click(menu, 1470, 940);
      key(SDLK_RETURN);
      Check(hits() == choices, "Covered sound option absorbed a footer click");
    }
    key(SDLK_RETURN);
    key(SDLK_DOWN);
    key(SDLK_t);
    key(SDLK_ESCAPE);
    Check(hits() == choices, "Cancelled hit preview changed the stored sound");
    key(SDLK_RETURN);
    key(SDLK_DOWN);
    key(SDLK_RETURN);
    choices[i] = 1;
    Check(hits() == choices, "Audio setting did not retain the ROM option ID");
    if (i < 3)
      key(SDLK_DOWN);
  }
  key(SDLK_ESCAPE);
  // 操作设定与服装选择互不影响，按键设定和同按辅助调用不同的定位入口。
  bool assigned = false;
  bool chords = false;
  library.SetAssignmentHandler([&](bool multi) {
    assigned = true;
    chords = multi;
  });
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  key(SDLK_RETURN);
  Check(assigned && !chords, "Regular key editor entry");
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  Check(chords, "Chord editor entry");
  key(SDLK_DOWN);
  key(SDLK_RIGHT);
  Check(library.ArcadeController(), "Arcade controller setting did not switch");
  key(SDLK_END);
  key(SDLK_RETURN);
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  Check(library.PlaybackOffset() == 1 && library.offset == 0,
        "Arcade offset changed the ordinary controller");
  key(SDLK_HOME);
  key(SDLK_DOWN);
  key(SDLK_DOWN);
  key(SDLK_LEFT);
  Check(!library.ArcadeController() && library.PlaybackOffset() == 0,
        "Arcade offset leaked to the ordinary controller");
  key(SDLK_DOWN);
  key(SDLK_LEFT);
  key(SDLK_DOWN);
  key(SDLK_LEFT);
  library.StorePreferences();
  Check(!prefs.rhythm_display.sing_on_miss,
        "Miss voice setting did not switch");
  key(SDLK_RIGHT);
  key(SDLK_DOWN);
  key(SDLK_LEFT);
  key(SDLK_DOWN);
  key(SDLK_RIGHT);
  key(SDLK_DOWN);
  const int initial = library.offset;
  key(SDLK_RETURN);
  key(SDLK_RIGHT);
  key(SDLK_ESCAPE);
  Check(library.offset == initial, "Input offset changed on cancel");
  key(SDLK_RETURN);
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  library.StorePreferences();
  Check(library.offset == initial + 1 && !prefs.rhythm_display.vibration &&
            prefs.rhythm_display.rhythm_icons == 12 &&
            prefs.rhythm_display.clear_marks == 1 &&
            prefs.rhythm_display.sing_on_miss &&
            prefs.hits_by_pv.at(268) == choices &&
            prefs.rhythm_display.hit_selection == HitSelection{},
        "Operation settings or sound changed");
  key(SDLK_ESCAPE);
  key(SDLK_r);
  Check(menu.Page() == "songs", "Custom shortcut did not return to songs");
}

// 用可控菜单时间覆盖全曲、单曲校准与辅助。键盘和鼠标必须落入同一个三轮计时器。
void TimingControls(const Rom& rom, Scores& scores, const fs::path& temporary) {
  auto o = MakeOptions(temporary, 268);
  auto& p = *o.prefs;
  p.offsets_by_pv = {{268, 149}, {272, -123}};
  p.rhythm_display.arcade_offset = 51;
  Library library(rom, o, scores);
  library.SetMenuFrame(0);
  RomMenu menu(library, true, "cn");
  const Screen screen{1366, 768, 1.25f};
  auto draw = [&](int frame) {
    library.SetMenuFrame(frame);
    screen.Frame(menu, screen.Project(960, 540));
  };
  menu.Key(SDLK_r);
  menu.Key(SDLK_UP);
  menu.Key(SDLK_RETURN);
  menu.Key(SDLK_DOWN);
  menu.Key(SDLK_LEFT);
  menu.Key(SDLK_END);
  menu.Key(SDLK_RETURN);
  menu.Key(SDLK_DOWN);
  menu.Key(SDLK_LEFT);
  menu.Key(SDLK_ESCAPE);
  library.StorePreferences();
  Check(!p.rhythm_display.assist && library.SongOffset(268) == 149,
        "Chord assist or cancelled song timing");
  menu.Key(SDLK_RETURN);
  menu.Key(SDLK_DOWN);
  menu.Key(SDLK_PAGEUP);
  menu.Key(SDLK_UP);
  menu.Key(SDLK_SPACE);
  draw(0);
  library.SetMenuFrame(120);
  menu.Key(SDLK_RETURN);  // 2 秒，误差 −18 ms。
  draw(150);
  library.SetMenuFrame(264);
  screen.Click(menu, 1500, 499);  // 1.9 秒，误差 −118 ms。
  draw(300);
  draw(450);  // 第三轮漏击，不得计入平均。
  Check(!library.PlaybackOffset() && library.SongOffset(268) == 149,
        "Calibration committed before confirmation");
  menu.Key(SDLK_RETURN);
  library.StorePreferences();
  Check(p.offset == -68 && p.offsets_by_pv.at(268) == 150 &&
            p.offsets_by_pv.at(272) == -123 &&
            p.rhythm_display.arcade_offset == 51,
        "Calibration did not isolate controller and song offsets");
}

// 自定义设计仅覆盖原表提供的角色。切至无印花的演出位时应直接退到自定义首页，
// 再次进入也不能出现空白列表，更不能改变相邻位置已选中的图案。
void CustomPrints(const Rom& rom, Scores& scores, const fs::path& temporary) {
  auto outfits = CostumeList(rom.root);
  auto guest = std::find_if(
      outfits.begin(), outfits.end(),
      [](const auto& item) { return item.first.starts_with("NER:"); });
  Check(guest != outfits.end(), "Missing guest character without T-shirt");
  auto o = MakeOptions(temporary, 268);
  o.prefs->cast_by_pv[268] = "MIK:001," + guest->first;
  Library library(rom, o, scores);
  RomMenu menu(library, true, "cn");
  Screen screen{1920, 1080, 1};
  auto key = [&](SDL_Keycode code) {
    menu.Key(code);
    screen.Frame(menu, screen.Project(960, 540));
    Check(library.error.empty(), "ROM T-shirt menu error");
  };
  key(SDLK_r);
  // 原版模型菜单的第 9787 帧显示 A–E 排在首件模型之前。
  key(SDLK_RETURN);
  key(SDLK_LEFT);
  key(SDLK_RETURN);
  key(SDLK_RETURN);
  library.StorePreferences();
  const auto from_module = o.prefs->cast_by_pv.at(268);
  Check(ShirtSlot(from_module.substr(0, from_module.find(','))) == 4,
        "Model list did not wrap to the last design");
  key(SDLK_ESCAPE);
  key(SDLK_DOWN);
  key(SDLK_DOWN);
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  key(SDLK_HOME);
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  key(SDLK_RETURN);
  library.StorePreferences();
  const auto selected = o.prefs->cast_by_pv.at(268);
  const auto print = selected.substr(0, selected.find(','));
  Check(selected.ends_with("," + guest->first) && ShirtSlot(print) == 1,
        "ROM T-shirt selection did not resolve design B");
  key(SDLK_e);
  key(SDLK_RETURN);
  key(SDLK_ESCAPE);
  library.StorePreferences();
  Check(menu.Page() == "songs" && o.prefs->cast_by_pv.at(268) == selected,
        "Guest with no T-shirt left an empty list or changed the cast");
}

// 只修改内存里的 VP。原表的 MIK COS_002 为模块 3、300 VP，第一副眼镜为道具 0、100 VP。
// 未持有筛选移除已购项，取消、余额不足与反复确认均不能发生重复扣费。
void CustomPurchases(const Rom& rom, Scores& scores,
                     const fs::path& temporary) {
  auto o = MakeOptions(temporary, 832);
  o.prefs->cast_by_pv[832] = "MIK:001";
  Library library(rom, o, scores);
  RomMenu menu(library, true, "cn");
  Screen screen{1280, 720, 1};
  auto key = [&](SDL_Keycode code) {
    menu.Key(code);
    screen.Frame(menu, screen.Project(960, 540));
    Check(library.error.empty(), "ROM purchase menu error");
  };
  key(SDLK_r);
  key(SDLK_RETURN);
  key(SDLK_t);
  key(SDLK_t);
  key(SDLK_b);
  key(SDLK_RETURN);
  library.StorePreferences();
  Check(library.CustomVp() == 0 && o.prefs->owned_modules.empty(),
        "Insufficient balance created a local purchase");
  key(SDLK_ESCAPE);
  library.AddCustomVp(400);
  key(SDLK_b);
  key(SDLK_ESCAPE);
  Check(library.CustomVp() == 400, "Cancelling a quote spent VP");
  key(SDLK_b);
  key(SDLK_RETURN);
  library.StorePreferences();
  Check(library.CustomVp() == 100 && o.prefs->owned_modules.contains(3) &&
            o.prefs->cast_by_pv.at(832) == "MIK:001",
        "Purchase used a table index or changed the equipped module");
  key(SDLK_t);
  key(SDLK_t);
  key(SDLK_RIGHT);
  key(SDLK_b);
  Check(library.CustomVp() == 100, "Repeated purchase spent VP");
  key(SDLK_ESCAPE);
  key(SDLK_DOWN);
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  key(SDLK_DOWN);
  key(SDLK_t);
  key(SDLK_t);
  key(SDLK_b);
  key(SDLK_RETURN);
  library.StorePreferences();
  Check(library.CustomVp() == 0 && o.prefs->owned_items.contains(0),
        "Accessory purchase did not use the ROM price");
  library.AddCustomVp(std::numeric_limits<int>::max());
  library.AddCustomVp(-1);
  Check(library.CustomVp() == 9999999, "Local VP counter overflowed");
}

// 使用单人曲目编辑全曲 A，原预设的第二位仍适用于多人曲。单曲和 B、C 不能被覆盖。
void CustomScopes(const Rom& rom, Scores& scores, const fs::path& temporary) {
  auto o = MakeOptions(temporary, 832);
  auto& p = *o.prefs;
  p.cast_by_pv[832] = "MIK:001";
  p.cast_presets = {"MIK:002,RIN:001", "LEN:001", "LUK:001"};
  p.rhythm_display.hit_selection[0] = 2;
  Library library(rom, o, scores);
  RomMenu menu(library, true, "cn");
  Screen screen{1280, 720, 1};
  auto key = [&](SDL_Keycode code) {
    menu.Key(code);
    screen.Frame(menu, screen.Project(960, 540));
    Check(library.error.empty(), "ROM customization scope error");
  };
  key(SDLK_r);
  key(SDLK_F4);
  library.CommitLiveCast(832, "MIK:003");
  for (int i = 0; i < 4; ++i)
    key(SDLK_DOWN);
  key(SDLK_RETURN);
  key(SDLK_RETURN);
  key(SDLK_DOWN);
  key(SDLK_RETURN);
  library.StorePreferences();
  Check(p.custom_scope == 1 && p.cast_presets[0] == "MIK:003,RIN:001" &&
            p.hit_presets[0][0] == 1 && p.hits_by_pv.empty(),
        "Global settings damaged another position or wrote per-song data");
  auto playback = o;
  playback.mode = Mode::kMovie;
  Library global(rom, playback, scores);
  auto request = global.Take();
  Check(request && request->cast == "MIK:003" &&
            request->rhythm_display.hit_selection[0] == 1,
        "Playback did not use the active global preset");
  for (int next : {2, 3, 0}) {
    key(SDLK_F4);
    library.StorePreferences();
    Check(p.custom_scope == next, "F4 skipped a customization scope");
  }
  Library local(rom, playback, scores);
  auto restored = local.Take();
  Check(restored && restored->cast == "MIK:001" &&
            restored->rhythm_display.hit_selection[0] == 2 &&
            p.cast_presets[1] == "LEN:001" && p.cast_presets[2] == "LUK:001",
        "Switching back to per-song mode changed another scope");
}

// 在日文原版主菜单上分别点击按钮图、按钮外的角色背景和底栏。透明布局框不能截获背景点击。
void MainMenu(const Rom& rom, Scores& scores, const fs::path& temporary,
              const Screen& screen) {
  auto o = MakeOptions(temporary);
  Library library(rom, o, scores);
  RomMenu menu(library, false);
  screen.Frame(menu, screen.Project(960, 540));
  Check(menu.Page() == "title", "Missing title");
  Check(screen.Click(menu, 1800, 1033) && menu.Page() == "title",
        "Title F7 clicked through");
  screen.Click(menu, 960, 760);
  Check(menu.Page() == "main", "Title did not open main menu");
  Check(screen.Click(menu, 95, 1048) && menu.Page() == "main",
        "Main F7 clicked through");

  // 第二行位于 (564,586)，宽 1314 的占位符比 828 像素的图像多出约 240 像素。
  screen.Click(menu, 1120, 590);
  menu.Key(SDLK_RETURN);
  Check(!library.Casting() && menu.Page() == "songs",
        "Main character backdrop selected a hidden button");
  menu.Key(SDLK_ESCAPE);
  screen.Click(menu, 564, 590);
  Check(!library.Casting() && menu.Page() == "main",
        "Unselected main button activated immediately");
  screen.Click(menu, 517, 416);
  Check(!library.Casting() && menu.Page() == "custom",
        "Selected customize button did not open cast");
  menu.Key(SDLK_ESCAPE);
  Check(menu.Page() == "main", "ROM custom did not restore the main menu");

  menu.Key(SDLK_UP);
  screen.Click(menu, 650, 935);
  screen.Click(menu, 517, 416);
  Check(!library.Casting() && menu.Page() == "songs",
        "Main footer or keyboard focus changed selection");

  // 剩余四个入口各自使用不同的选中图，返回后应保留刚才的主菜单焦点。
  menu.Key(SDLK_ESCAPE);
  menu.Key(SDLK_DOWN);
  for (std::string_view target :
       {"playlist", "gallery", "content", "options"}) {
    menu.Key(SDLK_DOWN);
    screen.Frame(menu, screen.Project(20, 20));
    screen.Click(menu, 517, 416);
    Check(menu.Page() == target,
          "Main selected sprite did not activate its target");
    screen.Frame(menu, screen.Project(20, 20));
    Check(ImGui::GetDrawData()->TotalVtxCount > 0,
          "ImGui submenu did not appear after layout");
    menu.Key(SDLK_ESCAPE);
    Check(menu.Page() == "main", "Submenu did not restore main menu");
  }
}

// 1A9F24 为待机提示设置半速，1AA20E 的确认由另一个全速实例播放。
// 正播严格越过末帧时重置，第一次循环和后续循环的更新步数不同。
void TitleTiming(const Rom& rom) {
  rom_menu_internal::MenuCanvas canvas;
  rom_menu_internal::AnimationBook title(canvas, "nswgam_adv", rom);
  const std::string prompt = "press_a_button";
  auto idle = [&](float ticks) { return title.LoopAtStep(prompt, ticks, .5f); };
  Check(idle(0) == 0 && idle(41) == 20.5f && idle(42) == 21 &&
            idle(160) == 80 && idle(161) == 21 && idle(279) == 80 &&
            idle(280) == 21,
        "Title idle loop retained half a tick of overshoot");
  Check(title.ConfirmFrame(prompt, 0) == 81 &&
            title.ConfirmFrame(prompt, 14) == 95 &&
            title.ConfirmFrame(prompt, 15) == 95,
        "Title confirmation did not use the full-speed special segment");

  // 原版 30134 的 EID 441。遮罩与内容层同步淡入，只取一次链首透明度。
  canvas.BeginFrame();
  title.Draw("rote_box__f", 406.924713f);
  const auto& boxes = canvas.Commands();
  Check(boxes.size() == 4 && boxes[0].alpha == 25 && boxes[1].alpha == 51 &&
            boxes[2].alpha == 66 && boxes[3].alpha == 25,
        "Title matte applied the paired opacity twice");
}

// 7513 的滚动布局和 7665 的退出确认。仅对照各语言包中实际命中的图块，
// 不依赖图集物理坐标，也不在帧间保留像素或顶点的借用指针。
void MainTransitions(const Rom& rom, Scores& scores,
                     const fs::path& temporary) {
  auto o = MakeOptions(temporary);
  Library library(rom, o, scores);
  library.SetMenuFrame(0);
  RomMenu menu(library, false, "cn");
  MenuLocale locale(rom, "cn");
  MenuFrameSample sample;
  locale.OpenPair("nswgam_menu", [&](const Rom& source) {
    auto atlas = sprites::Load(source.root, "nswgam_menu");
    for (auto key :
         {"base", "footer_back", "selector_rhythmgame_eff", "base_sel",
          "btn_txt_no_sel", "btn_txt_yes_sel", "keytxt_p_21", "keytxt_p_04"}) {
      auto image = atlas.at(key).Decode();
      sprites::Premultiply(image, sprites::Pixels::kColor);
      sample.expected_images.push_back(std::move(image));
    }
  });
  Screen screen{1920, 1080, 1};
  auto draw = [&](double tick) {
    sample.order.clear();
    library.SetMenuFrame(tick);
    screen.Frame(menu, {0, 0}, false, 0, &sample);
  };
  auto count = [&](int id) {
    return std::count(sample.order.begin(), sample.order.end(), id);
  };
  menu.Key(SDLK_RETURN);
  draw(15);
  draw(64);
  Check(count(2) == 1 && count(6) == 1 && !count(7),
        "Main menu cursor or PC key help disagrees with the ROM");
  screen.Click(menu, 500, 400, 1);
  draw(75);
  Check(library.MenuPage() == "exit" && menu.DrawsExitPrompt() && !count(2) &&
            count(3) == 1 && count(4) == 1 && !count(5),
        "Right-click closed its own prompt or the main cursor did not freeze");
  screen.Click(menu, 960, 668);
  draw(86.1);
  draw(87);
  Check(library.MenuPage() != "exit" && count(2) == 1 && !count(4),
        "Exit cancellation did not restore the selected loop");
  menu.Key(SDLK_DOWN);
  draw(89);
  Check(count(0) == 6 && count(1) == 1 && !count(2) && sample.order.at(6) == 1,
        "Main scroll duplicated a boundary row or uncovered its footer");
  draw(95);
  menu.Key(SDLK_UP);
  draw(110);
  if (menu.Language() == "cn") {
    // GPU 7513 的 Esc 键帽与 Enter 键帽分别以 1503 和 1749 为横向中心。
    screen.Click(menu, 1503, 1048);
    Check(library.MenuPage() == "exit", "Main Esc keycap changed a row");
    draw(121);
    screen.Click(menu, 960, 668);
    draw(133);
    screen.Click(menu, 1749, 1048);
    draw(147);
    Check(menu.Page() == "main", "Main special segment ended early");
    draw(148);
    Check(menu.Page() == "songs", "Main Enter keycap did not confirm");
  }
}

// 切换语言时保留歌曲、难度和开始页上尚未确认的练习模式。未装语言包时也要能切回基础库。
void SwitchLanguages(const Rom& rom, Scores& scores, const fs::path& temporary,
                     const Screen& screen) {
  auto o = MakeOptions(temporary);
  Library library(rom, o, scores);
  RomMenu menu(library, true, "ja");
  menu.Key(SDLK_RETURN);
  menu.Key(SDLK_t);
  std::uint64_t previous{};
  int loaded{};
  auto verify = [&](std::string_view code) {
    auto old = menu.Language();
    menu.SetLanguage(code);
    Check(menu.Language() == old, "Language changed inside a frame");
    MenuLocale locale(rom, code);
    MenuFrameSample sample;
    auto atlas = sprites::Load(locale.Root(), "nswgam_songselector");
    for (auto label :
         {"startsetting_practice_txt", "startsetting_practice_txt_sel"}) {
      auto tile = atlas.at(label).Decode();
      sprites::Premultiply(tile, sprites::Pixels::kColor);
      sample.expected_images.push_back(std::move(tile));
    }
    screen.Frame(menu, screen.Project(960, 540), false, 0, &sample);
    Check(menu.Language() == locale.Language() && menu.Page() == "start",
          "Language changed menu state");
    Check(sample.matched, "Practice label does not match selected ROM image");
    if (menu.Language() != old)
      Check(sample.first > previous, "Old texture revision reused");
    previous = sample.last;
    library.StorePreferences();
    Check(o.prefs->pv == 832 && o.prefs->level == 3,
          "Language changed song or difficulty");
  };
  for (auto& entry : kMenuLanguages) {
    MenuLocale pack(rom, entry.code);
    if (entry.code != "ja") {
      if (!pack.HasPair("nswgam_songselector"))
        continue;
      ++loaded;
      int calls{};
      auto root = pack.OpenPair("nswgam_songselector", [&](const Rom& source) {
        ++calls;
        if (source.root != rom.root)
          throw std::runtime_error("Unreadable optional translation");
        return source.root;
      });
      Check(calls == 2 && root == rom.root,
            "Broken overlay did not fall back to base pair");
    }
    verify(entry.code);
  }
  verify("ja");
  menu.Key(SDLK_RETURN);
  auto request = library.Take();
  Check(request && request->mode == Mode::kPractice && request->song.id == 832,
        "Language changed launch mode");
  std::cout << loaded << " optional ROM selector languages checked.\n";
}

// 标题确认的 15 帧结束后才启用主菜单时钟。主题 0、1、2 及自动主题均核对实际 SPR 和位置，
// 在静音模式下只验证视觉标识，从不打开声卡。
void MainCredits(const Rom& rom, Scores& scores, const fs::path& temporary) {
  const auto atlas = sprites::Load(rom.root, "nswgam_menu");
  constexpr const char* images[]{"bgm_c_light_first", "bgm_c_light_verb",
                                 "bgm_c_light_ft"};
  Screen screen{1920, 1080, 1};
  for (int theme : {-1, 0, 1, 2}) {
    auto o = MakeOptions(temporary);
    o.prefs->selector_theme = theme;
    Library library(rom, o, scores);
    library.SetMenuFrame(0);
    RomMenu menu(library, false);
    MenuFrameSample sample;
    const auto name = images[theme < 0 ? 1 : theme];
    auto optional = sprites::Atlas{};
    if (!atlas.contains(name)) {
      for (auto pack : kMenuLanguages) {
        MenuLocale localized(rom, pack.code);
        if (!localized.HasPair("nswgam_menu"))
          continue;
        optional = sprites::Load(localized.Root(), "nswgam_menu");
        if (optional.contains(name))
          break;
      }
      // 独立发行允许只有基础 ROM。缺失的可选标识不影响另外两个主题的检查。
      if (!optional.contains(name))
        continue;
    }
    auto credit = (optional.empty() ? atlas : optional).at(name).Decode();
    sprites::Premultiply(credit, sprites::Pixels::kColor);
    sample.expected_images.push_back(std::move(credit));
    auto draw = [&](double frame) {
      sample.matched = false;
      library.SetMenuFrame(frame);
      screen.Frame(menu, {0, 0}, false, 0, &sample);
    };
    menu.Key(SDLK_RETURN);
    draw(14);
    Check(menu.Page() == "title" && !sample.matched,
          "Title confirmation ended early");
    draw(15);
    Check(menu.Page() == "main" && !sample.matched,
          "Main credit did not fade in from zero");
    draw(30);
    Check(sample.matched && sample.alpha > 0 && sample.alpha < 255,
          "Main credit has no entrance transition");
    draw(46);
    Check(sample.matched && sample.alpha == 255 &&
              std::abs(sample.right - 1256) <= 1 &&
              std::abs(sample.top - 16) <= 1,
          "Main menu theme, anchor or opacity mismatch");
    draw(344);
    Check(sample.matched && sample.alpha == 255,
          "Menu credit played outro after the loop");
  }
}

// 读取选中行的实际 ImGui 裁剪命令。宽度和高度来自原始 list sel 下的曲名锚点。
// 只观察屏幕坐标和本帧顶点，帧结束后不保留绘制列表中的指针。
float FirstTitleGlyph() {
  for (auto list : ImGui::GetDrawData()->CmdLists)
    for (const auto& cmd : list->CmdBuffer) {
      auto r = cmd.ClipRect;
      if (!cmd.ElemCount || std::abs(r.z - r.x - 605.44f) > 1 ||
          std::abs(r.w - r.y - 47.3f) > 1)
        continue;
      return list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset]]
          .pos.x;
    }
  throw std::runtime_error("Selected title clipping rectangle is missing");
}

// 取本地库首个 EX EXTREME 10 星谱面，最后一个图标片段仅有四帧。长曲名仅替换内存副本，
// 前导空格保证滚动后首字仍在可见区，便于直接核对字形的水平位移。
void AnimatedRows(Rom& rom, Scores& scores, const fs::path& temporary) {
  auto target =
      std::find_if(rom.songs.begin(), rom.songs.end(), [](const Song& song) {
        const auto c = catalog::FindChart(&song, 4);
        return c && c->level == "10";
      });
  Check(target != rom.songs.end(), "EX EXTREME 10 chart missing");
  auto title = target->title;
  target->title =
      "        A long song title must move inside the selected AET row";
  auto o = MakeOptions(temporary, target->id);
  o.prefs->level = 4;
  Library library(rom, o, scores);
  library.SetMenuFrame(0);
  RomMenu menu(library, true);
  Screen screen{1920, 1080, 1};
  MenuFrameSample sample;
  auto icon = sprites::Load(rom.root, "nswgam_songselector")
                  .at("exext_lv_icon_lv10")
                  .Decode();
  sprites::Premultiply(icon, sprites::Pixels::kColor);
  sample.expected_images.push_back(std::move(icon));
  auto draw = [&](double frame) {
    library.SetMenuFrame(frame);
    screen.Frame(menu, {0, 0}, false, 0, &sample);
  };
  draw(0);
  draw(25);
  const auto first = FirstTitleGlyph();
  Check(sample.matched,
        "Final AET difficulty marker did not draw the EX EXTREME 10 badge");
  draw(60);
  Check(FirstTitleGlyph() == first,
        "Song title moved during the initial second");
  draw(84);
  const auto moved = FirstTitleGlyph();
  Check(std::abs(first - moved - 24 * 5 * 605.44f / 1920) < 1.1f,
        "Title scroll speed differs from layout units");
  draw(84);
  Check(FirstTitleGlyph() == moved,
        "Rendering an unchanged frame advanced the marquee");
  menu.Key(SDLK_DOWN);
  draw(92);
  menu.Key(SDLK_UP);
  draw(100);
  Check(FirstTitleGlyph() == first,
        "Returning to the same song did not restart the title pause");
  target->title = title;
}

// The O shortcut from the ROM selector must stay on the resource-backed option
// page.  Compose is intentionally headless here, so this also guards the path
// against dereferencing a desktop renderer while the AET menu is sampled.
void ExtendedResourceOptions(Rom& rom, Scores& scores,
                             const fs::path& temporary) {
  const Screen screen{1920, 1080, 1};

  // Keyboard editing must use the AET-backed page and Esc must restore the
  // complete snapshot without writing a style change to preferences.
  auto cancel = MakeOptions(temporary, 832);
  cancel.prefs->system.quality.percent = 76;
  const auto original_style = cancel.prefs->style;
  Library cancelled(rom, cancel, scores);
  cancelled.SetMenuFrame(0);
  RomMenu cancel_menu(cancelled, true);
  screen.Frame(cancel_menu, {0, 0});
  cancel_menu.Key(SDLK_o);
  Check(cancel_menu.Page() == "options", "O did not open native options");
  cancel_menu.Key(SDLK_RIGHT);
  for (int i = 0; i < menu_settings::kRenderPercent; ++i)
    cancel_menu.Key(SDLK_DOWN);
  cancel_menu.Key(SDLK_LEFT);
  cancel_menu.Key(SDLK_ESCAPE);
  cancelled.StorePreferences();
  Check(cancel_menu.Page() == "songs" && cancel.prefs->style == original_style &&
            cancel.prefs->system.quality.percent == 76,
        "Esc did not roll back the native options draft");

  // Enter commits the same keyboard edit while staying on the options page.
  auto keyboard = MakeOptions(temporary, 832);
  Library committed(rom, keyboard, scores);
  committed.SetMenuFrame(0);
  RomMenu keyboard_menu(committed, true);
  keyboard_menu.Key(SDLK_o);
  keyboard_menu.Key(SDLK_RIGHT);
  for (int i = 0; i < menu_settings::kRenderPercent; ++i)
    keyboard_menu.Key(SDLK_DOWN);
  keyboard_menu.Key(SDLK_LEFT);
  keyboard_menu.Key(SDLK_RETURN);
  committed.StorePreferences();
  Check(keyboard_menu.Page() == "options" && keyboard.prefs->style == "ft" &&
            keyboard.prefs->system.quality.percent == 99,
        "Enter did not commit the native options draft");

  // The footer hit targets and right-click return share the resource page's
  // pointer path, so test both the commit button and the native back action.
  auto mouse = MakeOptions(temporary, 832);
  mouse.prefs->system.quality.percent = 99;
  Library pointed(rom, mouse, scores);
  pointed.SetMenuFrame(0);
  RomMenu mouse_menu(pointed, true);
  screen.Frame(mouse_menu, {0, 0});
  mouse_menu.Key(SDLK_o);
  screen.Frame(mouse_menu, {0, 0});
  screen.Click(mouse_menu, 1200, 176);   // row 0, right half -> Future Tone
  screen.Click(mouse_menu, 1330, 302);   // 99% -> 100%
  screen.Click(mouse_menu, 1565, 1046);  // Enter
  pointed.StorePreferences();
  Check(mouse_menu.Page() == "options" && mouse.prefs->style == "ft" &&
            mouse.prefs->system.quality.percent == 100,
        "Mouse did not commit the native options page");

  auto right = MakeOptions(temporary, 832);
  Library right_click(rom, right, scores);
  right_click.SetMenuFrame(0);
  RomMenu right_menu(right_click, true);
  right_menu.Key(SDLK_o);
  screen.Frame(right_menu, {0, 0});
  screen.Click(right_menu, 1200, 500, 1);
  Check(right_menu.Page() == "songs", "Right click did not return from options");

  // The original system option transaction still owns its timed preview. A
  // 15-second timeout must restore the sound draft and never leak it to prefs.
  auto timeout = MakeOptions(temporary, 832);
  Library timed(rom, timeout, scores);
  timed.SetMenuFrame(0);
  RomMenu timed_menu(timed, true);
  timed_menu.Key(SDLK_ESCAPE);  // songs -> main
  for (int i = 0; i < 5; ++i)
    timed_menu.Key(SDLK_DOWN);
  timed_menu.Key(SDLK_RETURN);  // main -> options
  timed_menu.Key(SDLK_RETURN);  // top -> sound
  timed_menu.Key(SDLK_DOWN);
  timed_menu.Key(SDLK_DOWN);    // BGM volume
  timed_menu.Key(SDLK_RIGHT);
  timed_menu.Key(SDLK_RETURN);  // start timed preview
  timed.SetMenuFrame(901);      // just beyond 15 seconds at 60 Hz
  timed_menu.Key(SDLK_RETURN);
  timed.StorePreferences();
  Check(timeout.prefs->music_volume == 1.f && !timed.PreviewingOptions(),
        "Timed native option preview did not roll back");
}
}  // namespace

// 同一套原始布局覆盖常规、超宽、竖屏和不同 DPI，不改动用户偏好。
int main(int argc, char** argv) try {
  if (argc != 2)
    throw std::runtime_error("Expected ROM path");
  auto rom = anydiva::Rom::Open(argv[1]);
  const auto path =
      anydiva::fs::temp_directory_path() /
      ("AnyDIVA-rom-menu-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  HeadlessMenu headless;
  anydiva::Scores scores(path / "scores.json");
  NewChartHistory(rom, scores, path);
  PerformerSelector(rom, scores, path);
  StartSettings(rom, scores, path);
  ChangeVideo(rom, scores, path);
  PracticeStart(rom, scores, path);
  RegisterVersion(rom, scores, path);
  SongArtTiming(rom, scores, path);
  KanaSelector(rom, scores, path);
  ChartSelector(rom, scores, path);
  GradeAfterPlay(rom, path);
  CustomRoles(rom, scores, path);
  Customize(rom, scores, path);
  TimingControls(rom, scores, path);
  CustomPrints(rom, scores, path);
  CustomPurchases(rom, scores, path);
  CustomScopes(rom, scores, path);
  TitleTiming(rom);
  MainTransitions(rom, scores, path);
  MainCredits(rom, scores, path);
  AnimatedRows(rom, scores, path);
  ExtendedResourceOptions(rom, scores, path);
  SwitchLanguages(rom, scores, path, {1366, 768, 1.25f});
  for (auto screen : {Screen{1280, 720, 1}, Screen{1920, 1080, 1},
                      Screen{1366, 768, 1.25f}, Screen{2560, 1080, 1.25f},
                      Screen{1024, 768, 1.5f}, Screen{810, 1440, 2}}) {
    MainMenu(rom, scores, path, screen);
    SongSelector(rom, scores, path, screen);
    GroupCard(rom, scores, path, screen);
  }
  std::cout
      << "ROM AET selector, mouse, cast, F2/F3 and F7 passed at six size and DPI combinations.\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << "rom_menu_test " << e.what() << '\n';
  return 1;
}
