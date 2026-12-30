#ifndef ANYDIVA_SRC_APP_STARTUP_H_
#define ANYDIVA_SRC_APP_STARTUP_H_

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace anydiva {

struct Launch;
struct Options;
struct Rom;

/// 窗口初始化前的文件检查，不解析曲库。可选索引缺失只形成警告。
struct StartupReport {
  std::filesystem::path requested;
  std::filesystem::path resolved;
  std::vector<std::filesystem::path> candidates;
  std::vector<std::string> errors;
  std::vector<std::string> warnings;
  bool directory = false;
  bool index = false;
  bool nested = false;

  /// 目录和主表通过基本检查后才能尝试挂载，不保证表内曲目有效。
  bool Valid() const { return directory && index && errors.empty(); }

  /// 以 UTF-8 汇总实际目录、错误和可选表警告，供控制台与恢复对话框使用。
  std::string Summary() const;
};

/// 未指定路径时只检查程序所在目录和它的 rom 子目录。显式请求只检查给定位置。
StartupReport InspectStartup(const std::filesystem::path& home,
                             const std::filesystem::path& requested = {},
                             const std::filesystem::path& data_dir = {});
/// 在主线程打开系统目录选择器。取消时返回空值，不支持时提示使用显式路径。
std::optional<std::filesystem::path> ChooseRomDirectory(
    const std::filesystem::path& initial = {});

/// 默认只处理显式选择。提供 retry 时，允许首次选择和挂载失败后重选。
struct StartupDialogs {
  decltype(&ChooseRomDirectory) choose = ChooseRomDirectory;
  bool (*retry)(const char* reason) = nullptr;
};

/// 取消时返回 false，原偏好保持不变。未启用恢复对话框时直接报告挂载错误。
bool MountStartupLibrary(Launch& request, Rom& library,
                         StartupDialogs dialogs = {});
/// 检查并规范化配置中的目录。仅当允许交互时才提示重新选择，失败不改原配置。
bool RecoverRom(Options& options, const std::filesystem::path& home,
                bool allow_dialog);
/// 只有实际解析成功才更新 options.rom。显式指定的目录不跨安装回退。
Rom OpenLibrary(Options& options, bool explicit_rom = false);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_APP_STARTUP_H_
