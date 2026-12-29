#ifndef ANYDIVA_SRC_RESOURCES_CPK_INDEX_H_
#define ANYDIVA_SRC_RESOURCES_CPK_INDEX_H_

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace anydiva {

/// 偏移均相对于当前包起点。toc_size 包含外层 16 字节块头，content_size 包含间隙。
struct CpkHeader {
  std::uint64_t toc_offset{};
  std::uint64_t toc_size{};
  std::uint64_t content_offset{};
  std::uint64_t content_size{};
  std::uint64_t package_size{};
  std::uint32_t file_count{};
  std::uint32_t alignment{};
};

/// 路径是以 / 分隔的 UTF-8 包内路径。offset 已换算至包起点，size 为磁盘长度。
struct CpkEntry {
  std::string name;
  std::uint64_t offset{};
  std::uint64_t size{};
  std::uint64_t extract_size{};
};

/// 输入从明文 @UTF 起始，允许表尾填充。按实际包长检查 TOC 和内容区。
/// 类型、字段或范围无效时抛出 std::runtime_error，不返回部分索引。
CpkHeader ParseCpkHeader(std::span<const std::uint8_t> utf,
                         std::uint64_t package_size);

/// 解析已剥离块头的明文 TOC，按原行顺序返回独立持有名称的目录。
/// 条目数、路径、对齐或包内范围无效时抛出 std::runtime_error。
std::vector<CpkEntry> ParseCpkToc(std::span<const std::uint8_t> utf,
                                  const CpkHeader& header);

}  // namespace anydiva
#endif  // ANYDIVA_SRC_RESOURCES_CPK_INDEX_H_
