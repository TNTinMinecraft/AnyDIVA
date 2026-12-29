#include "sprites/lyrics.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>

#include "resources/archive.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "resources/utf8.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
constexpr int kFontId = 15;  // FMH3 的日文 diva_36_38，非粗体、非 Latin9。
constexpr int kCell = 38, kHeight = 36, kFullWidth = 37, kHalfWidth = 19;
// sprite_pct_font_ps 最远采样相邻两像素。非整数缩放下双线性过滤还会跨出半个像素。
constexpr int kPadding = 2 + 1;
constexpr int kStrideX = kFullWidth + 2 * kPadding,
              kStrideY = kHeight + 2 * kPadding;

struct Glyph {
  int x{}, y{}, width{};  // 原始图集的左上像素，宽度为零表示 FMH3 无此字。
  int u{}, v{};           // 单曲图集的左上像素，不含供描边采样的邻域。
};

using Glyphs = std::map<char32_t, Glyph>;

// 每条 UTF-8 只解码一次。CRLF、CR 和 LF 统一为单个换行，换行本身不占图集。
std::u32string Collect(Glyphs& glyphs, std::string_view text) {
  std::u32string result;
  while (!text.empty()) {
    auto code = unicode::NextCodepoint(text);
    if (code == U'\r') {
      if (text.starts_with('\n'))
        text.remove_prefix(1);
      code = U'\n';
    }
    if (code != U'\n')
      glyphs.try_emplace(code);
    result.push_back(code);
  }
  return result;
}

// FMH3 的目录与字符记录均使用文件内偏移。只登记本曲使用的格子，所有子表都先检查边界。
void Locate(const Rom& rom, Glyphs& glyphs) {
  sprites::File map{ArchiveRead(rom.Local("fontmap.farc"), "fontmap.bin")};
  if (map.U32(0) != 0x33484d46 || map.U32(8) > 256)
    throw std::runtime_error("Invalid FMH3 font directory");
  const std::size_t offset = map.U32(12);
  for (unsigned i = 0; i < map.U32(8); ++i) {
    const std::size_t font = map.U32(offset + i * 4);
    if (map.U32(font) != kFontId)
      continue;
    const auto size = map.Slice(font + 4, 4);
    const auto count = map.U32(font + 20);
    if (size[0] != 36 || size[1] != kHeight || size[2] != kCell ||
        size[3] != kCell || count == 0 || count > 65536)
      throw std::runtime_error("Invalid FMH3 font metrics");
    const auto records = map.Slice(map.U32(font + 24), count * 8);
    for (std::size_t k = 0; k < records.size(); k += 8) {
      const auto code = char32_t(records[k] | (records[k + 1] << 8));
      auto it = glyphs.find(code);
      if (it == glyphs.end())
        continue;
      if (it->second.width)
        throw std::runtime_error("Duplicate FMH3 glyph");
      // 固定宽度模式由半角标记选宽，忽略比例排版的左右留白。两个宽度均含 1px 字间距。
      it->second = {records[k + 4] * kCell, records[k + 5] * kCell,
                    records[k + 2] & 1 ? kHalfWidth : kFullWidth};
    }
    return;
  }
  throw std::runtime_error("Missing FMH3 Japanese 36px font");
}

// BC3 前八字节仅存 alpha。直接取指定像素，避免解压整张 4096² RGBA 图。
// TXP 的第一行在底部。纹理边缘按原版采样器的 ClampEdge 扩展，格子边缘则保留原邻域。
std::uint8_t AlphaAt(std::span<const std::uint8_t> src, int side, int x,
                     int y) {
  x = std::clamp(x, 0, side - 1);
  y = side - 1 - std::clamp(y, 0, side - 1);
  const auto* block = src.data() + ((y / 4) * (side / 4) + x / 4) * 16;
  const int bit = ((y % 4) * 4 + x % 4) * 3;
  const int at = 2 + bit / 8;
  const int bits = block[at] | (at < 7 ? block[at + 1] << 8 : 0);
  const int index = (bits >> (bit % 8)) & 7;
  if (index < 2)
    return block[index];
  const int steps = block[0] > block[1] ? 7 : 5;
  if (index > steps)
    return index == 7 ? 255 : 0;
  return std::uint8_t(
      ((steps + 1 - index) * block[0] + (index - 1) * block[1]) / steps);
}

