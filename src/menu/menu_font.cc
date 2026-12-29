#include "menu/menu_font.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <set>
#include <stdexcept>
#include <string>

#include "menu/menu_locale.h"
#include "menu/option_text.h"
#include "resources/archive.h"
#include "resources/rom.h"
#include "resources/utf8.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
constexpr int kCell = 38;
constexpr int kMaxGlyphs = 4096;

// 为双线性采样留一圈原图像素。FMH3 从左上角计数，TXP 图块从左下角计数。
void CopyGlyph(sprites::Tile tile, int x, int y, int u, int v,
               SceneImage& image) {
  const int left = std::max(x - 1, 0);
  const int top = std::max(y - 1, 0);
  tile.x = left;
  tile.width = x + MenuFont::kHeight + 1 - left;
  tile.height = y + MenuFont::kHeight + 1 - top;
  tile.y = tile.texture_height - top - tile.height;
  auto src = tile.Decode();
  for (int row = -1; row <= MenuFont::kHeight; ++row) {
    auto* dst = image.rgba.data() + ((v + row) * image.width + u - 1) * 4;
    for (int col = -1; col <= MenuFont::kHeight; ++col) {
      const int offset =
          std::max(0, row + y - top) * tile.width + std::max(0, col + x - left);
      // 菜单走普通 SPR 颜色乘法，透明像素也使用白色，避免双线性过滤产生黑边。
      dst[0] = dst[1] = dst[2] = 255;
      dst[3] = src.rgba[offset * 4 + 3];
      dst += 4;
    }
  }
}

// FMH3 目录项、字符表和记录偏移都相对于文件开头。记录的第 2 字节低位标记半角。
auto Records(const sprites::File& map, unsigned id) {
  if (map.U32(0) != 0x33484d46 || map.U32(8) > 256)
    throw std::runtime_error("Invalid FMH3 menu directory");
  const std::size_t directory = map.U32(12);
  for (unsigned i = 0; i < map.U32(8); ++i) {
    const std::size_t font = map.U32(directory + i * 4);
    if (map.U32(font) != id)
      continue;
    const auto size = map.Slice(font + 4, 4);
    const auto count = map.U32(font + 20);
    if (size[0] != MenuFont::kHeight || size[1] != MenuFont::kHeight ||
        size[2] != kCell || size[3] != kCell || !count || count > 65536)
      break;
    return map.Slice(map.U32(font + 24), count * 8);
  }
  throw std::runtime_error("Missing FMH3 menu face");
}

// 优先收集曲名，再收集本地化说明，避免异常大的扩展文字表挤掉列表用字。
std::set<char32_t> Characters(const Rom& rom, std::string_view language) {
  std::set<char32_t> codes;
  auto collect = [&](std::string_view text) {
    while (!text.empty() && codes.size() < kMaxGlyphs) {
      auto c = unicode::NextCodepoint(text);
      if (c >= 32 && c <= 0xffff)
        codes.insert(c);
    }
  };
  for (char32_t code = 32; code < 127; ++code)
    codes.insert(code);
  collect("↑↓←→");
  for (const auto& song : rom.songs)
    collect(song.title);
  // 原版替换音轨名可能包含曲名之外的字符，按加载时的语言组补入字形。
  for (const auto& song : rom.songs)
    for (const auto* names : {&song.vocal_names, &song.alternate_names})
      for (const auto& entry : *names)
        collect(entry.second);
  const auto labels = MenuLocale(rom, language).Labels();
  for (const auto* label :
       {labels.original, labels.alternate, labels.difficulty, labels.no_fail,
        labels.practice, labels.options, labels.voice, labels.unavailable,
        labels.wardrobe, labels.performer})
    collect(label);
  OptionText strings;
  // 开始设置的值和名称与系统选项共用原始字符串表，语言变化时一起重建字形。
  if (strings.Load(rom.root, language)) {
    for (int id = 0x2e; id <= 0x3e; ++id)
      collect(strings.Lookup(id, {}));
    for (int id = 0xb9; id <= 0x112; ++id)
      collect(strings.Lookup(id, {}));
    // 自定义沿用同一份字形预算。先收集短标签、按键音与操作设定，最后才收集
    // 模型和配件名，避免少量扩展条目让常用标签整行回退到 ImGui 字体。
    for (int id : {8, 9, 0x48, 0x54, 0x55})
      collect(strings.Lookup(id, {}));
    for (int id = 0x6a; id <= 0xb0; ++id)
      collect(strings.Lookup(id, {}));
    // 原表末项为 cstm_item.id 1200。中间的空洞由 Lookup 跳过。
    for (int id = 0x113; id <= 0x3a8 + 1200 && codes.size() < kMaxGlyphs; ++id)
      collect(strings.Lookup(id, {}));
  }
  return codes;
}
}  // namespace

