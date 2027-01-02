#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

#ifdef __APPLE__
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#endif

#include "actors/shirt.h"
#include "app/arguments.h"
#include "app/preferences.h"
#include "app/startup.h"
#include "debug/audit.h"
#include "platform/directory_picker.h"
#include "platform/platform.h"

namespace anydiva {
namespace fs = std::filesystem;

namespace {

// 同曲可同时缺少多种资源，诊断保留全部原因，便于核对模组打包。
std::string MissingAssets(const FilteredSong& song) {
  std::string result;
  if (song.missing_audio)
    result += " audio";
  if (song.missing_chart)
    result += " chart";
  if (song.missing_movie)
    result += " video";
  if (song.missing_motion)
    result += " motion";
  if (song.missing_stage)
    result += " stage";
  if (song.missing_backdrop)
    result += " backdrop";
  return result;
}

bool MountLibrary(Launch& request, Rom& library, bool no_arguments) {
#ifdef __APPLE__
  if (no_arguments || request.choose_rom) {
    // 让 SDL 首先注册 Cocoa 应用，保留菜单栏和 Cmd+Q 的退出确认。
    SDL_SetMainReady();
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
      throw std::runtime_error(SDL_GetError());

    struct PanelVideo {
      ~PanelVideo() { SDL_QuitSubSystem(SDL_INIT_VIDEO); }
    } video;

    StartupDialogs dialogs;
    dialogs.retry = [](const char* reason) {
      std::cerr << "AnyDIVA: " << reason << '\n';
      return platform::RetryRomDirectory(reason);
    };
    return MountStartupLibrary(request, library, dialogs);
  }
#endif
  return MountStartupLibrary(request, library);
}

int Start(Launch request, bool no_arguments, fs::path& log_dir) {
  if (request.help || request.version) {
    PrintUsage(std::cout, request.version);
    return 0;
  }
  auto& o = request.options;
  const auto& data = o.DataDirectory();
  // 便携版在曲库缺失时也记录启动错误。其他目录先确认不会写进实际挂载的资源树。
  if (data == o.home)
    log_dir = data;
  const auto config = data / "preferences.json";
  auto prefs = std::make_shared<Preferences>(
      Preferences::Load(config, !request.Interactive()));
  if (!prefs->error.empty())
    std::cerr << "preferences.json: " << prefs->error << '\n';
  request.ApplyPreferences(prefs);
  Rom library;
  if (!MountLibrary(request, library, no_arguments))
    return 0;
  log_dir = data;
  SetShirtDirectory(data / "shirts");
  if (library.mount)
    std::cout << "Assets: " << library.mount->Summary() << ", "
              << library.songs.size() << " songs\n";
  // 诊断使用当前挂载的计数，不能用下次启动的偏好代替已经打开的包。
  if (o.action == "--probe" && library.mount) {
    const auto& language = o.assets.language;
    std::cout << "Resource language=" << (language == "base" ? "ja" : language)
              << " DLC=" << (o.assets.dlc ? "on" : "off")
              << " packages=" << library.mount->DlcCount() << "/"
              << library.mount->InstalledDlcCount()
              << " (loaded/installed) filtered="
              << library.filtered_songs.size() << "\n";
    for (const auto& song : library.filtered_songs)
      std::cout << "Filtered PV" << song.id << MissingAssets(song) << "\n";
  }
  if (!request.asset_query.empty()) {
    const auto file = library.Local(request.asset_query);
    const auto source = AssetSource(file);
    if (!source.empty())
      std::cout << source << " (" << AssetSize(file) << " bytes)\n";
    const auto extra = AssetTables(file);
    for (const auto& row : extra)
      std::cout << "+ " << AssetSource(row) << "\n";
    if (source.empty() && extra.empty()) {
      std::cerr << "ROM entry not found: " << request.asset_query << "\n";
      return 3;
    }
    return 0;
  }
  if (o.pv && !library.Find(o.pv)) {
    for (const auto& song : library.filtered_songs) {
      if (song.id == o.pv)
        throw std::invalid_argument(
            "PV " + std::to_string(o.pv) +
            " unavailable with DLC off. Missing:" + MissingAssets(song));
    }
    throw std::invalid_argument("PV not found: " + std::to_string(o.pv));
  }
  if (o.action == "--check-reload") {
    o.prefs = std::make_shared<Preferences>(Preferences::Defaults());
    o.prefs->auto_preview = false;
    o.prefs->writable = false;
    o.menu = "imgui";
    if (o.menu_language.empty())
      o.menu_language = o.assets.language == "base" ? "ja" : o.assets.language;
  }
  ValidateOutput(o.output, library.source, o.home);
  if (request.Interactive())
    fs::create_directories(data);
  if (o.check || o.Tracing() || !o.action.empty())
    fs::create_directories(o.output);
  if (!o.action.empty() && !DesktopCheck(o.action))
    return Audit(library, o.output, o.action, o.pv, o.branch);
  return Run(std::move(library), o);
}
}  // namespace
}  // namespace anydiva

// Windows 使用 UTF-16 原始命令行，避免中文安装路径被本地代码页改写。失败时同时输出控制台和启动日志。
int main(int argc, char** argv) {
  namespace fs = std::filesystem;
  fs::path log_dir;
  try {
    anydiva::platform::ConfigureConsoleUtf8();
    const auto home = anydiva::platform::ExecutableDirectory(argc, argv);
    auto args = anydiva::platform::CommandLineUtf8(argc, argv);
    return anydiva::Start(anydiva::Launch::Parse(args, home), args.size() == 1,
                          log_dir);
  } catch (const std::exception& e) {
    std::cerr << "AnyDIVA: " << e.what() << '\n';
    if (!log_dir.empty()) {
      std::error_code ec;
      fs::create_directories(log_dir, ec);
      if (!ec)
        std::ofstream(log_dir / "AnyDIVA.log", std::ios::app) << e.what() << '\n';
    }
    return 1;
  }
}
