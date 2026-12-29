#ifndef ANYDIVA_SRC_MEDIA_HIT_SELECTION_H_
#define ANYDIVA_SRC_MEDIA_HIT_SELECTION_H_

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace anydiva {

/// 按原版按钮、滑动、连滑、触摸、Mix 按钮、Mix 滑动的次序保存 ROM 表的原始 ID。
/// 全零为默认选择，只有普通按钮的 0 需要查询当前 PV 与难度的 se_name。
using HitSelection = std::array<int, 6>;
inline constexpr HitSelection kHitCounts{25, 7, 18, 2, 6, 6};

struct HitOption {
  int id{};
  std::string name;
};

/// 从当前 ROM 的 gm_*_se_tbl.farc 按 sort_index 读取名称。缺表时该页为空。
std::vector<HitOption> HitOptions(const std::filesystem::path& root,
                                  int category);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MEDIA_HIT_SELECTION_H_
