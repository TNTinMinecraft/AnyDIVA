#ifndef ANYDIVA_SRC_MENU_SELECTOR_GROUPS_H_
#define ANYDIVA_SRC_MENU_SELECTOR_GROUPS_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <system_error>

#include "gameplay/scores.h"
#include "platform/number.h"
#include "resources/rom.h"

namespace anydiva::selector {
// 前四项与 ImGui 表头共用编号。星级与成绩由 ROM 的难度页、成绩页独立控制。
enum Sort { kById, kByName, kByAuthor, kByBpm, kByStars, kByGrade, kSortCount };

/// 以半星为整数单位。两张 AET 难度面板分别有 8 和 9 个分组锚点。
/// ENCORE 没有独立的图层，使用最高难度一组的星标，仍按原谱面数值归类。
struct StarPanel {
  const char* prefix;
  int first, count;

  /// AET 位置从 1 开始。图集中的图像名带实际星级，定位点只带槽号。
  std::string Tile(int index) const {
    const int half = first + index - 1;
    return std::string("sort_") + prefix + "_lv" + std::to_string(half / 2) +
           (half % 2 ? "_5" : "");
  }
};

/// 根据当前谱面获得面板。图集多出的星标并不表示窗口有额外的定位点。
inline StarPanel Stars(int level) {
  static constexpr StarPanel kGroups[] = {{"esy", 2, 8},
                                          {"nml", 6, 8},
                                          {"hrd", 8, 9},
                                          {"ext", 12, 9},
                                          {"exext", 12, 9}};
  return kGroups[std::clamp(level, 0, 4)];
}

/// 没有该难度或星级无效时返回 0，不把缺失值并入最低星级。
inline int HalfStars(const Chart* chart) {
  if (!chart)
    return 0;
  float value{};
  auto first = chart->level.data(), end = first + chart->level.size();
  auto [stop, error] = platform::FromChars(first, end, value);
  if (error != std::errc{} || stop != end || !std::isfinite(value) ||
      value <= 0 || value > 10)
    return 0;
  return int(std::round(value * 2));
}

/// 原始 sort_result_01 至 05 依次对应无通关记录、通过、GREAT、EXCELLENT、PERFECT。
inline int Grade(const Best* best) {
  if (!best || best->grade.empty() || best->grade == "MISSxTAKE")
    return 1;
  if (best->grade == "PERFECT")
    return 5;
  if (best->grade == "EXCELLENT")
    return 4;
  if (best->grade == "GREAT")
    return 3;
  return 2;
}
}  // namespace anydiva::selector

#endif  // ANYDIVA_SRC_MENU_SELECTOR_GROUPS_H_
