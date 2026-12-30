#ifndef ANYDIVA_SRC_PLATFORM_DIRECTORY_PICKER_H_
#define ANYDIVA_SRC_PLATFORM_DIRECTORY_PICKER_H_

#include <filesystem>
#include <optional>

namespace anydiva::platform {

/// 在主线程同步选择目录。取消时返回空值，不提供对话框的构建抛出异常。
std::optional<std::filesystem::path> PickRomDirectory(
    const std::filesystem::path& initial);

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_DIRECTORY_PICKER_H_
