#ifndef ANYDIVA_SRC_RESOURCES_TEXTURE_MIPS_H_
#define ANYDIVA_SRC_RESOURCES_TEXTURE_MIPS_H_

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "resources/object_set.h"
#include "scene/scene.h"

namespace anydiva::object {

/// 每个 BC 块至少占 4×4 像素，末端 2×2 和 1×1 也各自占满一块。
inline std::size_t LevelBytes(int w, int h, MipFormat format) {
  if (format == MipFormat::kRgba8)
    return std::size_t(w) * h * 4;
  return std::size_t((w + 3) / 4) * ((h + 3) / 4) *
         (format == MipFormat::kBc1 ? 8 : 16);
}

/// 按元数据计量原始链。上传后 CPU 数据为空，Live 复用仍按装入时的同一规则扣减预算。
inline std::size_t SourceMipBytes(const SceneImage& image) {
  const auto levels =
      std::bit_width(unsigned(std::max(image.width, image.height)));
  const bool packed = image.mip_format != MipFormat::kRgba8;
  Check(image.width > 0 && image.height > 0 && image.width <= 65535 &&
            image.height <= 65535 && image.source_levels > 0 &&
            image.source_levels <= levels &&
            (!image.cube || (image.width == image.height &&
                             (packed || image.source_levels == 1))) &&
            (!packed || image.source_levels == levels),
        "Invalid material mip layout");
  std::size_t bytes = 0;
  for (int i = packed ? 0 : 1; i < image.source_levels; ++i)
    bytes += LevelBytes(std::max(1, image.width >> i),
                        std::max(1, image.height >> i), image.mip_format);
  return bytes * (image.cube ? 6 : 1);
}

/// 舞台环境贴图以面为外层、级别为内层。任一面缺少完整链或设备不支持时，
/// 六面一起沿用已解码的 RGBA 首级，防止各面的起始层级或大小不一致。
inline SceneImage ReadStageCube(const ObjectFiles::Cube& cube,
                                StageFormats formats) {
  const bool bc1 = cube.format == 6 && formats.cube_bc1;
  const bool bc3 = cube.format == 9 && formats.cube_bc3;
  if ((!bc1 && !bc3) || cube.size % 4 || cube.first >= cube.levels ||
      cube.levels - cube.first != std::bit_width(cube.size))
    return cube.Decode();
  SceneImage image{int(cube.size), int(cube.size), {}};
  image.cube = true;
  image.mip_format = bc1 ? MipFormat::kBc1 : MipFormat::kBc3;
  image.source_levels = std::uint8_t(cube.levels - cube.first);
  image.source_mips.reserve(SourceMipBytes(image));
  try {
    for (std::size_t face = 0; face < cube.faces.size(); ++face) {
      for (Word i = 0; i < image.source_levels; ++i) {
        const int side = std::max(1u, cube.size >> i);
        auto bytes = cube.Level(face, i);
        Check(bytes.size() == LevelBytes(side, side, image.mip_format),
              "Invalid BC cube level");
        image.source_mips.insert(image.source_mips.end(), bytes.begin(),
                                 bytes.end());
      }
    }
  } catch (const std::runtime_error&) {
    return cube.Decode();
  }
  return image;
}

/// 完整的 TXP4 压缩链直接复制。部分链或 RGB 图只解到 ROM 提供的末级，缺失部分留给上传阶段生成。
inline void ReadSourceMips(const ObjectFiles::Mip& mip, SceneImage& image) {
  Check(mip.first < mip.levels && mip.levels <= 32,
        "Invalid material mip count");
  const auto levels = std::bit_width(std::max(mip.width, mip.height));
  image.source_levels =
      std::uint8_t(std::min<unsigned>(levels, mip.levels - mip.first));
  if (image.source_levels == 1)
    return;
  if (image.source_levels == levels && mip.width % 4 == 0 &&
      mip.height % 4 == 0) {
    if (mip.format == 6)
      image.mip_format = MipFormat::kBc1;
    else if (mip.format == 9)
      image.mip_format = MipFormat::kBc3;
    else if (mip.format == 11)
      image.mip_format = MipFormat::kBc5;
  }
  auto& output = image.source_mips;
  output.reserve(SourceMipBytes(image));
  const bool packed = image.mip_format != MipFormat::kRgba8;
  for (int i = packed ? 0 : 1; i < image.source_levels; ++i) {
    auto w = std::max(1u, mip.width >> i);
    auto h = std::max(1u, mip.height >> i);
    auto bytes = mip.Level(i);
    if (packed) {
      Check(bytes.size() == LevelBytes(w, h, image.mip_format),
            "Invalid BC texture level");
      output.insert(output.end(), bytes.begin(), bytes.end());
    } else {
      Builder decoder;
      decoder.Image(0, w, h, mip.format, bytes);
      Check(!decoder.scene.images.empty(), "Invalid TXP mip format");
      const auto& level = decoder.scene.images.front().rgba;
      output.insert(output.end(), level.begin(), level.end());
    }
  }
}

/// 后端缺少对应的 BC 格式时逐级解码，不能用第 0 级重新缩小替代原始美术数据。
inline Bytes ExpandBlocks(const SceneImage& image, View source) {
  Check(image.mip_format != MipFormat::kRgba8 &&
            source.size() == SourceMipBytes(image),
        "Invalid compressed texture");
  Bytes rgba;
  std::size_t bytes = 0;
  for (int i = 0; i < image.source_levels; ++i)
    bytes += LevelBytes(std::max(1, image.width >> i),
                        std::max(1, image.height >> i), MipFormat::kRgba8);
  bytes *= image.cube ? 6 : 1;
  Check(bytes <= std::numeric_limits<std::uint32_t>::max(),
        "Expanded texture exceeds backend limits");
  rgba.reserve(bytes);
  const int levels = image.source_levels * (image.cube ? 6 : 1);
  for (int block = 0; block < levels; ++block) {
    const int i = block % image.source_levels;
    int w = std::max(1, image.width >> i);
    int h = std::max(1, image.height >> i);
    auto n = LevelBytes(w, h, image.mip_format);
    SceneImage level{w, h, Bytes(LevelBytes(w, h, MipFormat::kRgba8))};
    if (image.mip_format == MipFormat::kBc5)
      Channels(level, true, source.first(n));
    else
      Blocks(level, image.mip_format == MipFormat::kBc1 ? 6 : 9,
             source.first(n));
    rgba.insert(rgba.end(), level.rgba.begin(), level.rgba.end());
    source = source.subspan(n);
  }
  return rgba;
}

}  // namespace anydiva::object

#endif  // ANYDIVA_SRC_RESOURCES_TEXTURE_MIPS_H_
