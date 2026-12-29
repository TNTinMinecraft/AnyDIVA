#include "resources/song_backdrop.h"

#include <string>

#include "resources/asset_io.h"
#include "resources/rom.h"
#include "sprites/sprite_index.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
// 与 sprites::LoadSet 一致，松散 SPR 和标准归档均可供图块读取。
// 启动筛选只判断候选资源是否存在，内容校验交给实际解码阶段。
bool Available(const Rom& rom, const std::string& stem) {
  const std::string base = "2d/spr_" + stem;
  return AssetAvailable(rom.Local(base + ".bin")) ||
         AssetAvailable(rom.Local(base + ".farc"));
}
}  // namespace

bool MissingSongBackdrop(const Rom& rom, const Song& song, int field) {
  if (!song.SpriteBackdrop(field))
    return false;
  const auto& row = song.field_data.at(field);
  // 三维舞台已由 SpriteBackdrop 排除。背景 AET 与静态图并存时，后者可能只是装饰。
  for (const char* key : {"aet_back", "aet_back_list.length"}) {
    auto it = row.find(key);
    if (it != row.end() && !it->second.empty() && it->second != "0")
      return false;
  }
  const auto name = sprites::Lower(row.at("spr_set_back"));
  if (!name.starts_with("spr_edit_"))
    return false;
  const auto stem = name.substr(4);
  if (!sprites::detail::ValidStem(stem) || Available(rom, stem))
    return false;
  // 标准文件名缺失时再查表，模组可把原始集名重定向到不同文件名。
  const auto index = sprites::detail::SpriteIndex::Get(rom);
  const auto it = index->sprites.find(stem);
  return it == index->sprites.end() || it->second.file == stem ||
         !Available(rom, it->second.file);
}
}  // namespace anydiva
