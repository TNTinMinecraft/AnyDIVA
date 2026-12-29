#include "scene/ibl.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <locale>
#include <sstream>

#include "resources/asset_io.h"

namespace anydiva {
namespace {
using RGB = IblProbe::RGB;
using RGBA = IblProbe::RGBA;
using Pixels = std::vector<RGBA>;
using Bytes = std::vector<std::uint8_t>;
constexpr int kSizes[]{32, 16, 64, 32, 64, 32};
constexpr std::size_t kPayload = 552960;

bool Normalize(RGB& v) {
  float n = std::hypot(v[0], v[1], v[2]);
  if (!(n > 1e-5f && std::isfinite(n)))
    return false;
  for (float& x : v)
    x /= n;
  return true;
}

bool Header(IblProbe& probe, std::string text) {
  std::erase(text, '\r');
  if (!text.starts_with("VF5_IBL\n") || !text.ends_with("BINARY\n"))
    return false;
  std::istringstream in(std::move(text));
  in.imbue(std::locale::classic());
  int maps = 0, colors = 0, directions = 0;
  bool stage = false;
  auto read = [&](auto& v) {
    for (auto& x : v)
      if (!(in >> x) || !std::isfinite(x))
        return false;
    return true;
  };
  std::string key;
  while (in >> key) {
    int i;
    if (key == "LIT_DIR" || key == "LIT_COL") {
      if (!(in >> i) || i < 0 || i > 2)
        return false;
      if (key == "LIT_DIR") {
        if (!read(probe.directions[i]))
          return false;
        if (!Normalize(probe.directions[i]))
          probe.directions[i] = {};
        directions |= 1 << i;
      } else {
        if (!read(probe.colors[i]))
          return false;
        colors |= 1 << i;
      }
    } else if (key == "DIFF_COEF") {
      if (!(in >> i) || i < 0 || i > 1)
        return false;
      // Stage irradiance uses coefficient set 1. The character
      // shaders sample the diffuse cube instead of set 0.
      for (int row = 0; row < 12; ++row) {
        RGBA values;
        if (!read(values))
          return false;
        if (i == 1)
          probe.irradiance[row] = values;
      }
      stage |= i == 1;
    } else if (key == "LIGHT_MAP") {
      std::string format;
      int w, h;
      if (!(in >> i >> format >> w >> h) || i != maps || i >= 6 ||
          format != "RGBA16F_CUBE" || w != kSizes[i] || h != w)
        return false;
      ++maps;
    } else if (key == "BINARY")
      return maps == 6 && stage && colors == 7 && directions == 7;
    else
      in.ignore(65536, '\n');
  }
  return false;
}

// The source renderer truncates the mantissa when storing filtered HDR
// pixels. Keep the unquantized intermediates until all levels are done.
std::uint16_t Pack(float x) {
  auto b = std::bit_cast<std::uint32_t>(x);
  int e = int((b >> 23) & 255) - 112;
  if (e <= 0)
    return 0;
  return std::uint16_t(((b >> 16) & 0x8000) |
                       (e >= 31 ? 0x7bff : (e << 10) | ((b >> 13) & 1023)));
}

void Append(Bytes& out, const RGBA& pixel) {
  for (float x : pixel) {
    auto bits = Pack(x);
    out.push_back(std::uint8_t(bits));
    out.push_back(std::uint8_t(bits >> 8));
  }
}

bool Decode(Pixels& target, const std::uint8_t* src, int size) {
  target.resize(size * size);
  for (auto& pixel : target)
    for (auto& x : pixel) {
      int bits = src[0] | (src[1] << 8);
      src += 2;
      int exponent = (bits >> 10) & 31, m = bits & 1023;
      if (exponent == 31)
        return false;
      x = exponent ? std::bit_cast<float>(
                         std::uint32_t(((exponent + 112) << 23) | (m << 13)))
                   : m / 16777216.f;
      if (bits & 0x8000)
        x = -x;
    }
  return true;
}

// 追加当前立方体面的低分辨率层。只量化输出，下一层仍从浮点缓冲采样。
void Levels(Bytes& out, Pixels& src, Pixels& dst, int size) {
  constexpr float weights[]{.125f, .05f, .025f};
  while (size > 1) {
    dst.clear();
    dst.reserve(size * size / 4);
    for (int y = 0; y < size; y += 2)
      for (int x = 0; x < size; x += 2) {
        RGBA pixel{};
        float total = 0;
        // Discard off-face taps, then renormalize at every edge.
        for (int v = -1; v <= 2; ++v) {
          if (y + v < 0 || y + v >= size)
            continue;
          for (int u = -1; u <= 2; ++u) {
            if (x + u < 0 || x + u >= size)
              continue;
            float weight = weights[(v == -1 || v == 2) + (u == -1 || u == 2)];
            auto& texel = src[(y + v) * size + x + u];
            for (int i = 0; i < 4; ++i)
              pixel[i] += weight * texel[i];
            total += weight;
          }
        }
        // 原版 t10–t13 的边缘采样先求一次倒数再缩放 RGB。逐通道除法
        // 会改变半精度截断边界，反过来把 A 也乘倒数则可能将 1 写成 0.9995。
        const float inverse = 1.f / total;
        for (int i = 0; i < 3; ++i)
          pixel[i] *= inverse;
        pixel[3] /= total;
        Append(out, pixel);
        dst.push_back(pixel);
      }
    src.swap(dst);
    size /= 2;
  }
}

bool Maps(IblProbe& probe, const Bytes& data) {
  Pixels src, dst;
  auto start = data.data();
  for (int index = 0; index < 5; ++index) {
    auto& cube = probe.cubes[index];
    int size = cube.size = kSizes[index ? index + 1 : 0];
    auto& out = cube.rgba16f;
    out.reserve((4 * size * size - 1) * 16);
    for (int side = 0; side < 6; ++side) {
      int n = size;
      auto face = start + side * n * n * 8;
      out.insert(out.end(), face, face + n * n * 8);
      if (!index) {
        // The first two authored images form a single diffuse cube.
        if (!Decode(src, face, n))
          return false;
        n /= 2;
        face = start + 6 * size * size * 8 + side * n * n * 8;
        out.insert(out.end(), face, face + n * n * 8);
      }
      if (!Decode(src, face, n))
        return false;
      Levels(out, src, dst, n);
    }
    start += 6 * size * size * 8;
    if (!index)
      start += 6 * kSizes[1] * kSizes[1] * 8;
  }
  return true;
}

}  // namespace

std::shared_ptr<const IblProbe> IblProbe::Read(
    const std::filesystem::path& file) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!AssetIsFile(file, ec))
    return {};
  auto length = AssetSize(file, ec);
  if (ec || length < kPayload + 32 || length > kPayload + 65536)
    return {};
  AssetInput in(file, std::ios::binary);
  std::string text(std::size_t(length - kPayload), '\0');
  auto probe = std::make_shared<IblProbe>();
  if (!in.read(text.data(), std::streamsize(text.size())) ||
      !Header(*probe, std::move(text)))
    return {};
  Bytes data(kPayload);
  if (!in.read(reinterpret_cast<char*>(data.data()), kPayload) ||
      !Maps(*probe, data))
    return {};
  probe->file = file;
  return probe;
}

