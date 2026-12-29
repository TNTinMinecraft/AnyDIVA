#include "sprites/lyrics.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

#include "resources/dsc.h"
#include "resources/rom.h"
#include "sprites/sprites.h"

namespace {
using namespace anydiva;

// 发布版关闭 assert 后测试仍应失败并返回明确的错误。
void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 原版 GPU UV 以物理 TXP 左下为起点。用既有 SPR 解码器独立裁出原字及两像素描边邻域。
void CheckGlyph(const LyricAtlas& atlas, const LyricQuad& q,
                sprites::Tile sheet, int u, int v) {
  Require(q.w == 37 && q.h == 36, "unexpected full-width metrics");
  sheet.x = u - 2;
  sheet.y = v - 2;
  sheet.width = int(q.w) + 4;
  sheet.height = int(q.h) + 4;
  auto expected = sheet.Decode();
  const int x0 = int(std::lround(q.u0 * atlas.width)) - 2;
  const int y0 = int(std::lround(q.v0 * atlas.height)) - 2;
  Require(x0 >= 0 && y0 >= 0 && x0 + sheet.width <= atlas.width &&
              y0 + sheet.height <= atlas.height,
          "missing glyph border");
  for (int y = 0; y < sheet.height; ++y) {
    for (int x = 0; x < sheet.width; ++x) {
      auto value = expected.rgba[4 * (y * sheet.width + x) + 3];
      Require(value == atlas.alpha.at((y0 + y) * atlas.width + x0 + x),
              "incorrect glyph texel");
    }
  }
}

// 参考 EID 2578 / 2638 / 1946 / 1963 的首字和末端位置，独立覆盖标题和两个歌词锚点。
void Captures(const Rom& rom) {
  auto sheet = sprites::Load(rom.root, "fnt_36").at("diva_36_38");
  const auto* mv = rom.Find(625);
  const auto* game = rom.Find(413);
  Require(mv && game, "missing lyric capture songs");
  auto a = LyricAtlas::Load(rom, *mv);
  const auto& first = a.mv.at(2);
  const auto& second = a.mv.at(3);
  Require(first.size() == 14 && first.front().x == 701 &&
              first.front().y == 970 && first.back().x + first.back().w == 1219,
          "frame 4228 MV bounds");
  Require(second.size() == 8 && second.front().x == 812 &&
              second.front().y == 970 &&
              second.back().x + second.back().w == 1108,
          "frame 4355 MV bounds");
  CheckGlyph(a, first.front(), sheet, 3420, 3908);
  CheckGlyph(a, second.front(), sheet, 2622, 3186);
  auto b = LyricAtlas::Load(rom, *game);
  const auto& verse = b.game.at(14);
  Require(b.title.size() == 10 && b.title.front().x == 257 &&
              b.title.front().y == 11,
          "frame 21200 song title");
  Require(verse.size() == 8 && verse.front().x == 172 && verse.front().y == 970,
          "frame 21200 gameplay lyrics");
  CheckGlyph(b, b.title.front(), sheet, 2432, 3870);
  CheckGlyph(b, verse.front(), sheet, 3002, 3224);
}

// 合成文本仅用于测试边界。连续时间戳以最后一条指令为准，查询回跳无需重置游标。
void Boundaries(const Rom& rom) {
  Song song;
  song.verses = {{1, "Aあ\r\nA"},
                 {2, "A"},
                 {3,
                  "A\xF0\x9F\x94\xB2"
                  "A"},
                 {4, "\xF0\x9F\x94\xB2"},
                 {5, "A\xC0"},
                 {6, ""}};
  const auto a = LyricAtlas::Load(rom, song);
  const auto& row = a.mv.at(1);
  Require(a.missing == 2 && a.mv.at(3).empty() && a.mv.at(4).empty() &&
              a.game.at(5).empty() && a.game.at(6).empty(),
          "missing glyph fallback");
  Require(row.size() == 3 && row[0].x == 932 && row[0].w == 19 &&
              row[1].x == 951 && row[1].w == 37,
          "mixed-width centering");
  Require(row[2].y == 1006 && row[2].x == 950.5f && row[2].u0 == row[0].u0 &&
              row[2].v0 == row[0].v0,
          "newline and atlas reuse");
  ChartTimeline tl;
  tl.lyrics = {{1, 2}, {1, 1}, {2, 999}, {3, 3}};
  Require(a.Line(tl, 0, false).empty() && a.Line(tl, 1, false).size() == 3 &&
              a.Line(tl, 2, true).empty() && a.Line(tl, 3, false).empty(),
          "lyric cue selection");
  auto seek = a.Line(tl, 1.5, true);
  Require(seek.size() == 3 && seek.front().x == 172, "lyric seek");
  Require(LyricAtlas::Load(rom, Song{}).alpha.empty(),
          "empty song allocates a sheet");
}

// 对所有曲目验证码点覆盖、UV 方向和图集边界，无需开启图形设备。
void Catalogue(const Rom& rom) {
  std::size_t count = 0, songs = 0, lines = 0, peak = 0;
  for (const auto& song : rom.songs) {
    const auto atlas = LyricAtlas::Load(rom, song);
    Require(!atlas.missing, "unmapped character in ROM");
    Require(atlas.alpha.size() == std::size_t(atlas.width) * atlas.height,
            "invalid R8 extent");
    Require(song.title.empty() || !atlas.title.empty(), "missing song title");
    peak = std::max(peak, atlas.alpha.size());
    ++count;
    songs += !song.verses.empty();
    for (const auto& [id, text] : song.verses) {
      const auto& mv = atlas.mv.at(id);
      const auto& game = atlas.game.at(id);
      Require(mv.size() == game.size() && (text.empty() || !mv.empty()),
              "missing subtitle row");
      for (auto q : mv) {
        Require(q.u0 > 0 && q.v0 > 0 && q.u1 < 1 && q.v1 < 1 &&
                    std::abs((q.u1 - q.u0) * atlas.width - q.w) < .001f &&
                    std::abs((q.v1 - q.v0) * atlas.height - q.h) < .001f,
                "invalid R8 sample rect");
      }
      ++lines;
    }
  }
  Require(count && lines, "empty catalogue");
  std::cout << "songs=" << count << " with_lyrics=" << songs
            << " rows=" << lines << " peak_R8_bytes=" << peak << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc != 2)
    throw std::runtime_error("expected ROM folder");
  auto rom = anydiva::Rom::Open(argv[1]);
  Captures(rom);
  Boundaries(rom);
  Catalogue(rom);
} catch (const std::exception& e) {
  std::cerr << "Lyric atlas failure: " << e.what() << '\n';
  return 1;
}
