#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

#include "actors/shirt.h"
#include "app/arguments.h"
#include "app/preferences.h"
#include "app/startup.h"
#include "debug/audit.h"
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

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

// 对话框在主线程打开。取消选择时直接返回，保留旧偏好与当前目录。
bool SelectLibrary(Launch& request) {
  auto selected = ChooseRomDirectory(request.options.rom);
  if (!selected)
    return false;
  request.choose_rom = request.explicit_rom = true;
  request.options.rom = *selected;
  return true;
}

// 只在显式 --choose-rom 时弹出目录选择器。其他路径错误交由顶层统一记录并返回。
int Start(const std::vector<std::string>& args, const fs::path& home) {
  // 自绘图案与偏好同目录。只在用户明确保存时写入，绝不修改 ROM。
  SetShirtDirectory(home / "shirts");
  auto request = Launch::Parse(args, home);
  if (request.help || request.version) {
    PrintUsage(std::cout, request.version);
    return 0;
  }
  auto& o = request.options;
  const auto config = home / "preferences.json";
  auto prefs = std::make_shared<Preferences>(
      Preferences::Load(config, !request.Interactive()));
  if (!prefs->error.empty())
    std::cerr << "preferences.json: " << prefs->error << '\n';
  request.ApplyPreferences(prefs);
  if (request.choose_rom && !SelectLibrary(request))
    return 0;
  // 保存命令行选定的入口。临时关闭模组时 source 可能落到该目录的 rom 子目录，
  // 若持久化这个内部路径，下次启动就会遗漏与 rom 同级的 config.toml 和 mods。
  const auto selected_root = o.rom;
  auto library = OpenLibrary(o, request.explicit_rom);
  // 未指定路径时保持相对配置或空值，移动便携目录后仍然有效。
  if (o.prefs && request.explicit_rom)
    o.prefs->rom_path = fs::absolute(selected_root).lexically_normal();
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
  ValidateOutput(o.output, library.source, home);
  if (o.check || o.trace_frames || !o.action.empty())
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
  std::vector<std::string> args;
  fs::path home;
  try {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    std::wstring buffer(32768, 0);
    auto n = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
    if (!n || n >= buffer.size())
      throw std::runtime_error("Cannot locate AnyDIVA.exe");
    home = fs::path(buffer.substr(0, n)).parent_path();
    std::unique_ptr<LPWSTR, decltype(&LocalFree)> wide(
        CommandLineToArgvW(GetCommandLineW(), &argc), &LocalFree);
    if (!wide)
      throw std::runtime_error("Invalid command line");
    for (int i = 0; i < argc; ++i) {
      auto s = fs::path(wide.get()[i]).u8string();
      args.emplace_back(reinterpret_cast<const char*>(s.c_str()));
    }
#else
    home = fs::canonical(argv[0]).parent_path();
    args.assign(argv, argv + argc);
#endif
    return anydiva::Start(args, home);
  } catch (const std::exception& e) {
    std::cerr << "AnyDIVA: " << e.what() << '\n';
    if (!home.empty())
      std::ofstream(home / "AnyDIVA.log", std::ios::app) << e.what() << '\n';
    return 1;
  }
}
