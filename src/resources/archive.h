#ifndef ANYDIVA_SRC_RESOURCES_ARCHIVE_H_
#define ANYDIVA_SRC_RESOURCES_ARCHIVE_H_

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace anydiva {
/// 枚举本地 FARC 的目录，保留归档内的原始顺序和名称大小写。目录损坏时抛出异常。
std::vector<std::string> ArchiveNames(const std::filesystem::path& path);
/// 读取单个成员并返回调用方独占的字节。成员不存在、为空或超过预算时抛出异常。
std::vector<uint8_t> ArchiveRead(const std::filesystem::path& path,
                                 std::string_view member);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_ARCHIVE_H_
