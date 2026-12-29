#include "sprites/sprites_canvas.h"

#include <thread>

namespace anydiva::sprites {

void Premultiply(SceneImage& image, Pixels usage) {
  Premultiply(image, usage, {});
}

bool Premultiply(SceneImage& image, Pixels usage, std::stop_token stop) {
  constexpr std::size_t chunk = 64u << 10;
  for (std::size_t offset = 0; offset < image.rgba.size(); offset += chunk) {
    if (stop.stop_requested())
      return false;
    const auto end = std::min(offset + chunk, image.rgba.size());
    for (std::size_t i = offset; i < end; i += 4) {
      auto p = image.rgba.data() + i;
      for (int c = 0; c < 3; ++c)
        p[c] = Byte(Mul255(p[c], p[3]));
      if (usage == Pixels::kAdd)
        p[3] = std::max({p[0], p[1], p[2]});
      if (usage == Pixels::kMultiply) {
        int neutral = std::min({p[0], p[1], p[2]});
        for (int c = 0; c < 4; ++c)
          p[c] = Byte(p[c] - neutral);
      }
    }
  }
  return true;
}

Quad::Quad(Affine m, int w, int h) {
  float det = m.a * m.d - m.b * m.c;
  if (!std::isfinite(det) || std::abs(det) < 1.e-8f ||
      !std::isfinite(m.x + m.y))
    return;
  auto clip = [](float x, int extent) {
    return int(std::clamp(x, 0.f, float(extent)));
  };
  left = clip(std::floor(m.x + std::min(0.f, m.a * w) + std::min(0.f, m.c * h)),
              kScreenW);
  top = clip(std::floor(m.y + std::min(0.f, m.b * w) + std::min(0.f, m.d * h)),
             kScreenH);
  right = clip(std::ceil(m.x + std::max(0.f, m.a * w) + std::max(0.f, m.c * h)),
               kScreenW);
  bottom =
      clip(std::ceil(m.y + std::max(0.f, m.b * w) + std::max(0.f, m.d * h)),
           kScreenH);
  if (!Visible() || !w || !h) {
    right = left;
    return;
  }
  inverse = {m.d / det / w, -m.b / det / h, -m.c / det / w, m.a / det / h};
  inverse.x = (.5f - m.x) * inverse.a + (.5f - m.y) * inverse.c;
  inverse.y = (.5f - m.x) * inverse.b + (.5f - m.y) * inverse.d;
}

void Quad::Bind(const SceneImage& im) {
  image = &im;
  inverse.a *= im.width;
  inverse.c *= im.width;
  inverse.x *= im.width;
  inverse.b *= im.height;
  inverse.d *= im.height;
  inverse.y *= im.height;
}

void Canvas::Prepare() {
  if (drawn)
    return;
  drawn = true;
  image.width = kScreenW;
  image.height = kScreenH;
  image.rgba.assign(kScreenW * kScreenH * 4, 0);
}

void Canvas::Blend(Byte* dst, const int* src, int mode, int alpha) const {
  int a = Mul255(src[3], alpha);
  if (!alpha || (a == 0 && output == Output::kStraight))
    return;
  if (mode == 5) {  // Add
    // 原版 SRC_ALPHA / ONE 向已显示的画面加色，不遮挡下层。RGB 在图块解码时已预乘。
    for (int i = 0; i < (output == Output::kScene ? 3 : 4); ++i)
      dst[i] = Byte(std::min(255, dst[i] + Mul255(src[i], alpha)));
    return;
  }
  for (int i = 0; i < 3; ++i) {
    int s = Mul255(src[i], alpha), d = dst[i];
    int value = s + Mul255(255 - a, d);
    if (mode == 6)
      value = Mul255(s, 255 - dst[3]) + Mul255(255 - a, d) + Mul255(s, d);
    if (mode == 27)
      value = s + d - (2 * std::min(s * dst[3], d * a) + 127) / 255;
    dst[i] = Byte(std::clamp(value, 0, 255));
  }
  dst[3] = Byte(a + Mul255(255 - a, dst[3]));
}

void Canvas::Draw(const Quad& sprite, int mode, float opacity,
                  const Quad* mask) {
  if (!sprite.image || !sprite.Visible() || !(opacity > .001f) ||
      (mask && !mask->image))
    return;
  auto clipped = sprite;
  if (mask) {
    clipped.left = std::max(clipped.left, mask->left);
    clipped.right = std::min(clipped.right, mask->right);
    clipped.top = std::max(clipped.top, mask->top);
    clipped.bottom = std::min(clipped.bottom, mask->bottom);
  }
  if (!clipped.Visible())
    return;
  // AetObj 0x28F5EB–0x28F5EF 在合并父层透明度后乘 255 并截断。CPU 和 GPU 共用此顶点值。
  // 纹理与遮罩仍按各自的采样规则取值，不能按顶点规则再次截断。
  const int alpha = static_cast<int>(std::min(opacity, 1.f) * 255.f);
  pending.push_back({clipped, mask ? *mask : Quad{}, mode, alpha});
}

void Canvas::Raster(int first, int last) {
  for (const auto& [sprite, mask, mode, alpha] : pending) {
    int bottom = std::min(last, sprite.bottom);
    for (int y = std::max(first, sprite.top); y < bottom; ++y) {
      auto dst = image.rgba.data() + (y * kScreenW + sprite.left) * 4;
      for (int x = sprite.left; x < sprite.right; ++x, dst += 4) {
        int color[4], stencil[4];
        if (!sprite.Sample<false>(x, y, color) || !color[3])
          continue;
        if (mask.image && !mask.Sample<true>(x, y, stencil))
          continue;
        Blend(dst, color, mode, mask.image ? Mul255(alpha, stencil[3]) : alpha);
      }
    }
  }
}

void Canvas::Flush() {
  if (pending.empty())
    return;
  Prepare();
  std::size_t work = 0;
  for (auto& cmd : pending) {
    auto& q = cmd.sprite;
    work += (q.right - q.left) * (q.bottom - q.top);
  }
  if (work >= 300000 && std::thread::hardware_concurrency() >= 4) {
    std::jthread workers[3];
    int first = 0;
    for (auto& thread : workers) {
      int end = first + kScreenH / 4;
      try {
        thread = std::jthread([this, first, end] { Raster(first, end); });
      } catch (const std::system_error&) {
        break;
      }
      first = end;
    }
    Raster(first, kScreenH);
  } else
    Raster(0, kScreenH);
  pending.clear();
}

void Canvas::Composite(Canvas& content, Canvas& mask) {
  content.Flush();
  mask.Flush();
  if (!content.drawn || !mask.drawn)
    return;
  Flush();
  if (previous)
    previous->clear();
  previous = nullptr;
  Prepare();
  for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
    auto src = content.image.rgba.data() + i;
    int a = mask.image.rgba[i + 3];
    // 加色子合成可以有非零颜色和零覆盖率，仍须乘上外层遮罩。
    if (!a || (!src[3] && output == Output::kStraight))
      continue;
    int color[] = {src[0], src[1], src[2], src[3]};
    Blend(image.rgba.data() + i, color, 3, a);
  }
}

bool Canvas::Finish() {
  if (previous) {
    if (!pending.empty() && *previous == pending)
      return true;
    *previous = pending;
  }
  Flush();
  if (!drawn) {
    image.width = image.height = 0;
    image.rgba.clear();
    return false;
  }
  if (output == Output::kScene)
    return true;
  for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
    auto p = image.rgba.data() + i;
    if (!p[3] || p[3] == 255)
      continue;
    for (int c = 0; c < 3; ++c)
      p[c] = Byte(std::min(255, (p[c] * 255 + p[3] / 2) / p[3]));
  }
  return true;
}

}  // namespace anydiva::sprites
