#include "app/startup.h"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>

#include "player/player.h"
#include "resources/asset_io.h"
#include "resources/rom.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace anydiva {
namespace fs = std::filesystem;

namespace {
// Windows 当前代码页可能无法表示组合文字路径，诊断始终使用 UTF-8。
std::string Text(const fs::path& path) {
  const auto value = path.u8string();
  return {reinterpret_cast<const char*>(value.data()), value.size()};
}

// 预检只接受文件，无法访问的路径由调用方报告。
bool Regular(const fs::path& path) {
  return AssetIsFile(path);
}

// 显式配置的目录可能已被移动或离线。
bool Directory(const fs::path& path) {
  std::error_code ec;
  return fs::is_directory(path, ec) && !ec;
}

// 路径尚不存在时也保留可读的绝对路径，供后续错误报告与查重。
fs::path Normalized(fs::path path) {
  if (path.empty())
    return {};
  std::error_code ec;
  auto absolute = fs::absolute(path, ec);
  if (ec)
    absolute = path;
  auto normal = fs::weakly_canonical(absolute, ec);
  return ec ? absolute.lexically_normal() : normal;
}

// 区分主表不存在与存在但不可读，便于给出准确的修复提示。
bool HasIndex(const fs::path& path) {
  return Regular(path / "pv_db.txt") || Regular(path / "diva_main.cpk");
}

// 只检查首字节。完整语法与 DLC 合并交给 Rom::Open。
bool ReadableTable(const fs::path& file) {
  if (!Regular(file))
    return false;
  std::ifstream in(file, std::ios::binary);
  return in && in.peek() != std::char_traits<char>::eof();
}

// 同时允许选择 Steam_DLC 和 rom。父目录的空占位文件不能遮蔽可读的子目录。
fs::path ResolveRoot(const fs::path& path, bool& nested) {
  nested = false;
  auto root = Normalized(path);
  if (root.filename() == "diva_main.cpk" && Regular(root))
    root = root.parent_path();
  if (root.empty() || !Directory(root))
    return {};
  if (ReadableTable(root / "pv_db.txt") || Regular(root / "diva_main.cpk"))
    return root;
  // 子目录仅用于解包 ROM。先在原路径上验证普通文件，避免规范化绕过链接检查。
  // 另一个安装的主包若位于 rom 内，必须显式指定该安装的路径。
  const auto child = root / "rom";
  if (!Regular(child / "diva_main.cpk") && Regular(child / "pv_db.txt") &&
      (!HasIndex(root) || ReadableTable(child / "pv_db.txt"))) {
    nested = true;
    return child;
  }
  return root;
}

#ifdef _WIN32
// 目录选择器创建完成后才可设置起始位置。路径由同步调用方持有。
int CALLBACK BrowseCallback(HWND window, UINT message, LPARAM, LPARAM data) {
  if (message == BFFM_INITIALIZED && data) {
    SendMessageW(window, BFFM_SETSELECTIONW, TRUE, data);
  }
  return 0;
}
#endif
}  // namespace

std::string StartupReport::Summary() const {
  std::ostringstream out;
  if (Valid()) {
    out << "ROM ready: " << Text(resolved);
    if (nested)
      out << " (nested rom directory)";
  } else {
    out << "ROM is not ready";
    if (!requested.empty())
      out << " at " << Text(requested);
    for (const auto& error : errors)
      out << "\n- " << error;
  }
  for (const auto& warning : warnings)
    out << "\n- " << warning;
  return out.str();
}

