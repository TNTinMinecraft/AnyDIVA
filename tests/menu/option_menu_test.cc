#include "menu/option_menu.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "app/preferences.h"
#include "menu/key_assignment.h"
#include "menu/settings_layout.h"

namespace {
using anydiva::OptionMenu;
using Action = OptionMenu::Action;
using Dialog = OptionMenu::Dialog;
using Page = OptionMenu::Page;

void Require(bool pass, const char* message) {
  if (!pass)
    throw std::runtime_error(message);
}

// 所有检查共用独立时钟和虚拟设备，既不打开用户设备也不写入实际配置。
OptionMenu MakeMenu() {
  OptionMenu menu;
  anydiva::OptionDevices devices;
  devices.audio = {"", "speaker"};
  anydiva::OptionValues values;
  values.system.window = {0, 0, 1920, 1080};
  devices.AddDisplay("first", {1920, 1080}, values.system.window);
  devices.AddDisplay("second", {1600, 900}, values.system.window);
  values.volume = {.72f, .42f, .25f};
  values.stage_volume = .31f;
  menu.Open(values, devices, 0);
  return menu;
}

// 6C9A83 以 15 秒而非绘制次数为准，截止点到达的确认按键不能保留变更。
void Timeout() {
  auto m = MakeMenu();
  m.Key(SDLK_RETURN, 1);
  auto before = m.Saved();
  Require(m.Current() == Page::kSound && m.Layer(0) == 17 && m.Layer(4) == 4,
          "sound layers");
  m.Key(SDLK_RIGHT, 2);
  Require(m.Draft().system.audio_device == "speaker", "device cycle");
  Require(m.Draft().stage_volume == .31f,
          "device selection changed stage volume");
  m.Focus(2, 3);
  m.Key(SDLK_RIGHT, 3);
  Require(m.Draft().stage_volume == .8f, "BGM did not follow through to stage");
  Require(m.Draft().volume[0] == .8f && m.Draft().volume[1] == .42f,
          "unrelated volume");
  Require(m.Key(SDLK_RETURN, 4) == Action::kPreview && m.Remaining(4) == 15,
          "preview");
  m.Key(SDLK_UP, 5);
  Require(
      m.Yes() && m.Tick(18.999) == Action::kNone && m.Remaining(18.999) == 1,
      "before timeout");
  Require(m.Key(SDLK_RETURN, 19) == Action::kRevert && m.Draft() == before,
          "timeout rollback");
  Require(m.Tick(20) == Action::kNone, "rollback repeated");
  auto actual = m.Saved();
  actual.system.audio_device = "fallback";
  m.RestoreFailed(actual, 20);
  Require(m.Saved() == actual && m.Draft() == actual &&
              m.Prompt() == Dialog::kFailed,
          "disconnected device fallback");
  m.Key(SDLK_ESCAPE, 20);
  m.Key(SDLK_R, 21);
  Require(m.Prompt() == Dialog::kReset && !m.Yes(), "reset prompt");
  Require(m.Key(SDLK_Y, 22) == Action::kPreview && m.Draft().theme == 1 &&
              m.Draft().volume[1] == .7f,
          "reset values");
  Require(m.Key(SDLK_Y, 23) == Action::kKeep && m.Saved() == m.Draft(),
          "save preview");
  m.Key(SDLK_ESCAPE, 24);
  Require(m.Current() == Page::kTop && m.Row() == 0, "sound exit");
}

// C1B2D0 表按窗口逻辑尺寸过滤。超宽屏的自动尺寸不等于最后一个窗口候选。
void DisplaySizes() {
  using anydiva::OptionDevices;
  using anydiva::WindowChoice;
  OptionDevices original;
  original.AddDisplay("HD", {1920, 1080}, {});
  original.AddDisplay("Wide", {3440, 1440}, {});
  original.AddDisplay("UHD", {3840, 2160}, {});
  Require(original.displays[0].sizes.size() == 17 &&
              original.displays[1].sizes.size() == 22 &&
              original.displays[2].sizes.size() == 23,
          "original resolution limits");

  anydiva::OptionValues values;
  values.system.window = {1, 0, 1377, 825};
  OptionDevices devices;
  for (const auto& display : original.displays)
    devices.AddDisplay(display.name, display.desktop, values.system.window,
                       {920, 560});
  const auto& hd = devices.displays[0].sizes;
  Require(hd.front() == OptionDevices::Size{1024, 768} &&
              std::count(hd.begin(), hd.end(), OptionDevices::Size{1377, 825}) == 1,
          "renderer minimum or custom window size");
  for (auto direction : {SDLK_LEFT, SDLK_RIGHT}) {
    OptionMenu m;
    m.Open(values, devices, 0);
    m.Focus(1, 0);
    m.Key(SDLK_RETURN, 0);
    const auto& w = m.Draft().system.window;
    m.Key(SDLK_LEFT, 0);
    Require(w == WindowChoice{0, 0, 1377, 825}, "custom size lost on move");
    m.Key(SDLK_RIGHT, 0);
    m.Focus(1, 0);
    m.Key(direction, 0);
    const int mode = direction == SDLK_LEFT ? 2 : 1;
    Require(w == WindowChoice{1, mode, 3440, 1440} &&
                m.Value(2) == "(3440 × 1440)",
            "fullscreen must use the complete desktop");
    m.Key(direction == SDLK_LEFT ? SDLK_RIGHT : SDLK_LEFT, 0);
    Require(w == WindowChoice{1, 0, 2560, 1440},
            "returning to windowed mode should select the largest window");
    m.Key(direction, 0);
    m.Focus(0, 0);
    m.Key(SDLK_LEFT, 0);
    Require(w == WindowChoice{0, mode, 1920, 1080}, "stale auto size on move");
    m.Key(SDLK_RIGHT, 0);
    m.Focus(2, 0);
    m.Key(direction, 0);
    Require(w == WindowChoice{1, 0, 2560, 1440},
            "editing auto size should return to the largest window");
    m.Key(SDLK_RIGHT, 0);
    Require(w == WindowChoice{1, 0, 1024, 768}, "window resolution wrap");
    m.Key(SDLK_RETURN, 0);
    Require(m.Tick(15) == Action::kRevert && w == values.system.window,
            "display timeout lost original custom size");
    m.Key(SDLK_R, 16);
    Require(m.Key(SDLK_Y, 16) == Action::kPreview &&
                w == WindowChoice{0, 2, 1920, 1080},
            "display reset should preview primary fullscreen");
  }
  devices.AddDisplay("unavailable", {}, values.system.window);
  devices.AddDisplay("last", {1920, 1080}, values.system.window);
  OptionMenu m;
  m.Open(values, devices, 0);
  m.Focus(1, 0);
  m.Key(SDLK_RETURN, 0);
  m.Key(SDLK_RIGHT, 0);
  m.Key(SDLK_RIGHT, 0);
  Require(m.Draft().system.window.display == 4, "preserve SDL display index");
  m.Key(SDLK_LEFT, 0);
  Require(m.Draft().system.window.display == 2, "skip unavailable display");
}

void DisplayAndGraphics() {
  auto m = MakeMenu();
  m.Focus(1, 0);
  m.Key(SDLK_RETURN, 0);
  Require(m.Rows() == 3 && m.Layer(2) == 7, "unreachable display slots");
  m.Key(SDLK_RIGHT, 0);
  Require(m.Draft().system.window.width == 1600, "new monitor bounds");
  m.Key(SDLK_ESCAPE, 1);
  Require(m.Prompt() == Dialog::kDiscard, "discard prompt");
  m.Key(SDLK_N, 1);
  Require(m.Draft().system.window.display == 1, "cancel discard");
  m.Key(SDLK_ESCAPE, 1);
  m.Key(SDLK_Y, 1);
  Require(m.Current() == Page::kTop && m.Row() == 1 && m.Draft() == m.Saved(),
          "discard");
  m.Focus(2, 1);
  m.Key(SDLK_RETURN, 1);
  Require(m.Rows() == 5 && m.Layer(3) == 14 && m.Layer(4) == 16,
          "graphics layers");
  m.Focus(1, 1);
  m.Key(SDLK_RIGHT, 1);
  Require(m.Draft().system.quality.percent == 50, "render percentage wrap");
  m.Focus(3, 1);
  m.Key(SDLK_LEFT, 1);
  Require(m.Draft().system.quality.shadow == 3 &&
              m.Saved().system.quality.shadow == 4,
          "quality snapshot");
  m.Key(SDLK_RETURN, 2);
  m.PreviewFailed(2);
  Require(m.Draft() == m.Saved() && m.Prompt() == Dialog::kFailed,
          "device failure");
  m.Key(SDLK_RETURN, 3);
  m.Key(SDLK_ESCAPE, 3);
  Require(m.Current() == Page::kTop && m.Row() == 2, "restore focus");
}

void GraphicsPresets() {
  using anydiva::SceneQuality;
  auto m = MakeMenu();
  m.Focus(2, 0);
  m.Key(SDLK_RETURN, 0);
  auto check = [&](int preset, SceneQuality quality, int aa) {
    Require(m.Preset() == preset && m.Draft().system.quality == quality &&
                m.Draft().aa == aa,
            "wrong render preset or antialiasing");
  };
  check(2, {100, 4, 4}, 0);
  m.Key(SDLK_RIGHT, 0);
  check(3, {100, 4, 4}, 0);
  m.Key(SDLK_RIGHT, 0);
  check(0, {50, 0, 0}, 1);
  m.Key(SDLK_RIGHT, 0);
  check(1, {80, 2, 2}, 1);
  m.Focus(1, 0);
  m.Key(SDLK_LEFT, 0);
  check(3, {79, 2, 2}, 1);
  m.Key(SDLK_RIGHT, 0);
  check(1, {80, 2, 2}, 1);
  m.Key(SDLK_RETURN, 1);
  Require(m.Tick(16) == Action::kRevert, "graphics preview timeout");
  check(2, {100, 4, 4}, 0);
  m.Focus(0, 17);
  m.Key(SDLK_LEFT, 17);
  m.Key(SDLK_R, 17);
  Require(m.Key(SDLK_Y, 17) == Action::kPreview, "reset graphics");
  check(2, {100, 4, 4}, 0);
}

void RootCommands() {
  auto m = MakeMenu();
  Require(m.Key(SDLK_O, 0) == Action::kExtended &&
              m.Key(SDLK_T, 0) == Action::kExtended &&
              m.Current() == Page::kTop,
          "keyboard O and gamepad Y open the same extended menu");
  m.Key(SDLK_UP, 1);
  Require(m.Row() == 5 && m.Rows() == 6, "wrap focus");
  m.Key(SDLK_RETURN, 2);
  Require(m.Key(SDLK_RETURN, 3) == Action::kNone, "save default must cancel");
  m.Key(SDLK_RETURN, 4);
  Require(m.Key(SDLK_Y, 4) == Action::kSave, "manual save");
  m.SaveResult(true, 4);
  m.Key(SDLK_ESCAPE, 5);
  m.Focus(3, 6);
  Require(m.Key(SDLK_LEFT, 6) == Action::kUpdate && !m.Saved().toon, "style");
  m.Focus(4, 7);
  Require(
      m.Key(SDLK_RIGHT, 7) == Action::kUpdate && !m.Saved().system.auto_save,
      "autosave");
  m.Key(SDLK_F2, 8);
  Require(m.Prompt() == Dialog::kHelp && m.Key(SDLK_RETURN, 8) == Action::kNone,
          "help");
  Require(m.Key(SDLK_ESCAPE, 9) == Action::kBack, "exit");
}

// 100% 时逐像素对应实际输出，即使高宽不是 16 的整数倍。
void RenderResolution() {
  using anydiva::SceneQuality;
  constexpr SceneQuality native;
  static_assert(native.RenderPixels(1920) == 1920 &&
                native.RenderPixels(1080) == 1080 &&
                native.RenderPixels(1039) == 1039);
  static_assert(native.RenderPixels(1080, 1) == 1620 &&
                native.RenderPixels(1080, 2) == 2160);
  constexpr SceneQuality reduced{67};
  static_assert(reduced.RenderPixels(1920) == 1286 &&
                reduced.RenderPixels(1080) == 723);
  static_assert(SceneQuality{80}.RenderPixels(1920) == 1536 &&
                SceneQuality{80}.RenderPixels(1080) == 864);
  constexpr int shadow[] = {1024, 1280, 1536, 1792, 2048};
  constexpr int reflection[] = {256, 320, 384, 448, 512};
  for (int level = 0; level < 5; ++level) {
    const SceneQuality quality{100, level, level};
    Require(quality.ShadowSize(false) == shadow[level] &&
                quality.ShadowSize(true) == shadow[level] / 2 &&
                quality.ReflectionWidth() == reflection[level],
            "incorrect shadow or reflection scale");
  }
  static_assert(SceneQuality{50}.RenderPixels(1080, 2) == 1080);
  static_assert(SceneQuality{1}.RenderPixels(1080) == 540 &&
                SceneQuality{125}.RenderPixels(1080) == 1080);
}

// 当前包的安装、启动开关和真实载入数量互相独立。界面不能把未启用误报成未安装。
void ArchiveStatus() {
  using namespace anydiva::menu_settings;
  Require(SectionForRow(kDlc) == kGraphics && kDlc == kLanguage + 1 &&
              SectionForRow(kDlc + 1) == kRhythm,
          "DLC row must follow language in graphics settings");
  Require(CurrentDlc(false, 0, 0, true) == DlcStatus::kLoose,
          "unpacked ROM has no detachable DLC archives");
  Require(CurrentDlc(true, 0, 0, true) == DlcStatus::kAbsent,
          "no installed DLC archives");
  Require(CurrentDlc(true, 2, 0, false) == DlcStatus::kDisabled,
          "installed DLC disabled by the current launch");
  Require(CurrentDlc(true, 2, 0, true) == DlcStatus::kNotMounted,
          "installed DLC was not mounted");
  Require(CurrentDlc(true, 2, 2, true) == DlcStatus::kLoaded,
          "active DLC archives");
}

// 旧配置中方向键使用带掩码的键码，手柄按钮编号从 1 开始。L3 允许沿用。
void EditBindings(anydiva::Preferences& prefs) {
  auto mapping = anydiva::InputMapping::Defaults();
  mapping.keys[16] = 0x40000052;
  mapping.buttons[16] = 8;
  anydiva::KeyAssignment editor(mapping);
  auto key = [&](SDL_Keycode code) {
    SDL_Event event{};
    event.key.type = SDL_EVENT_KEY_DOWN;
    event.key.key = code;
    editor.Process(event);
  };
  auto button = [&](SDL_GamepadButton code) {
    SDL_Event event{};
    event.gbutton.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    event.gbutton.button = Uint8(code);
    editor.Process(event);
  };
  key(SDLK_RETURN);
  key(SDLK_APOSTROPHE);
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  key(SDLK_GRAVE);
  button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
  button(SDL_GAMEPAD_BUTTON_SOUTH);  // 捕获第二列的 Y
  button(SDL_GAMEPAD_BUTTON_SOUTH);  // 改为已占用的 A
  button(SDL_GAMEPAD_BUTTON_SOUTH);  // 确认交换
  button(SDL_GAMEPAD_BUTTON_EAST);
  const auto* result = editor.Result();
  Require(result && result->keys[0] == 39 && result->keys[6] == 96 &&
              result->keys[16] == SDLK_UP && result->buttons[6] == 1 &&
              result->buttons[8] == 4 &&
              result->buttons[16] == SDL_GAMEPAD_BUTTON_LEFT_STICK + 1,
          "keyboard or gamepad bindings changed during migration");
  std::copy(result->keys.begin(), result->keys.end(), prefs.keys.begin());
  prefs.buttons = result->buttons;
}

// 使用构建目录的专用临时文件，验证保存值不会影响安装目录中的玩家配置。
void RoundTrip(const std::filesystem::path& folder) {
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto temp = folder / ("options-" + std::to_string(stamp));
  Require(std::filesystem::create_directory(temp), "create test directory");
  auto file = temp / "preferences.json";
  auto p = anydiva::Preferences::Load(file);
  p.system.window = {1, 2, 1920, 1080};
  p.system.quality = {85, 2, 4};
  p.system.audio_device = "机箱音频";
  p.system.auto_save = false;
  p.dlc_enabled = false;
  p.menu_language = "tw";
  EditBindings(p);
  Require(p.Save(file), "save preferences");
  auto q = anydiva::Preferences::Load(file);
  Require(q.error.empty() && q.system == p.system && !q.dlc_enabled &&
              q.menu_language == "tw" && q.keys == p.keys &&
              q.buttons == p.buttons,
          "preference round trip");
  std::filesystem::remove(file);
  std::filesystem::remove(temp);
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Timeout();
    DisplaySizes();
    DisplayAndGraphics();
    GraphicsPresets();
    RootCommands();
    RenderResolution();
    ArchiveStatus();
    if (argc == 2)
      RoundTrip(argv[1]);
    std::cout << "ROM option transactions passed\n";
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
