#ifndef ANYDIVA_SRC_SPRITES_SPRITE_INDEX_H_
#define ANYDIVA_SRC_SPRITES_SPRITE_INDEX_H_

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "resources/rom.h"
#include "sprites/sprites.h"

namespace anydiva::sprites::detail {

// 索引中的文件名只能标识 2d 下的直接成员，不能扩大到任意文件系统路径。
inline bool ValidStem(std::string_view name) {
  return !name.empty() && name.size() <= 128 &&
         name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") ==
             std::string_view::npos;
}

// 精灵集名和文件名可不同。local 是精灵在 SPR 中的原始序号，不是全局 sprite ID。
struct SpriteSet {
  std::string file;
  std::map<unsigned, std::string> aliases;
};

class SpriteIndex {
 public:
  std::map<std::string, SpriteSet> sprites;
  std::map<std::string, std::string> animations;
  std::map<std::string, SpriteSet> extra_thumbnails;

  // 普通表和 mdata 表在前，再按挂载优先级追加 mod_ 表。单表损坏保留更早的索引。
  explicit SpriteIndex(const Rom& paths) {
    for (bool aet : {false, true}) {
      auto tables = TablePaths(paths, aet ? "2d/aet_db.bin" : "2d/spr_db.bin");
      for (const auto& path : tables) {
        try {
          Add(Read(path, 32u << 20), aet);
        } catch (const std::runtime_error&) {
          // 精灵和动画文件仍可用标准文件名直接请求。
        }
      }
    }
  }

  // 当前挂载只保存索引和别名。图集仍由各菜单按需加载，不把像素数据放入全局缓存。
  static std::shared_ptr<const SpriteIndex> Get(const Rom& paths) {
    static std::mutex mutex;
    static std::map<std::filesystem::path, std::shared_ptr<const SpriteIndex>>
        recent;
    std::lock_guard lock(mutex);
    if (const auto it = recent.find(paths.root); it != recent.end())
      return it->second;
    auto index = std::make_shared<const SpriteIndex>(paths);
    if (recent.size() >= 3)
      recent.erase(recent.begin());
    recent.emplace(paths.root, index);
    return index;
  }

 private:
  // 5BB8C0 / 293340 分别使用 16 和 20 字节的集记录。每份追加表从自己的序号零开始。
  void Add(const File& db, bool aet) {
    const auto count = db.U32(0), items = db.U32(8);
    const std::size_t sets_at = db.U32(4), items_at = db.U32(12);
    const std::size_t stride = aet ? 20 : 16;
    if (count > 4096 || items > (1u << 20))
      throw std::runtime_error("Invalid 2D database length");
    db.Slice(sets_at, count * stride);
    db.Slice(items_at, std::size_t(items) * 12);
    const std::string prefix = aet ? "aet_" : "spr_";
    std::vector<std::string> names(count);
    std::map<std::string, SpriteSet> updates;
    for (std::size_t i = 0; i < count; ++i) {
      const auto offset = sets_at + i * stride;
      const auto index = db.U32(offset + 12);
      auto name = Lower(db.Name(db.U32(offset + 4)));
      auto file = Lower(db.Name(db.U32(offset + 8)));
      if (index >= count || !name.starts_with(prefix) ||
          !file.starts_with(prefix) || !file.ends_with(".bin"))
        continue;
      name.erase(0, prefix.size());
      file = file.substr(prefix.size(), file.size() - prefix.size() - 4);
      if (!ValidStem(name) || !ValidStem(file))
        continue;
      names[index] = name;
      updates[name].file = std::move(file);
    }
    if (aet) {
      for (auto& [name, set] : updates)
        animations[name] = std::move(set.file);
      return;
    }

    // 高频模组图集沿用模板中的 SONG_JK001 等内部名。以对应表行的 local 指向真实图块。
    // 只读 hi=0 的二维精灵，不能把 SPRTEX 的纹理序号当作图块号。
    std::map<std::string, SpriteSet> thumbnails;
    constexpr std::string_view kThumb = "spr_sel_pvtmb_";
    for (unsigned i = 0; i < items; ++i) {
      const auto offset = items_at + std::size_t(i) * 12;
      const auto pair = db.U32(offset + 8);
      const unsigned index = pair >> 16, local = pair & 65535;
      if (index >= names.size() || names[index].empty())
        continue;
      const auto& name = names[index];
      auto alias = Lower(db.Name(db.U32(offset + 4)));
      if (alias.size() > 256)
        continue;
      if (name != "sel_pvtmb" && alias.starts_with(kThumb)) {
        auto& target = thumbnails[name];
        target.file = updates.at(name).file;
        target.aliases[local] = alias.substr(kThumb.size());
      }
      const auto stem = prefix + name + "_";
      if (alias.starts_with(stem) && alias.size() > stem.size())
        updates.at(name).aliases[local] = alias.substr(stem.size());
    }
    for (auto& [name, set] : updates)
      sprites[name] = std::move(set);
    for (auto& [name, set] : thumbnails)
      extra_thumbnails[name] = std::move(set);
  }
};

}  // namespace anydiva::sprites::detail

#endif  // ANYDIVA_SRC_SPRITES_SPRITE_INDEX_H_
