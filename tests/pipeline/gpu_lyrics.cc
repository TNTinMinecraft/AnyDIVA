// 与原始 GPU 的字体绘制前后帧或本机 --no-lyrics 配对帧比较。只读取 ROM 和 PNG。
#include "resources/rom.h"
#include "sprites/lyrics.h"

#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS 16384
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>

#include <stb_image.h>

namespace {
using namespace anydiva;

// 强制将输入解为不带 alpha 的 8 位 RGB，保持与屏幕截图相同的颜色空间。
struct Frame {
  int width{}, height{};
  std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels{nullptr,
                                                              stbi_image_free};

  explicit Frame(const char* file) {
    pixels.reset(stbi_load(file, &width, &height, nullptr, 3));
    if (!pixels)
      throw std::runtime_error(std::string("Cannot read PNG: ") + file);
  }

  // 在已验证的字形矩形内按左上角原点寻址。
  const stbi_uc* At(int x, int y) const {
    return pixels.get() + 3 * (std::size_t(y) * width + x);
  }
};

// UV 已换算为纹素坐标。线性过滤采用半像素中心，包含字形外侧的 3 像素原始邻域。
double Texel(const LyricAtlas& a, double x, double y) {
  x -= .5;
  y -= .5;
  const int i = int(std::floor(x)), j = int(std::floor(y));
  if (i < 0 || i + 1 >= a.width || j < 0 || j + 1 >= a.height)
    throw std::runtime_error("Glyph filter outside atlas");
  const auto* top = a.alpha.data() + j * a.width + i;
  const auto* bottom = top + a.width;
  return std::lerp(std::lerp(double(top[0]), double(top[1]), x - i),
                   std::lerp(double(bottom[0]), double(bottom[1]), x - i),
                   y - j) /
         255.;
}

struct Stats {
  std::uint64_t pixels{}, sum{}, large{};
  int peak{};

  // 每个非空像素计三个通道。透明度为零的空白区域不参与均值。
  void Compare(const stbi_uc* before, const stbi_uc* after, double center,
               double alpha) {
    if (alpha <= 0)
      return;
    ++pixels;
    for (int c = 0; c < 3; ++c) {
      const int expected =
          int(std::nearbyint(255 * center + (1 - alpha) * before[c]));
      const int delta = std::abs(expected - after[c]);
      peak = std::max(peak, delta);
      sum += delta;
      large += delta > 2;
    }
  }
};

// 独立复算 sprite_pct_font_ps 的 13 次采样和 SRC_ALPHA 混合，不依赖本机着色器输出。
Stats Replay(const LyricAtlas& atlas, std::span<const LyricQuad> quads,
             const Frame& before, const Frame& after) {
  if (before.width != after.width || before.height != after.height ||
      before.width * 9 != before.height * 16)
    throw std::runtime_error("Expected matching 16:9 inputs");
  Stats stats{};
  const double scale = before.width / 1920.;
  auto edge = [scale](double x) { return int(std::ceil(x * scale - .5)); };
  for (const auto& q : quads) {
    const int left = edge(q.x), top = edge(q.y), right = edge(q.x + q.w),
              bottom = edge(q.y + q.h);
    if (left < 0 || top < 0 || right > before.width || bottom > before.height)
      throw std::runtime_error("Clipped glyph outside input");
    const auto u = std::lround(q.u0 * atlas.width),
               v = std::lround(q.v0 * atlas.height);
    for (int y = top; y < bottom; ++y)
      for (int x = left; x < right; ++x) {
        const double px = (x + .5) / scale - q.x + u,
                     py = (y + .5) / scale - q.y + v;
        auto s = [&](int dx, int dy) { return Texel(atlas, px + dx, py + dy); };
        const double center = s(0, 0);
        const double edge1 = std::max({s(-1, 0), s(1, 0), s(0, -1), s(0, 1)});
        const double edge2 = std::max({s(-2, 0), s(2, 0), s(0, -2), s(0, 2)});
        const double corner =
            std::max({s(-1, -1), s(-1, 1), s(1, -1), s(1, 1)});
        const double coverage =
            std::max({center, .9 * edge1, .6 * edge2, .8 * corner});
        stats.Compare(before.At(x, y), after.At(x, y), center, coverage);
      }
  }
  if (!stats.pixels)
    throw std::runtime_error("Missing glyphs or empty test");
  return stats;
}

// 参数需为完整的十进制非负整数，避免错误的曲目或行号静默通过。
int Number(std::string_view s) {
  int value{};
  auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (ec != std::errc{} || end != s.data() + s.size() || value < 0)
    throw std::runtime_error("Invalid argument");
  return value;
}
}  // namespace

// 可同时验证原版和本机任意曲目。非零退出码区分输入无效与混合误差超界。
int main(int argc, char** argv) try {
  if (argc != 7)
    throw std::runtime_error(
        "gpu_lyrics ROM PV mv|game|title LINE before.png after.png");
  const auto rom = Rom::Open(argv[1]);
  const auto* song = rom.Find(Number(argv[2]));
  if (!song)
    throw std::runtime_error("PV not found");
  const auto atlas = LyricAtlas::Load(rom, *song);
  const std::string_view mode = argv[3];
  const int line = Number(argv[4]);
  if (mode != "game" && mode != "mv" && mode != "title")
    throw std::runtime_error("Invalid mode");
  const auto& quads = mode == "title"
                          ? atlas.title
                          : (mode == "mv" ? atlas.mv : atlas.game).at(line);
  const auto stats = Replay(atlas, quads, Frame(argv[5]), Frame(argv[6]));
  const double mean = double(stats.sum) / (stats.pixels * 3);
  std::cout << "pv,mode,line,glyphs,pixels,mae,max,channels_gt2\n"
            << song->id << ',' << mode << ',' << line << ',' << quads.size()
            << ',' << stats.pixels << ',' << mean << ',' << stats.peak << ','
            << stats.large << '\n';
  return stats.large || mean > .3 ? 1 : 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 2;
}
