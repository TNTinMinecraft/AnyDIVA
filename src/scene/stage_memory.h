#ifndef ANYDIVA_SRC_SCENE_STAGE_MEMORY_H_
#define ANYDIVA_SRC_SCENE_STAGE_MEMORY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "scene/scene.h"

namespace anydiva::stage_memory {

/// 与 Texture::UploadMaterial 的 RGBA8 完整 mip 链一致，含非方形尾部和立方体六面。
constexpr std::size_t ImageBytes(int width, int height, bool cube = false) {
  if (width <= 0 || height <= 0)
    return 0;
  std::size_t total = 0;
  for (;;) {
    total += std::size_t(width) * height * 4 * (cube ? 6 : 1);
    if (width == 1 && height == 1)
      return total;
    width = std::max(1, width / 2);
    height = std::max(1, height / 2);
  }
}

/// 计算上传前的静态图字节。完整压缩链含原始第 0 级和各个尾部 BC 块。
inline std::size_t TextureBytes(const SceneImage& image) {
  return image.mip_format == MipFormat::kRgba8
             ? ImageBytes(image.width, image.height, image.cube)
             : image.source_mips.size();
}

/// 仅在 GPU 上传交出静态像素前调用。动态槽和已压缩的序列帧由 stream_bytes 统一计费。
inline std::size_t Bytes(const StageScene& scene) {
  std::size_t total = scene.stream_bytes;
  for (const auto& batch : scene.batches)
    total += batch.vertices.size() * sizeof(SceneVertex) +
             batch.indices.size() * sizeof(std::uint32_t);
  for (const auto& image : scene.images)
    if (!image.revision && (!image.rgba.empty() || !image.source_mips.empty()))
      total += TextureBytes(image);
  return total;
}

}  // namespace anydiva::stage_memory

#endif  // ANYDIVA_SRC_SCENE_STAGE_MEMORY_H_
