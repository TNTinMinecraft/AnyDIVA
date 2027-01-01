#ifndef ANYDIVA_SRC_PIPELINE_SCREENSHOT_H_
#define ANYDIVA_SRC_PIPELINE_SCREENSHOT_H_

#include <climits>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace anydiva::pipeline_detail {

/// bgfx 回读的 RGBA8/BGRA8 图像。pitch 是相邻行起点的距离，单位为字节。
struct ScreenshotLayout {
  std::uint32_t width, height, pitch;

  /// D3D12 的 GetCopyableFootprints 可以省去最后一行末尾的对齐填充。
  /// 先限制行宽，再计算末像素结束位置，避免无符号乘加溢出。无效布局返回 0。
  constexpr std::uint64_t RequiredBytes() const {
    const auto row_bytes = width * 4ull;
    if (!width || !height || row_bytes > pitch)
      return 0;
    return std::uint64_t(pitch) * (height - 1) + row_bytes;
  }

  constexpr bool Fits(std::uint32_t bytes) const {
    const auto required = RequiredBytes();
    return required && required <= bytes;
  }

  /// stb 的 RGB 滤波缓冲区每行多一字节，它的长度和行距都使用 int。
  constexpr bool FitsPng(std::uint32_t bytes) const {
    return Fits(bytes) && (width * 3ull + 1) * height <= INT_MAX;
  }

  /// 按回调的方向和通道顺序生成紧密排列的 RGB。在读取和分配前拒绝无效输入。
  std::vector<std::uint8_t> Rgb(const void* data, std::uint32_t bytes,
                                bool bgra, bool flip) const {
    if (!data || !FitsPng(bytes))
      return {};
    const auto* src = static_cast<const std::uint8_t*>(data);
    const int red = bgra ? 2 : 0;
    std::vector<std::uint8_t> rgb(std::size_t(width) * height * 3);
    auto* dest = rgb.data();
    for (std::uint32_t y = 0; y < height; ++y) {
      const auto* row = src + std::size_t(flip ? height - 1 - y : y) * pitch;
      for (std::uint32_t x = 0; x < width; ++x, row += 4, dest += 3) {
        dest[0] = row[red];
        dest[1] = row[1];
        dest[2] = row[2 - red];
      }
    }
    return rgb;
  }
};

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_SCREENSHOT_H_
