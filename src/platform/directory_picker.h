#ifndef ANYDIVA_SRC_PLATFORM_DIRECTORY_PICKER_H_
#define ANYDIVA_SRC_PLATFORM_DIRECTORY_PICKER_H_

#include <filesystem>
#include <optional>

namespace anydiva::platform {

/// 在主线程同步选择目录。取消时返回空值，不提供对话框的构建抛出异常。
std::optional<std::filesystem::path> PickRomDirectory(
    const std::filesystem::path& initial);

#ifdef __APPLE__
/// 仅 macOS 桌面入口使用。用户同意重新选择目录时返回 true。
bool RetryRomDirectory(const char* error);
#endif

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_DIRECTORY_PICKER_H_
