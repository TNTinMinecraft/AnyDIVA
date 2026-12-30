#include "platform/resource_path.h"

#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace anydiva::platform {

ResourcePathState InspectResourcePath(const std::filesystem::path& path) {
  using State = ResourcePathState;
#ifdef _WIN32
  // symlink_status 无法保证识别所有重解析点。属性查询同时覆盖目录联接点，
  // 避免在逐项索引和播放时对每个路径分量重复查询。
  const auto attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
      return State::kMissing;
    return State::kInaccessible;
  }
  const bool redirected = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
  std::error_code error;
  const auto status = std::filesystem::symlink_status(path, error);
  // 缺失时标准库可同时返回 not_found 和系统错误码，先判断文件状态。
  if (status.type() == std::filesystem::file_type::not_found)
    return State::kMissing;
  if (error || !std::filesystem::status_known(status))
    return State::kInaccessible;
  const bool redirected = std::filesystem::is_symlink(status);
#endif
  return redirected ? State::kRedirected : State::kPlain;
}

}  // namespace anydiva::platform