MenuFont MenuFont::Load(const Rom& rom, std::string_view language,
                        SceneImage& image) {
  sprites::File map{ArchiveRead(rom.Local("fontmap.farc"), "fontmap.bin")};
  auto pending = Characters(rom, language);
  const int columns =
      static_cast<int>(std::ceil(std::sqrt(double(pending.size()))));
  const int rows = (int(pending.size()) + columns - 1) / columns;
  image = {};
  image.width = columns * kCell;
  image.height = rows * kCell;
  image.rgba.resize(std::size_t(image.width) * image.height * 4);
  MenuFont result;
  // 每次只持有一张源 TXP。局部解码所选格子，避免展开 4096×8192 的完整 RGBA。
  auto append = [&](unsigned id, const std::string& sheet) {
    const auto records = Records(map, id);
    auto atlas = sprites::Load(rom.root, sheet);
    auto tile = atlas.find("diva_36_38");
    if (tile == atlas.end() || tile->second.format != 9)
      throw std::runtime_error("Missing BC3 menu font");
    for (std::size_t k = 0; k < records.size(); k += 8) {
      const auto code = char32_t(records[k] | (records[k + 1] << 8));
      if (!pending.contains(code))
        continue;
      const int index = static_cast<int>(result.glyphs_.size());
      const int u = (index % columns) * kCell + 1;
      const int v = (index / columns) * kCell + 1;
      const int width = records[k + 2] & 1 ? kHeight / 2 : kHeight;
      CopyGlyph(tile->second, records[k + 4] * kCell, records[k + 5] * kCell, u,
                v, image);
      result.glyphs_.emplace(
          code, Glyph{width, float(u) / image.width, float(v) / image.height,
                      float(u + width) / image.width,
                      float(v + kHeight) / image.height});
      pending.erase(code);
    }
  };
  // 抓帧 7344、7432、7536 均由纹理 2730 提交日文粗体曲名和顶栏键帽。
  // 仅补充该表没有的本地化文字，不用其他地区的同码字形覆盖曲名。
  append(17, "fnt_bold36");
  if (!pending.empty()) {
    try {
      if (language == "cn")
        append(18, "fnt_bold36cn2");
      else if (language == "tw")
        append(16, "fnt_bold36cn");
      else if (language == "kr")
        append(19, "fnt_bold36kr");
    } catch (const std::runtime_error&) {
      // 部分 ROM 不带辅助包。缺字所在行交由 ImGui 后备字体绘制。
    }
  }
  return result;
}

const MenuFont::Glyph* MenuFont::Find(char32_t code) const {
  const auto it = glyphs_.find(code);
  return it != glyphs_.end() ? &it->second : nullptr;
}

int MenuFont::Measure(std::string_view text) const {
  if (text.size() > 16384)
    return 0;
  int width = 0;
  while (!text.empty()) {
    const auto* glyph = Find(unicode::NextCodepoint(text));
    if (!glyph)
      return 0;
    width += glyph->width;
  }
  return width;
}
}  // namespace anydiva
