#include "actors/item_binding.h"

#include "resources/rom.h"

namespace anydiva {
std::optional<ItemKey> PersonalItemKey(std::string_view category,
                                       const AuthEntry& entry) {
  // 25F71C 依次尝试 _1P 至 _6P。只认完整类别，不能误用同名前缀的舞台剪辑。
  std::string_view name = entry.name;
  if (category.empty() || entry.category != category ||
      !name.starts_with(category))
    return std::nullopt;
  name.remove_prefix(category.size());
  if (name.size() < 3 || name[0] != '_' || name[1] < '1' || name[1] > '6' ||
      name[2] != 'P')
    return std::nullopt;

  ItemKey key{name[1] - '1', 1};
  name.remove_prefix(3);
  // 25F8F1 仅接受恰好三位十进制数字。其他后缀保留默认键。
  if (name.size() == 4 && name[0] == '_' &&
      name.find_first_not_of("0123456789", 1) == name.npos)
    key.animation =
        100 * (name[1] - '0') + 10 * (name[2] - '0') + (name[3] - '0');
  return key;
}

std::map<ItemKey, const AuthEntry*> PersonalItems(const Rom& rom,
                                                  std::string_view category) {
  std::map<ItemKey, const AuthEntry*> items;
  for (int uid : rom.AuthCategory(category)) {
    const auto* entry = rom.Auth(uid);
    if (!entry)
      continue;
    // 25FB71 在同一演员树中覆盖已有键，不能同时播放两个同键成员。
    if (auto key = PersonalItemKey(category, *entry))
      items[*key] = entry;
  }
  return items;
}
}  // namespace anydiva
