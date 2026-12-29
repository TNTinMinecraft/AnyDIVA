#ifndef ANYDIVA_SRC_EFFECTS_PARTICLE_RANDOM_H_
#define ANYDIVA_SRC_EFFECTS_PARTICLE_RANDOM_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>

namespace anydiva::glitter {

/// Glitter 为每次抽样从同一游标选择整数表或浮点表。数据由曲目持有，
/// 整个播放期间只读，重试和分支切换仅重建发射器游标。
struct ParticleRandomTable {
  static constexpr std::size_t kSlots = 4096;
  std::array<std::uint32_t, kSlots> integers;
  std::array<float, kSlots> fractions;

  /// 只读本地已知布局的常数区。缺文件、版本不同或内容损坏均返回空指针。
  static std::unique_ptr<const ParticleRandomTable> Read(
      const std::filesystem::path& file);
  /// 按指定安装目录或 ROM 所在卷的常规位置查找。不会启动原版程序。
  static std::unique_ptr<const ParticleRandomTable> Find(
      const std::filesystem::path& rom_root);
};

}  // namespace anydiva::glitter

#endif  // ANYDIVA_SRC_EFFECTS_PARTICLE_RANDOM_H_
