#ifndef ANYDIVA_SRC_ACTORS_COSTUME_SWAPS_H_
#define ANYDIVA_SRC_ACTORS_COSTUME_SWAPS_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anydiva {
struct Rom;

// 服装装配内部接口。替换名称的兼容处理只限当前追加部件，不给全局纹理库注册别名。
namespace costume_swaps {
using Pair = std::pair<std::string, std::string>;
using Names = std::unordered_map<std::string, std::uint32_t>;

/// 物件表优先，其次才按经过校验的物件库代号找 FARC。审计与装配必须走同一路径。
std::filesystem::path BankPath(const Rom& rom, const std::string& code);

/// 查询 OBJ 的物件 ID 列。只有完整且唯一的索引才可补救同一物件库内的名字差异。
std::optional<std::size_t> UniqueObjectIndex(std::span<const std::uint8_t> obj,
                                             std::uint16_t id);

/// 候选只从原始行中已有、成对的同族纹理推出。调用者仍须验证模型和两套贴图。
std::optional<Pair> Candidate(const Pair& missing, const std::vector<Pair>& row,
                              const Names& names);

/// 单一纹理在实际参与绘制的网格中的全部用途。重复使用同一槽可以合并。
struct Usage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::set<std::string> roles;

  /// 只记录能证明左右眼或身体材质角色的槽。其他用途会使整对候选失效。
  void Add(std::string_view shader, std::string_view material, unsigned slot,
           unsigned kind);

  /// 两端必须同尺寸、同用途，眼部高光还必须同时被左、右两眼使用。
  bool Matches(const Usage& other, std::string_view name) const;
};
}  // namespace costume_swaps
}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_COSTUME_SWAPS_H_
