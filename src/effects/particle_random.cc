#include "effects/particle_random.h"

#include <bit>
#include <cstdlib>
#include <span>
#include <system_error>

#include "resources/asset_io.h"

namespace anydiva::glitter {
namespace {

namespace fs = std::filesystem;

// 原版 .udata 中 RVA BFDC80、C01C80 对应两个相邻常数块。只接受核验过的
// 文件布局及两表指纹，其他版本继续使用本地确定性序列。
constexpr std::streamoff kFileOffset = 0xbfcc80;
constexpr std::uint64_t kFingerprint = 0xd1ffae848883904bULL;

/// 对实际读入的两表逐字节计算 FNV-1a，避免将别的版本的数据当作随机数。
std::uint64_t Fingerprint(const ParticleRandomTable& table) {
  std::uint64_t hash = 14695981039346656037ULL;
  for (std::byte b : std::as_bytes(std::span(&table, 1))) {
    hash ^= std::to_integer<unsigned char>(b);
    hash *= 1099511628211ULL;
  }
  return hash;
}

/// 支持跨盘 Steam 库，显式设置时禁止继续搜索其他位置。
fs::path GameDirectory() {
#ifdef _WIN32
  const auto* dir = _wgetenv(L"ANYDIVA_GAME_DIR");
#else
  const auto* dir = std::getenv("ANYDIVA_GAME_DIR");
#endif
  return dir && *dir ? fs::path(dir) : fs::path{};
}

}  // namespace

std::unique_ptr<const ParticleRandomTable> ParticleRandomTable::Read(
    const fs::path& file) {
  static_assert(sizeof(ParticleRandomTable) == 32768);
  if constexpr (std::endian::native != std::endian::little)
    return nullptr;
  std::error_code error;
  if (IsMountedAsset(file) || !AssetIsFile(file, error))
    return nullptr;
  AssetInput stream(file, std::ios::binary);
  if (!stream.seekg(kFileOffset))
    return nullptr;
  auto table = std::make_unique<ParticleRandomTable>();
  if (!stream.read(reinterpret_cast<char*>(table.get()), sizeof(*table)) ||
      Fingerprint(*table) != kFingerprint)
    return nullptr;
  return table;
}

std::unique_ptr<const ParticleRandomTable> ParticleRandomTable::Find(
    const fs::path& rom_root) {
  if (rom_root.empty())
    return nullptr;
  constexpr char kGame[] = "DivaMegaMix.exe";
  const fs::path override_dir = GameDirectory();
  if (!override_dir.empty())
    return Read(override_dir / kGame);
  const auto parent = rom_root.parent_path();
  if (auto table = Read(parent / kGame))
    return table;
  if (auto table = Read(parent.parent_path() / kGame))
    return table;
#ifdef _WIN32
  if (rom_root.is_absolute() && rom_root.root_name().native().size() == 2)
    return Read(rom_root.root_path() / "SteamLibrary" / "steamapps" / "common" /
                "Hatsune Miku Project DIVA Mega Mix Plus" / kGame);
#endif
  return nullptr;
}

}  // namespace anydiva::glitter
