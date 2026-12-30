#include <algorithm>
#include <chrono>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include "app/preferences.h"
#include "menu/menu_language.h"
#include "menu/settings_layout.h"
#include "pipeline/pipeline.h"
#include "pipeline/render.h"
#include "player/checks.h"
#include "player/library_reload.h"
#include "player/show_load.h"

namespace anydiva::player {
namespace {
using Result = LibraryHost::Result;

void Require(bool ok, const char* why) {
  if (!ok)
    throw std::runtime_error(why);
}

// 标题随语言改变，编号和实际挂载目录独立于显示名称。
std::map<int, std::string> Titles(const Rom& rom) {
  std::map<int, std::string> result;
  for (const auto& song : rom.songs)
    result.emplace(song.id, song.title);
  return result;
}

int Language(std::string_view code) {
  for (int i = 0; i < static_cast<int>(kMenuLanguages.size()); ++i)
    if (kMenuLanguages[i].code == code)
      return i;
  throw std::runtime_error("No active menu language");
}
}  // namespace

void TestReload(LibraryHost& host, const Options& options, Renderer& renderer) {
  Require(options.prefs && !options.prefs->writable,
          "Reload check must be read-only");
  const auto initial = Titles(host->rom);
  const auto language = options.menu_language;
  const auto other = language == "en" ? "ja" : "en";
  const bool dlc = options.assets.dlc;
  const bool preferred = options.prefs->dlc_enabled;
  const bool packed = host->rom.mount && host->rom.mount->InstalledDlcCount();
  size_t captures = 0;
  const auto draw = [&](const std::string& name = {}) {
    SDL_PumpEvents();
    Require(renderer.begin(), "No drawable frame for reload check");
    host->menu.Draw(renderer);
    if (!name.empty())
      ++captures;
    renderer.end(name.empty() ? "" : ShowLoad::PathText(options.output / name));
  };

  // 走真实菜单按键和正式异步挂载。故障只在测试内临时指向不存在的目录，原文件不动。
  const auto apply = [&](const std::string& name, std::string_view target,
                         bool toggle, Result expected) {
    const auto old_root = host->rom.root;
    const auto source = host->rom.source;
    const auto old_options = options.prefs;
    const auto old_language = options.menu_language;
    const int old_percent = host->menu.RenderPercent();
    const int scene_percent = renderer.Graphics().Settings().quality.percent;
    const bool old_dlc = options.assets.dlc;
    std::weak_ptr<AssetMount> previous = host->rom.mount;
    draw();
    const bool resource_menu = host->menu.RomMode();
    host->menu.Key(SDLK_o, false);
    draw();
    // 原版扩展页没有 ImGui 的窗口模式行。
    const int language_row = menu_settings::kLanguage - int(resource_menu);
    for (int i = 0; i < language_row; ++i) {
      if (i == menu_settings::kRenderPercent && expected != Result::kCommitted)
        host->menu.Key(
            scene_percent == SceneQuality::kMinPercent ? SDLK_RIGHT : SDLK_LEFT,
            false);
      host->menu.Key(SDLK_DOWN, false);
    }
    const int steps = Language(target) - Language(old_language);
    for (int i = 0; i < std::abs(steps); ++i)
      host->menu.Key(steps > 0 ? SDLK_RIGHT : SDLK_LEFT, false);
    if (toggle) {
      host->menu.Key(SDLK_DOWN, false);
      host->menu.Key(SDLK_RIGHT, false);
    }
    draw();
    host->menu.Key(SDLK_RETURN, false);
    draw();
    if (expected == Result::kFailed)
      host->rom.source = options.output / "absent-source";
    Require(host.Update() == Result::kPending, "No asynchronous asset request");
    host->rom.source = source;
    if (expected == Result::kCancelled)
      host->menu.Key(SDLK_ESCAPE, false);
    Require(options.prefs == old_options && host->rom.root == old_root,
            "Changed mount before transaction finished");
    Require(host->menu.RenderPercent() == old_percent &&
                renderer.Graphics().Settings().quality.percent == scene_percent,
            "Changed resolution while reload was pending");
    draw(name + "-pending");
    const auto start = std::chrono::steady_clock::now();
    int frames = 0;
    Result result;
    while ((result = host.Update()) == Result::kPending) {
      Require(
          std::chrono::steady_clock::now() - start < std::chrono::minutes(3),
          "Timed out waiting for library");
      ++frames;
      draw();
      SDL_Delay(5);
    }
    if (result != expected)
      throw std::runtime_error(name + ": unexpected mount result " +
                               host->menu.error);
    Require(
        !host.Pending() && !host->menu.Take() && host.Update() == Result::kIdle,
        "Reload left a queued launch or another mount");
    if (expected == Result::kCommitted) {
      Require(previous.expired(), "Previous virtual root still held");
      Require(options.menu_language == target &&
                  options.assets.dlc == (old_dlc != toggle) &&
                  options.prefs->menu_language == target &&
                  options.prefs->dlc_enabled ==
                      (toggle ? !old_dlc : old_options->dlc_enabled),
              "Active or saved resource flags disagree");
      if (packed)
        Require(host->rom.root != old_root &&
                    (host->rom.mount->DlcCount() > 0) == options.assets.dlc,
                "CPK files did not follow the switch");
      Require(options.prefs->pv && host->rom.Find(options.prefs->pv),
              "Active selection points outside new mount");
      Require(host->menu.error.empty(), "Reloaded menu not usable");
    } else {
      Require(
          host->rom.root == old_root && options.prefs == old_options &&
              options.assets.dlc == old_dlc &&
              host->menu.RenderPercent() == old_percent &&
              renderer.Graphics().Settings().quality.percent == scene_percent &&
              options.menu_language == old_language &&
              (host->menu.error.empty() == (expected == Result::kCancelled)),
          "Failed or cancelled reload did not roll back");
    }
    draw();
    draw(name + "-result");
    std::cout << name << " lang=" << options.menu_language
              << " DLC=" << options.assets.dlc
              << " songs=" << host->rom.songs.size()
              << " filtered=" << host->rom.filtered_songs.size()
              << " pending_frames=" << frames
              << " selected=" << options.prefs->pv << '\n';
    host->menu.error.clear();
  };

  apply("cancel", other, false, Result::kCancelled);
  apply("failure", other, false, Result::kFailed);
  apply("language", other, false, Result::kCommitted);
  Require(options.prefs->dlc_enabled == preferred,
          "Language committed CLI DLC override");
  const auto translated = Titles(host->rom);
  int changed = 0;
  for (const auto& [id, title] : translated)
    if (initial.contains(id) && initial.at(id) != title)
      ++changed;
  if (packed) {
    const auto selected = options.prefs->pv;
    apply("dlc", other, true, Result::kCommitted);
    for (const auto& missing : host->rom.filtered_songs)
      Require(!host->rom.Find(missing.id),
              "Unavailable song remained selectable");
    apply("restore-dlc", other, true, Result::kCommitted);
    Require(options.prefs->pv == selected,
            "DLC round-trip lost active selection");
    Require(Titles(host->rom) == translated,
            "DLC round-trip changed song list");
  }
  apply("restore-language", language, false, Result::kCommitted);
  Require(Titles(host->rom) == initial && options.assets.dlc == dlc,
          "Original titles or DLC state not restored");
  // 同一渲染设备切换回 ROM 选项页面，核对图集、选项行和返回路径。
  host->menu.Key(SDLK_F7, false);
  draw();
  Require(host->menu.MenuPage() == "songs", "No ROM selector");
  host->menu.Key(SDLK_ESCAPE, false);
  host->menu.Key(SDLK_UP, false);
  host->menu.Key(SDLK_RETURN, false);
  draw("rom-options");
  Require(host->menu.MenuPage() == "options", "No ROM options");
  apply("rom-language", other, false, Result::kCommitted);
  Require(host->menu.MenuPage() == "options" && Titles(host->rom) == translated,
          "Language reload left ROM options or used wrong titles");
  apply("rom-restore", language, false, Result::kCommitted);
  Require(host->menu.MenuPage() == "options" && Titles(host->rom) == initial,
          "ROM options round-trip failed");
  renderer.VerifyCaptures(captures);
  std::cout << "Reload verified titles_changed=" << changed
            << " captures=" << captures << '\n';
}
}  // namespace anydiva::player