std::shared_ptr<const IblProbe> IblProbe::Neutral() {
  static const auto kFallback = [] {
    auto p = std::make_shared<IblProbe>();
    for (int c = 0; c < 3; ++c) {
      p->irradiance[c * 4 + 3] = {0, .065f, 0, .65f};
      p->colors[c].fill(c == 2 ? .45f : .75f);
    }
    Pixels src, dst;
    constexpr int size = 16;
    for (int i = 0; i < 5; ++i) {
      auto& cube = p->cubes[i];
      cube.size = size;
      for (int f = 0; f < 6; ++f) {
        src.clear();
        for (int y = 0; y < size; ++y)
          for (int x = 0; x < size; ++x) {
            float u = (2 * x + 1.f) / size - 1, v = (2 * y + 1.f) / size - 1;
            float up = (f == 2   ? 1.f
                        : f == 3 ? -1.f
                                 : -v) /
                       std::sqrt(1 + u * u + v * v);
            float b = int(255 * ((i ? .37f : .81f) + .12f * up)) / 255.f;
            src.push_back({b, b, b, 1});
            Append(cube.rgba16f, src.back());
          }
        Levels(cube.rgba16f, src, dst, size);
      }
    }
    return p;
  }();
  return kFallback;
}

std::array<IblProbe::RGBA, 3> IblProbe::Rotation(RGB current) const {
  constexpr std::array<RGBA, 3> identity{
      {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
  auto baked = directions[0];
  if (!Normalize(current) || !Normalize(baked))
    return identity;
  auto cross = [](RGB a, RGB b) -> RGB {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0]};
  };
  RGB axis = cross(current, baked);
  float s = std::hypot(axis[0], axis[1], axis[2]);
  float c = std::clamp(
      current[0] * baked[0] + current[1] * baked[1] + current[2] * baked[2],
      -1.f, 1.f);
  if (s > 1e-6f) {
    for (float& x : axis)
      x /= s;
  } else {
    if (c >= 0)
      return identity;
    axis = cross(current,
                 std::abs(current[1]) < .9f ? RGB{0, 1, 0} : RGB{1, 0, 0});
    Normalize(axis);
    s = 0;
    c = -1;
  }
  auto [x, y, z] = axis;
  float t = 1 - c;
  return {{{t * x * x + c, t * x * y - s * z, t * x * z + s * y, 0},
           {t * x * y + s * z, t * y * y + c, t * y * z - s * x, 0},
           {t * x * z - s * y, t * y * z + s * x, t * z * z + c, 0}}};
}

}  // namespace anydiva
