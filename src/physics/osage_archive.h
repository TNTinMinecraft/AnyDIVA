#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_ARCHIVE_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_ARCHIVE_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#include <zlib.h>

#include "resources/asset_io.h"

namespace anydiva::rig {

// 索引只保存大端目录。SKP / OPD 的成员按需从同一挂载重新打开，不把大包解压进内存。
class OsageArchive {
  struct Entry {
    std::uint32_t offset, stored, size;
    bool packed;
  };

  std::filesystem::path path_;
  std::unordered_map<std::string, Entry> index_;
  std::vector<std::string> members_;

  static std::string Key(std::string_view value) {
    std::string name(value);
    for (char& c : name)
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    return name;
  }

  static std::uint32_t Big(const char* p) {
    auto b = reinterpret_cast<const std::uint8_t*>(p);
    return std::uint32_t(b[0]) << 24 | b[1] << 16 | b[2] << 8 | b[3];
  }

 public:
  // FARC 的每项自带压缩标志，FArC 用非零原长表示 gzip，FArc 全部直存。
  // limit 约束单成员的存储和解压长度，目录本身另受 32 MiB 与 30 万项限制。
  explicit OsageArchive(const std::filesystem::path& path,
                        unsigned limit = 8u << 20, bool enumerate = false)
      : path_(path) {
    std::error_code ec;
    if (!AssetIsFile(path, ec))
      return;
    AssetInput input(path, std::ios::binary | std::ios::ate);
    const auto length = input.tellg();
    if (length < 12)
      return;
    char header[32]{};
    if (!input.seekg(0).read(header, 12))
      return;
    const std::string_view magic(header, 4);
    const bool extended = magic == "FARC";
    if (!extended && magic != "FArC" && magic != "FArc")
      return;
    const auto bytes = Big(header + 4);
    const unsigned prefix = extended ? 24 : 4;
    const unsigned stride = extended ? 16 : magic == "FArC" ? 12 : 8;
    if (bytes <= prefix || bytes - prefix > (32u << 20) || bytes + 8 > length)
      return;
    const auto capacity = std::min(300000u, (bytes - prefix) / (stride + 2));
    unsigned count = capacity;
    if (extended) {
      if ((Big(header + 8) != 2 && Big(header + 8) != 0) ||
          !input.read(header + 12, 20) || Big(header + 28) != 16)
        return;
      count = Big(header + 24);
      if (count > capacity)
        return;
    }
    std::string directory(bytes - prefix, '\0');
    if (!input.read(directory.data(), directory.size()))
      return;
    index_.reserve(extended ? count : std::min(count, 4096u));
    std::size_t pos = 0;
    for (unsigned i = 0; i < count && pos < directory.size(); ++i) {
      const auto end = directory.find('\0', pos);
      if (end == std::string::npos || end <= pos ||
          end + 1 + stride > directory.size())
        break;
      const auto* p = directory.data() + end + 1;
      const auto offset = Big(p), stored = Big(p + 4);
      auto size = stride >= 12 ? Big(p + 8) : 0;
      const auto flags = extended ? Big(p + 12) : size ? 2u : 0u;
      const std::string_view name(directory.data() + pos, end - pos);
      pos = end + 1 + stride;
      if (!flags && !size)
        size = stored;
      if (name.size() > 1024 || (flags != 0 && flags != 2) ||
          (!flags && size != stored) || !size || !stored || size > limit ||
          stored > limit || offset < bytes + 8 ||
          std::uint64_t(offset) + stored > std::uint64_t(length))
        continue;
      index_[Key(name)] = {offset, stored, size, flags == 2};
      if (enumerate)
        members_.emplace_back(name);
    }
  }

  // 仅在构造时请求枚举才保存原始大小写，不额外创建字符串副本。
  const std::vector<std::string>& Names() const { return members_; }

  // 读取单个成员。不存在、截断或 gzip 解压长度不符均返回空数据。
  std::vector<std::uint8_t> Read(std::string_view member) const {
    auto it = index_.find(Key(member));
    if (it == index_.end())
      return {};
    const auto& e = it->second;
    AssetInput input(path_, std::ios::binary);
    if (!input.seekg(e.offset))
      return {};
    std::vector<std::uint8_t> data(e.stored);
    if (!input.read(reinterpret_cast<char*>(data.data()), e.stored))
      return {};
    if (!e.packed)
      return data;
    std::vector<std::uint8_t> result(e.size);
    z_stream stream{};
    stream.next_in = data.data();
    stream.avail_in = e.stored;
    stream.next_out = result.data();
    stream.avail_out = e.size;
    if (inflateInit2(&stream, 15 + 16) != Z_OK)
      return {};
    auto status = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    if (status != Z_STREAM_END || stream.total_out != e.size)
      return {};
    return result;
  }
};
}  // namespace anydiva::rig

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_ARCHIVE_H_
