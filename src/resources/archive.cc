#include "resources/archive.h"

#include <optional>
#include <stdexcept>

#include <farc.hpp>

#include "physics/osage_archive.h"
#include "resources/asset_io.h"
#include "resources/kkd_reader.h"

namespace anydiva {
namespace {
namespace fs = std::filesystem;
constexpr size_t kMaxMember = 384u << 20;

// 用 UTF-8 标记出错的归档，在多语言 Windows 路径上避免 path.string() 再次抛出异常。
std::string ArchivePath(const fs::path& path) {
  const auto bytes = path.u8string();
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// 每次请求独占目录和文件句柄，异步舞台预取与前台调用不共享读取游标。
struct Archive {
  AssetInput input;
  std::uintmax_t length;
  farc data;
  std::optional<rig::OsageArchive> indexed;

  // 先检查文件、目录长度和资源上限。磁盘路径和挂载路径共用同一读取入口。
  explicit Archive(const fs::path& path) {
    std::error_code ec;
    if (!AssetIsFile(path, ec))
      throw std::runtime_error("Invalid ROM archive " + ArchivePath(path));
    length = AssetSize(path, ec);
    if (ec || length > (512u << 20))
      throw std::runtime_error("Invalid ROM archive " + ArchivePath(path));
    input.open(path, std::ios::binary);
    uint8_t header[12]{};
    if (!input.read(reinterpret_cast<char*>(header), 12) || header[0] != 'F' ||
        header[1] != 'A' || (header[2] | 32) != 'r' || (header[3] | 32) != 'c')
      throw std::runtime_error("Invalid FARC header " + ArchivePath(path));
    auto size =
        size_t(header[4]) << 24 | header[5] << 16 | header[6] << 8 | header[7];
    if (size < 4 || size > (4u << 20) || size + 8 > length)
      throw std::runtime_error("FARC directory exceeds archive " +
                               ArchivePath(path));
    // 服装和 OPD 旧式归档使用 16 字节目录项，按成员记录存储模式。
    const bool indexed_layout = header[2] == 'R' && header[3] == 'C' &&
                                !header[8] && !header[9] && !header[10] &&
                                (header[11] == 2 || header[11] == 0);
    if (indexed_layout) {
      input.close();
      indexed.emplace(path, kMaxMember, true);
      if (indexed->Names().empty())
        throw std::runtime_error("Empty FARC directory " + ArchivePath(path));
      return;
    }
    try {
      ReadKkdDirectory(data, input, size);
    } catch (const std::runtime_error& e) {
      throw std::runtime_error(ArchivePath(path) + ": " + e.what());
    }
    if (data.files.empty() || data.files.size() > 65536)
      throw std::runtime_error("Cannot open " + ArchivePath(path));
  }
};
}  // namespace

std::vector<std::string> ArchiveNames(const fs::path& path) {
  Archive a(path);
  if (a.indexed)
    return a.indexed->Names();
  std::vector<std::string> result;
  result.reserve(a.data.files.size());
  for (auto& entry : a.data.files)
    result.push_back(entry.name);
  return result;
}

std::vector<uint8_t> ArchiveRead(const fs::path& path,
                                 std::string_view member) {
  if (member.empty() || member.size() > 4096 ||
      member.find('\0') != member.npos)
    throw std::runtime_error("Invalid FARC member name");
  Archive a(path);
  try {
    auto bytes = a.indexed ? a.indexed->Read(member)
                           : ReadKkdMember(a.data, a.input, member, a.length,
                                           kMaxMember);
    if (bytes.empty())
      throw std::runtime_error("Invalid FARC member");
    return bytes;
  } catch (const std::runtime_error& e) {
    throw std::runtime_error(ArchivePath(path) + "/" + std::string(member) +
                             ": " + e.what());
  }
}
}  // namespace anydiva