// 使用固定格宽，避免不同半角字排列造成描边采样串色。图集大小只随本曲不同字数增长。
void Pack(const Rom& rom, Glyphs& glyphs, LyricAtlas& out) {
  const auto available = glyphs.size() - out.missing;
  if (!available)
    return;
  auto atlas = sprites::Load(rom.root, "fnt_36");
  auto it = atlas.find("diva_36_38");
  if (it == atlas.end())
    throw std::runtime_error("Missing diva_36_38 in fnt_36");
  const auto& tile = it->second;
  const int side = tile.texture_width;
  if (tile.format != 9 || side != 4096 || tile.texture_height != side ||
      tile.size != std::size_t(side) * side || !tile.file)
    throw std::runtime_error("Invalid fnt_36 BC3 texture");
  auto src = tile.file->Slice(tile.begin, tile.size);
  const int columns = int(std::ceil(std::sqrt(double(available))));
  const int rows = int((available + columns - 1) / columns);
  out.width = (columns * kStrideX + 3) & ~3;
  out.height = rows * kStrideY;
  if (out.width > 4096 || out.height > 4096)
    throw std::runtime_error("Oversized lyric atlas");
  out.alpha.resize(std::size_t(out.width) * out.height);
  int index = 0;
  for (auto& [code, g] : glyphs) {
    if (!g.width)
      continue;
    if (g.x + g.width > side || g.y + kHeight > side)
      throw std::runtime_error("FMH3 glyph exceeds font texture");
    g.u = (index % columns) * kStrideX + kPadding;
    g.v = (index / columns) * kStrideY + kPadding;
    ++index;
    for (int y = -kPadding; y < kHeight + kPadding; ++y) {
      auto* dst = out.alpha.data() + (g.v + y) * out.width + g.u;
      for (int x = -kPadding; x < g.width + kPadding; ++x)
        dst[x] = AlphaAt(src, side, g.x + x, g.y + y);
    }
  }
}

// 按行计算宽度。MV 居中保留半像素，游戏和标题左对齐。多行沿 36px 字高向下排。
// 任一码点缺失便放弃整条，避免显示半行或把缺字后的字挤向左侧。
std::vector<LyricQuad> Layout(const Glyphs& glyphs, const LyricAtlas& atlas,
                              std::u32string_view text, float anchor, float y,
                              bool center) {
  std::vector<LyricQuad> result;
  result.reserve(text.size());
  while (!text.empty()) {
    auto row = text.substr(0, text.find(U'\n'));
    float width = 0;
    for (auto code : row) {
      int advance = glyphs.at(code).width;
      if (!advance)
        return {};
      width += float(advance);
    }
    float x = center ? anchor - width * .5f : anchor;
    for (auto code : row) {
      const auto& g = glyphs.at(code);
      result.push_back({x, y, float(g.width), float(kHeight),
                        float(g.u) / atlas.width, float(g.v) / atlas.height,
                        float(g.u + g.width) / atlas.width,
                        float(g.v + kHeight) / atlas.height});
      x += float(g.width);
    }
    text.remove_prefix(std::min(row.size() + 1, text.size()));
    y += kHeight;
  }
  return result;
}
}  // namespace

LyricAtlas LyricAtlas::Load(const Rom& rom, const Song& song) {
  LyricAtlas out;
  Glyphs glyphs;
  auto title = Collect(glyphs, song.title);
  std::map<int, std::u32string> lines;
  for (const auto& [id, text] : song.verses)
    lines.emplace(id, Collect(glyphs, text));
  if (glyphs.empty())
    return out;
  Locate(rom, glyphs);
  for (const auto& [code, glyph] : glyphs)
    out.missing += !glyph.width;
  Pack(rom, glyphs, out);
  // 4228/2578 与 4355/2638 的 1440p MV 反投影至 1080p。21200/1946、1963 为节奏模式。
  out.title = Layout(glyphs, out, title, 257, 11, false);
  for (const auto& [id, text] : lines) {
    out.mv.emplace(id, Layout(glyphs, out, text, 960, 970, true));
    out.game.emplace(id, Layout(glyphs, out, text, 172, 970, false));
  }
  return out;
}

std::span<const LyricQuad> LyricAtlas::Line(const ChartTimeline& tl,
                                            double seconds,
                                            bool gameplay) const {
  LyricClock clock;
  clock.Advance(tl.lyrics, seconds, gameplay ? 1 : 3);
  return Line(clock.Key(), gameplay);
}

std::span<const LyricQuad> LyricAtlas::Line(int key, bool gameplay) const {
  if (key < 0)
    return {};
  const auto& lines = gameplay ? game : mv;
  auto it = lines.find(key);
  if (it == lines.end())
    return {};
  return it->second;
}
}  // namespace anydiva
