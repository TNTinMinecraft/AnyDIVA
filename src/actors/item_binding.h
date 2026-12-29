#ifndef ANYDIVA_SRC_ACTORS_ITEM_BINDING_H_
#define ANYDIVA_SRC_ACTORS_ITEM_BINDING_H_

#include <compare>
#include <map>
#include <optional>
#include <string_view>

namespace anydiva {
struct AuthEntry;
struct Rom;

struct ItemKey {
  int slot;       ///< DSC 使用从 0 开始的原始演员槽，不能按角色或替身合并。
  int animation;  ///< 文件尾缀指定的动画键。与物件集和网格编号无关。
  auto operator<=>(const ItemKey&) const = default;
};

/// 只从属于指定类别的个人动画读取键。默认键 1，_000 是合法的显式键。
std::optional<ItemKey> PersonalItemKey(std::string_view category,
                                       const AuthEntry& entry);

/// 按原始 UID 顺序建立 61 的槽键表。借用当前 ROM 索引，空表不推断其他类别。
std::map<ItemKey, const AuthEntry*> PersonalItems(const Rom& rom,
                                                  std::string_view category);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_ITEM_BINDING_H_
