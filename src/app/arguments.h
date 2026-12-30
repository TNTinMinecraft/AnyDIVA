#ifndef ANYDIVA_SRC_APP_ARGUMENTS_H_
#define ANYDIVA_SRC_APP_ARGUMENTS_H_

#include <filesystem>
#include <iosfwd>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "player/player.h"

namespace anydiva {
/// 在挂载曲库、初始化 SDL 和创建窗口前可独立验证的启动选项。
struct Launch {
  Options options;
  std::string asset_query;  ///< 只读查询，不创建窗口或写入偏好。
  bool choose_rom{}, explicit_rom{}, help{}, version{};

  /// 非交互入口只读挂载参数，不接收玩家偏好指针，也不写入配置和存档。
  bool Interactive() const {
    return asset_query.empty() && !help && !version && !options.check &&
           !options.trace_frames && options.action.empty();
  }

  /// 只应用没有在命令行指定的字段，保留用户显式指定的零值和默认值。
  void ApplyPreferences(std::shared_ptr<Preferences> prefs);

  /// argv 包含程序名，路径和文本按 UTF-8 解释。宿主可传入应用私有目录的绝对路径。
  static Launch Parse(std::span<const std::string> argv,
                      const std::filesystem::path& home,
                      const std::filesystem::path& data_dir = {});

 private:
  // --aa 与 --scale 的未指定值已有 -1，其余选项需要独立区分显式输入。
  bool has_mods_{}, has_dlc_{};
  bool has_msaa_{}, has_offset_{}, has_branch_{}, has_style_{};
};

/// 将实际编译的项目版本写入输出流。完整帮助也可在没有 ROM 时使用。
void PrintUsage(std::ostream& output, bool version_only);
/// 只有独立的桌面回归命令从曲库入口启动。离线审计不会构造 Renderer。
bool DesktopCheck(std::string_view action);
/// 创建诊断输出前拒绝 ROM 本身及其子目录。程序就在资源根时，只允许同级的默认 checks。
void ValidateOutput(const std::filesystem::path& output,
                    const std::filesystem::path& rom,
                    const std::filesystem::path& home = {});
}  // namespace anydiva

#endif  // ANYDIVA_SRC_APP_ARGUMENTS_H_
