#include "pipeline/mip_chain.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "resources/texture_mips.h"
#include "scene/scene.h"

namespace anydiva::material {
namespace {
// 单个 RGBA8 面的各级 mip 首尾相接。每级用 2×2 均值缩小，已为 1 的维度重复自身。
void GenerateMipChain(uint8_t* base, int width, int height) {
  while (width > 1 || height > 1) {
    int nx = std::max(1, width / 2), ny = std::max(1, height / 2);
    auto next = base + size_t(width) * height * 4;
    for (int y = 0; y < ny; ++y) {
      auto a = base + size_t(2 * y) * width * 4;
      auto b = height > 1 ? a + width * 4 : a;
      for (int x = 0; x < nx; ++x) {
        int l = 8 * x, r = width > 1 ? l + 4 : l;
        for (int c = 0; c < 4; ++c)
          next[(size_t(y) * nx + x) * 4 + c] =
              uint8_t((a[l + c] + a[r + c] + b[l + c] + b[r + c] + 2) / 4);
      }
    }
    width = nx;
    height = ny;
    base = next;
  }
}
}  // namespace

std::uint32_t MipBytes(const SceneImage& image) {
  if (image.width <= 0 || image.height <= 0 || image.width > UINT16_MAX ||
      image.height > UINT16_MAX || (image.cube && image.width != image.height))
    throw std::runtime_error("Invalid material dimensions");
  const std::uint64_t stride = image.cube ? 24 : 4;
  // 完整 BC 链自带第 0 级。若还有供 CPU 查询的 RGBA 副本，仍须验证长度。
  if ((image.mip_format == MipFormat::kRgba8 || !image.rgba.empty()) &&
      stride * image.width * image.height != image.rgba.size())
    throw std::runtime_error("Invalid material data length");
  const auto source = object::SourceMipBytes(image);
  if (source != image.source_mips.size())
    throw std::runtime_error("Invalid material mip payload");
  if (image.mip_format != MipFormat::kRgba8) {
    if (source > UINT32_MAX)
      throw std::length_error("Compressed texture exceeds backend limits");
    return static_cast<std::uint32_t>(source);
  }
  std::uint64_t bytes = 0;
  int width = image.width, height = image.height;
  for (;;) {
    bytes += stride * width * height;
    if (bytes > UINT32_MAX)
      throw std::length_error("Material mip chain exceeds backend limits");
    if (width == 1 && height == 1)
      break;
    width = std::max(1, width / 2);
    height = std::max(1, height / 2);
  }
  return static_cast<std::uint32_t>(bytes);
}

void WriteMips(const SceneImage& image, std::span<std::uint8_t> destination) {
  if (destination.size() != MipBytes(image))
    throw std::length_error("Incorrect mip destination length");
  if (image.mip_format != MipFormat::kRgba8) {
    std::memcpy(destination.data(), image.source_mips.data(),
                destination.size());
    return;
  }
  const size_t faces = image.cube ? 6 : 1;
  const size_t face_bytes = image.rgba.size() / faces;
  // 立方体的六面按 +X、−X、+Y、−Y、+Z、−Z 顺序独立缩小，不混合相邻面的像素。
  for (size_t face = 0; face < faces; ++face) {
    auto* base = destination.data() + face * (destination.size() / faces);
    std::memcpy(base, image.rgba.data() + face * face_bytes, face_bytes);
    // 非压缩的原始后续级紧跟第 0 级，补全时从最末个现存级开始。
    if (!image.source_mips.empty())
      std::memcpy(base + face_bytes, image.source_mips.data(),
                  image.source_mips.size());
    int width = image.width, height = image.height;
    for (int i = 1; i < image.source_levels; ++i) {
      base += std::size_t(width) * height * 4;
      width = std::max(1, width / 2);
      height = std::max(1, height / 2);
    }
    GenerateMipChain(base, width, height);
  }
}

MipBuffers PrepareMips(StageScene& scene, const std::atomic_bool& cancelled) {
  MipBuffers result(scene.images.size());
  for (std::size_t i = 0; i < result.size(); ++i) {
    if (cancelled.load(std::memory_order_relaxed))
      throw std::runtime_error("Geometry upload cancelled");
    auto& src = scene.images[i];
    if (src.revision || (src.rgba.empty() && src.source_mips.empty()))
      continue;
    auto bytes = MipBytes(src);
    if (src.mip_format != MipFormat::kRgba8)
      result[i] = std::move(src.source_mips);
    else {
      result[i].resize(bytes);
      WriteMips(src, result[i]);
      std::vector<std::uint8_t>().swap(src.source_mips);
    }
    std::vector<std::uint8_t>().swap(src.rgba);
  }
  return result;
}
}  // namespace anydiva::material
