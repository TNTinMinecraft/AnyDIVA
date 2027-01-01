#include "pipeline/magnifier.h"
#include "pipeline/screenshot.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <vector>

using anydiva::pipeline_detail::MagnifierViewport;
using anydiva::pipeline_detail::ScreenshotLayout;

namespace {
// 与桌面探针相同的 2560×1080、2880×1800 内容区。显示器倍率只作用于指针，
// 左右或上下的黑边偏移已经是交换链像素。
using Pixel = MagnifierViewport::Pixel;
constexpr MagnifierViewport kWide{320, 0, 1920, 1080};
constexpr MagnifierViewport kRetina{0, 90, 2880, 1620};
static_assert(kWide.Cursor(321, 3, 1, 1) == Pixel{1, 3});
static_assert(kWide.Cursor(319, 3, 1, 1) == Pixel{960, 540});
static_assert(kWide.Cursor(2240, 3, 1, 1) == Pixel{960, 540});
static_assert(kRetina.Cursor(100, 45, 2, 2) == Pixel{200, 0});
static_assert(kRetina.Cursor(1439.5f, 854.5f, 2, 2) == Pixel{2879, 1619});
static_assert(kRetina.Cursor(100, 44, 2, 2) == Pixel{1440, 810});
static_assert(kRetina.Cursor(100, 855, 2, 2) == Pixel{1440, 810});
static_assert(kRetina.Cursor(100, 61, 2, 1.5f) == Pixel{200, 1});
static_assert(kRetina.Cursor(-1, -1, 2, 2) == Pixel{1440, 810});
constexpr auto kTop = kRetina.Cursor(100, 45, 2, 2);
static_assert(kRetina.Texel(kTop, 2880, 1620, false) == Pixel{200, 0});
static_assert(kRetina.Texel(kTop, 2880, 1620, true) == Pixel{200, 1619});
static_assert(kWide.Texel({1, 1}, 1440, 810, false) == Pixel{1, 1});
static_assert(kWide.Texel({1, 1}, 1440, 810, true) == Pixel{1, 808});

// 用历史 p02ft 内容区的 1847×1039 构造非对齐回读。每行 7388 字节，
// D3D12 对齐至 7424，末行的 36 个填充字节可以不在缓冲区内。
constexpr ScreenshotLayout kOdd{1847, 1039, 7424};
static_assert(kOdd.RequiredBytes() == 7713500);
static_assert(kOdd.Fits(7713500) && kOdd.Fits(7713536));
static_assert(!kOdd.Fits(7713499));
static_assert(ScreenshotLayout{1920, 1080, 7680}.Fits(1920 * 1080 * 4));
static_assert(ScreenshotLayout{1, 1, 256}.Fits(4));
static_assert(!ScreenshotLayout{0, 1, 256}.Fits(256));
static_assert(!ScreenshotLayout{1, 0, 256}.Fits(256));
static_assert(!ScreenshotLayout{2, 2, 7}.Fits(16));
static_assert(!ScreenshotLayout{UINT32_MAX, 1, UINT32_MAX}.Fits(UINT32_MAX));
static_assert(!ScreenshotLayout{1, UINT32_MAX, 8}.Fits(UINT32_MAX));
constexpr ScreenshotLayout kHuge{1, 1u << 29, 4};
static_assert(kHuge.Fits(1u << 31) && !kHuge.FitsPng(1u << 31));
}  // namespace

int main() {
  constexpr ScreenshotLayout layout{2, 2, 12};
  // 只有第一行包含 4 字节填充，颜色和透明度均不相同。
  constexpr std::array<std::uint8_t, 20> src{
      1, 2, 3, 100, 4, 5, 6, 101, 90, 91, 92, 93,
      7, 8, 9, 102, 10, 11, 12, 103};
  const std::vector<std::uint8_t> rgba{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  const std::vector<std::uint8_t> bgra_flipped{9, 8, 7, 12, 11, 10,
                                              3, 2, 1, 6,  5,  4};
  if (layout.Rgb(src.data(), src.size(), false, false) != rgba ||
      layout.Rgb(src.data(), src.size(), true, true) != bgra_flipped) {
    std::cerr << "Screenshot channel order, padding or flip mismatch\n";
    return 1;
  }
  if (!layout.Rgb(src.data(), src.size() - 1, false, true).empty() ||
      !layout.Rgb(nullptr, src.size(), false, false).empty()) {
    std::cerr << "Invalid screenshot accepted\n";
    return 1;
  }
  return 0;
}
