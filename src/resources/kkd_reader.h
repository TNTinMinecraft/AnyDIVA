#ifndef ANYDIVA_SRC_RESOURCES_KKD_READER_H_
#define ANYDIVA_SRC_RESOURCES_KKD_READER_H_

#include <cstddef>
#include <cstdint>
#include <istream>
#include <string_view>
#include <vector>

struct farc;

namespace anydiva {
/// 仅借用当前打开的流。KKdLib 不持有路径，不会再次打开磁盘文件。
void ReadKkdDirectory(farc& archive, std::istream& input,
                      std::size_t directory_bytes);
/// 从同一流按需读取一个成员。每个请求独占目录和游标。
std::vector<std::uint8_t> ReadKkdMember(farc& archive, std::istream& input,
                                        std::string_view name,
                                        std::uintmax_t length,
                                        std::size_t limit);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_KKD_READER_H_
