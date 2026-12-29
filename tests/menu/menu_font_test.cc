#include "menu/menu_font.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>

#include "menu/menu_language.h"
#include "resources/rom.h"
#include "sprites/sprites.h"

namespace {
using anydiva::MenuFont;
using anydiva::Rom;
using anydiva::SceneImage;
namespace sprites = anydiva::sprites;

// 字体测试也用于 Release 构建，不能依赖 assert。
void Check(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 抓帧 7344 的纹理 2730 是粗体。按原始 UV 单独解码指定字符，逐点比对图集覆盖率。
void CheckGlyph(const MenuFont& face, const SceneImage& atlas,
                sprites::Tile sheet, char32_t code, int x, int y, int width) {
  const auto* glyph = face.Find(code);
  Check(glyph && glyph->width == width, "wrong menu advance");
  sheet.x = x;
  sheet.y = sheet.texture_height - y - 36;
  sheet.width = width;
  sheet.height = 36;
  const auto expected = sheet.Decode();
  const int u = int(std::lround(glyph->u0 * atlas.width));
  const int v = int(std::lround(glyph->v0 * atlas.height));
  Check(u > 0 && v > 0 && u + width < atlas.width && v + 36 < atlas.height &&
            std::lround(glyph->u1 * atlas.width) == u + width &&
            std::lround(glyph->v1 * atlas.height) == v + 36,
        "menu glyph bounds");
  for (int row = 0; row < sheet.height; ++row)
    for (int col = 0; col < sheet.width; ++col) {
      const int dst = ((row + v) * atlas.width + u + col) * 4;
      const int src = (row * sheet.width + col) * 4;
      Check(atlas.rgba.at(dst + 3) == expected.rgba.at(src + 3),
            "menu glyph alpha mismatch");
    }
}

// 主列表始终采用日文粗体。变更界面语言后逐曲检查半角、全角和混排。
void CheckLibrary(const Rom& rom) {
  Check(!rom.songs.empty(), "missing song library");
  const auto& path = rom.root;
  for (const auto& language : anydiva::kMenuLanguages) {
    SceneImage atlas;
    const auto face = MenuFont::Load(rom, language.code, atlas);
    for (const auto& song : rom.songs)
      Check(face.Measure(song.title) > 0, "unmapped song title");
    Check(!face.Measure("A\nB") && !face.Measure("A\xff") &&
              !face.Measure("A\xf0\x9f\x94\xb2"),
          "partial invalid text must fall back");
    if (language.code == "cn")
      Check(face.Measure("显示") == 72, "missing Simplified Chinese glyphs");
    if (language.code == "kr")
      Check(face.Measure("원곡") == 72, "missing Korean glyphs");
    if (language.code != "ja")
      continue;
    const auto sheet = sprites::Load(path, "fnt_bold36").at("diva_36_38");
    CheckGlyph(face, atlas, sheet, U'天', 836, 570, 36);   // EID 454
    CheckGlyph(face, atlas, sheet, U'ヒ', 1976, 190, 36);  // EID 643
    CheckGlyph(face, atlas, sheet, U'F', 1444, 0, 18);     // EID 494
    CheckGlyph(face, atlas, sheet, U'Q', 1862, 0, 18);     // EID 803
    Check(face.Measure("ヒバナ") == 108 && face.Measure("Far Away") == 144,
          "menu titles must not use the subtitle spacing");
    Check(face.Measure("ファインダー(DSLR remix - re:edit)") == 612,
          "mixed full- and half-width title");
  }
}
}  // namespace

int main(int argc, char** argv) {
  MenuFont empty;
  Check(!empty.Find(U'A') && !empty.Measure("missing"),
        "missing font fallback");
  if (argc > 1)
    CheckLibrary(Rom::Open(std::filesystem::path(argv[1])));
  std::cout << "Menu font checks passed\n";
}
