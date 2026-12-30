#include "menu/option_menu.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "app/preferences.h"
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
  devices.displays = {{"first", {{1280, 720}, {1920, 1080}}},
                      {"second", {{1600, 900}}}};
  devices.audio = {"", "speaker"};
  anydiva::OptionValues values;
  values.system.window = {0, 0, 1280, 720};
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
  m.Key(SDLK_r, 21);
  Require(m.Prompt() == Dialog::kReset && !m.Yes(), "reset prompt");
  Require(m.Key(SDLK_y, 22) == Action::kPreview && m.Draft().theme == 1 &&
              m.Draft().volume[1] == .7f,
          "reset values");
  Require(m.Key(SDLK_y, 23) == Action::kKeep && m.Saved() == m.Draft(),
          "save preview");
  m.Key(SDLK_ESCAPE, 24);
  Require(m.Current() == Page::kTop && m.Row() == 0, "sound exit");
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
  m.Key(SDLK_n, 1);
  Require(m.Draft().system.window.display == 1, "cancel discard");
  m.Key(SDLK_ESCAPE, 1);
  m.Key(SDLK_y, 1);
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
  Require(m.Draft().system.quality.shadow == 2 &&
              m.Saved().system.quality.shadow == 3,
          "quality snapshot");
  m.Key(SDLK_RETURN, 2);
  m.PreviewFailed(2);
  Require(m.Draft() == m.Saved() && m.Prompt() == Dialog::kFailed,
          "device failure");
  m.Key(SDLK_RETURN, 3);
  m.Key(SDLK_ESCAPE, 3);
  Require(m.Current() == Page::kTop && m.Row() == 2, "restore focus");
}

void RootCommands() {
  auto m = MakeMenu();
  Require(m.Key(SDLK_o, 0) == Action::kExtended &&
              m.Key(SDLK_t, 0) == Action::kExtended &&
              m.Current() == Page::kTop,
          "keyboard O and gamepad Y open the same extended menu");
  m.Key(SDLK_UP, 1);
  Require(m.Row() == 5 && m.Rows() == 6, "wrap focus");
  m.Key(SDLK_RETURN, 2);
  Require(m.Key(SDLK_RETURN, 3) == Action::kNone, "save default must cancel");
  m.Key(SDLK_RETURN, 4);
  Require(m.Key(SDLK_y, 4) == Action::kSave, "manual save");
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
                reduced.RenderPixels(1080) == 724);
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
  Require(p.Save(file), "save preferences");
  auto q = anydiva::Preferences::Load(file);
  Require(q.error.empty() && q.system == p.system && !q.dlc_enabled &&
              q.menu_language == "tw",
          "preference round trip");
  std::filesystem::remove(file);
  std::filesystem::remove(temp);
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Timeout();
    DisplayAndGraphics();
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
