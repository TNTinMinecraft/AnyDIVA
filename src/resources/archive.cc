#include "resources/archive.h"

#include <algorithm>
#include <fstream>
#include <optional>
#include <stdexcept>

#include <farc.hpp>

#include "physics/osage_archive.h"
#include "resources/asset_io.h"

// The upstream library requests this host CPU capability flag at link time.
#if defined(__GNUC__) && defined(__x86_64__)
bool cpu_caps_aes_ni = __builtin_cpu_supports("aes");
#else
bool cpu_caps_aes_ni = false;
#endif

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
  farc data;
  std::optional<rig::OsageArchive> indexed;

  // 保持两种既有读取器的选择条件。只在交给读取器前检查文件、目录长度和资源上限。
  explicit Archive(const fs::path& path) {
    std::error_code ec;
    if (!AssetIsFile(path, ec))
      throw std::runtime_error("Invalid ROM archive " + ArchivePath(path));
    const auto length = AssetSize(path, ec);
    if (ec || length > (512u << 20))
      throw std::runtime_error("Invalid ROM archive " + ArchivePath(path));
    AssetInput f(path, std::ios::binary);
    uint8_t header[12]{};
    if (!f.read(reinterpret_cast<char*>(header), 12) || header[0] != 'F' ||
        header[1] != 'A' || (header[2] | 32) != 'r' || (header[3] | 32) != 'c')
      throw std::runtime_error("Invalid FARC header " + ArchivePath(path));
    auto size =
        size_t(header[4]) << 24 | header[5] << 16 | header[6] << 8 | header[7];
    if (size < 4 || size > (4u << 20) || size + 8 > length)
      throw std::runtime_error("FARC directory exceeds archive " +
                               ArchivePath(path));
    // 服装和 OPD 旧式归档使用 16 字节目录项，按成员记录存储模式。
    const bool mounted = IsMountedAsset(path);
    const bool indexed_layout = header[2] == 'R' && header[3] == 'C' &&
                                !header[8] && !header[9] && !header[10] &&
                                (header[11] == 2 || header[11] == 0);
    if (indexed_layout || (mounted && header[2] == 'r')) {
      indexed.emplace(path, kMaxMember, true);
      if (indexed->Names().empty())
        throw std::runtime_error("Empty FARC directory " + ArchivePath(path));
      return;
    }
    if (mounted) {
      // KKdLib 支持从内存读取完整 FARC。虚拟路径不能回交给其磁盘读取接口。
      std::vector<uint8_t> bytes(length);
      if (!f.seekg(0).read(reinterpret_cast<char*>(bytes.data()), length))
        throw std::runtime_error("Truncated FARC " + ArchivePath(path));
      data.read(bytes.data(), bytes.size(), true);
    } else {
      data.read(path.c_str(), false, false);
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
  std::string key(member);
  if (a.indexed) {
    auto bytes = a.indexed->Read(key);
    if (bytes.empty())
      throw std::runtime_error("Invalid member " + ArchivePath(path) + "/" +
                               key);
    return bytes;
  }
  const auto n = a.data.get_file_size(key.c_str());
  if (!n || n > kMaxMember)
    throw std::runtime_error("Invalid member " + ArchivePath(path) + "/" + key);
  auto* item = a.data.read_file(key.c_str());
  if (!item || !item->data || item->size != n)
    throw std::runtime_error("Unreadable member " + ArchivePath(path) + "/" +
                             key);
  auto p = static_cast<const uint8_t*>(item->data);
  return {p, p + n};
}
}  // namespace anydiva
