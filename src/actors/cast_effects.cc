#include "actors/props.h"
#include "resources/a3da.h"
#include "resources/asset_io.h"

namespace anydiva {
namespace {
using namespace a3da;

// 角色资源替换与音轨替换的原始键不同，查表时不修改歌曲或共享数据库。
struct EffectTable {
  const Rom& rom;
  const Song& song;
  std::map<std::string, Clips> archives;

  // ROM 索引可能包含未发布的动画。候选必须能在对应归档目录中找到同名成员。
  bool Available(Text name) {
    auto entry = rom.Auth(name);
    if (!entry || Upper(entry->name) != Upper(name))
      return false;
    auto& clips =
        archives
            .try_emplace(entry->category,
                         rom.Local("auth_3d/" + entry->category + ".farc"))
            .first->second;
    return clips.entries.contains(Upper(entry->name) + ".A3DA");
  }

  // 仅选择与当前演唱文件完全对应的 ex_song 分支，不碰另一首音轨的动画。
  Text VocalSource(const std::string& key) const {
    const auto dot = key.find('.', 8);
    if (dot == key.npos || !Text(key).substr(dot).starts_with(".ex_auth."))
      return {};
    const int take = Integer(Text(key).substr(8, dot - 8));
    auto vocal = song.vocal_files.find(take);
    auto source = song.chreff.find(key.substr(0, key.size() - 4) + "org_name");
    if (vocal == song.vocal_files.end() || vocal->second != song.audio_path ||
        source == song.chreff.end())
      return {};
    return source->second;
  }
};
}  // namespace

CastEffects::CastEffects(const Rom& rom, const Song& song,
                         const SlotNames& outfits) {
  using namespace a3da;
  if (song.chreff.empty())
    return;
  const std::string prefix = "EFFCHRPV" + Id3(song.id);
  EffectTable table{rom, song, {}};
  for (const auto& [key, value] : song.chreff) {
    if (!key.ends_with(".name"))
      continue;
    const auto source = Upper(value);
    if (key.starts_with("ex_song.")) {
      const auto original = table.VocalSource(key);
      if (!original.empty() && Upper(original) != source &&
          table.Available(source))
        animations_[Upper(original)] = source;
      continue;
    }
    const auto split = key.find(".data.");
    if (split == key.npos || !source.starts_with(prefix))
      continue;
    const auto group = key.substr(0, split);
    const auto standard = song.chreff.find(group + ".name");
    const auto owner = song.chreff.find(group + ".id");
    const auto kind = song.chreff.find(key.substr(0, key.size() - 4) + "type");
    if (standard == song.chreff.end() || owner == song.chreff.end() ||
        kind == song.chreff.end())
      continue;
    auto performer = outfits.find(Integer(owner->second));
    if (performer == outfits.end())
      continue;
    auto original = Upper(standard->second);
    auto current = Upper(Text(performer->second).substr(0, 3));
    if (original.size() != 3 || current.size() != 3 || current == original)
      continue;

    // 同一组可能列出成对人物。只交换同后缀、同组的两位，第三位和其它槽位原样保留。
    auto pos = prefix.size();
    if (pos < source.size() && source[pos] == '_')
      ++pos;
    const auto code = source.substr(pos, 3);
    if (code != original && code != current)
      continue;
    auto target = source.substr(0, pos) +
                  (code == original ? current : original) +
                  source.substr(pos + 3);
    if (kind->second == "AUTH3D") {
      if (table.Available(target))
        animations_[source] = target;
    } else if (kind->second == "AUTH3D_OBJ") {
      auto bank = source;
      std::erase(bank, '_');
      std::erase(target, '_');
      auto set = rom.FindObjectSet(target);
      std::error_code error;
      if (set && AssetIsFile(rom.Local("objset/" + set->archive), error))
        banks_[bank] = target;
    }
  }
}

std::string CastEffects::Animation(std::string_view name) const {
  if (animations_.empty())
    return std::string(name);
  auto it = animations_.find(a3da::Upper(name));
  return it == animations_.end() ? std::string(name) : it->second;
}

std::string CastEffects::Object(const Rom& rom, std::string uid) const {
  if (banks_.empty())
    return uid;
  const auto split = uid.find('_');
  if (split == uid.npos)
    return uid;
  auto bank = banks_.find(a3da::Upper(std::string_view(uid).substr(0, split)));
  if (bank == banks_.end())
    return uid;
  auto candidate = bank->second + uid.substr(split);
  auto owner = rom.Owner(candidate);
  if (owner && a3da::Upper(owner->name) == bank->second)
    return candidate;
  return uid;
}
}  // namespace anydiva
