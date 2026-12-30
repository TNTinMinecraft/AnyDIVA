#ifndef ANYDIVA_SRC_PLATFORM_RESOURCE_PATH_H_
#define ANYDIVA_SRC_PLATFORM_RESOURCE_PATH_H_

#include <filesystem>

namespace anydiva::platform {

/// 检查最后一个路径分量。调用方逐层检查父目录，并单独确认文件或目录类型。
/// 可选资源允许缺失，访问失败与重定向需要由调用方分别处理。
enum class ResourcePathState { kPlain, kMissing, kRedirected, kInaccessible };

[[nodiscard]] ResourcePathState InspectResourcePath(
    const std::filesystem::path& path);

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_RESOURCE_PATH_H_