StartupReport InspectStartup(const fs::path& home, const fs::path& requested) {
  StartupReport report;
  report.requested = Normalized(requested.empty() ? home : requested);
  // 只检查被指定的一个根，没有指定时以 EXE 所在目录为根。
  report.candidates.push_back(report.requested);
  bool nested = false;
  const auto root = ResolveRoot(report.requested, nested);
  report.nested = nested;
  report.resolved = root;
  report.directory = !root.empty() && Directory(root);
  report.index = report.directory && HasIndex(root);
  if (!report.directory) {
    report.errors.push_back("ROM directory does not exist: " +
                            Text(report.requested));
    return report;
  }
  if (!report.index) {
    report.errors.push_back("Missing diva_main.cpk or rom/pv_db.txt in " +
                            Text(root));
    report.errors.push_back("Pass --cpk or --rom, or set romPath in " +
                            Text(home / "preferences.json"));
    return report;
  }
  if (Regular(root / "diva_main.cpk")) {
    std::ifstream package(root / "diva_main.cpk", std::ios::binary);
    char magic[4]{};
    if (!package.read(magic, 4) || std::string_view(magic, 4) != "CPK ") {
      report.errors.push_back("Invalid CPK header in " + Text(root));
      report.index = false;
    }
    return report;
  }
  if (!ReadableTable(root / "pv_db.txt")) {
    report.errors.push_back("ROM index pv_db.txt is empty or unreadable");
    report.index = false;
    return report;
  }
  // 不完整安装仍可能播放视频。此处只要求主表存在，补丁和 DLC 由挂载阶段合并。
  for (auto table :
       {"pv_field.txt", "stage_data.bin", "objset/obj_db.bin",
        "objset/tex_db.bin", "rob/mot_db.farc", "bone_data.bin",
        "auth_3d/auth_3d_db.bin", "2d/aet_db.bin", "2d/spr_db.bin"}) {
    if (!ReadableTable(root / table))
      report.warnings.push_back("Missing, empty or unreadable base table: " +
                                std::string(table));
  }
  return report;
}

std::optional<fs::path> ChooseRomDirectory(const fs::path& initial) {
#ifdef _WIN32
  const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  BROWSEINFOW browse{};
  browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  std::wstring title = L"请选择含 diva_main.cpk 的游戏目录或已解包的 ROM 目录";
  browse.lpszTitle = title.c_str();
  const std::wstring start = initial.wstring();
  browse.lpfn = BrowseCallback;
  browse.lParam = reinterpret_cast<LPARAM>(start.c_str());
  PIDLIST_ABSOLUTE list = SHBrowseForFolderW(&browse);
  if (!list) {
    if (SUCCEEDED(apartment))
      CoUninitialize();
    return {};
  }
  wchar_t buffer[MAX_PATH]{};
  const bool ok = SHGetPathFromIDListW(list, buffer) != FALSE;
  CoTaskMemFree(list);
  if (SUCCEEDED(apartment))
    CoUninitialize();
  if (!ok)
    return {};
  return fs::path(buffer);
#else
  (void)initial;
  return {};
#endif
}

bool RecoverRom(Options& options, const fs::path& home, bool allow_dialog) {
  auto report = InspectStartup(home, options.rom);
  if (report.Valid()) {
    options.rom = report.resolved;
    return true;
  }
  if (!allow_dialog)
    return false;
  auto selected = ChooseRomDirectory(options.rom.empty() ? home : options.rom);
  if (!selected)
    return false;
  report = InspectStartup(home, *selected);
  if (!report.Valid())
    return false;
  options.rom = report.resolved;
  return true;
}

Rom OpenLibrary(Options& options, bool explicit_rom) {
  if (explicit_rom && options.rom.empty())
    throw std::invalid_argument("--rom requires a directory");
  const auto report = InspectStartup(options.home, options.rom);
  if (!report.Valid())
    throw std::runtime_error(report.Summary());

  // 索引损坏和路径缺失一律上报，避免用相邻目录替换失效的明确配置。
  try {
    // 校验使用实际的 rom 子目录。若入口还提供同级模组，则必须保留父目录作为
    // 挂载根，才能找到其 config.toml 和 mods。空占位的 pv_db.txt 仍让位给子目录。
    const bool nested_game = report.nested && options.assets.mods &&
                             !Regular(report.requested / "pv_db.txt") &&
                             (Regular(report.requested / "config.toml") ||
                              Directory(report.requested / "mods"));
    auto rom = Rom::Open(nested_game ? report.requested : report.resolved,
                         options.assets);
    options.rom = rom.source;
    return rom;
  } catch (const std::runtime_error& error) {
    throw std::runtime_error("Failed to load ROM at " + Text(report.resolved) +
                             ": " + error.what());
  }
}
}  // namespace anydiva
