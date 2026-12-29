#ifndef ANYDIVA_SRC_MENU_LIBRARY_CATALOG_H_
#define ANYDIVA_SRC_MENU_LIBRARY_CATALOG_H_

#include <filesystem>
#include <iterator>
#include <string>

#include "resources/rom.h"

namespace anydiva::catalog {
/// 对应 ImGui 类型下拉框的下标。ROM 的歌单按钮也使用同一个过滤条件。
enum Category : int {
  kAll,
  kStage,
  kVideo,
  kAnimation,
  kPlaylist,
  kFavorites,
  kCategoryCount
};

/// ROM 菜单、ImGui、命令行和成绩表共用的难度下标。缺少某一档时其余下标保持不变。
inline constexpr const char* kLevels[]{"EASY",    "NORMAL",     "HARD",
                                       "EXTREME", "EX EXTREME", "ENCORE"};
inline constexpr int kLevelCount = static_cast<int>(std::size(kLevels));

/// 格式化原始编号。保留超过三位的 PV 号，搜索和错误提示使用相同文本。
std::string Pv(int id);

/// 原始选曲页默认排除教学和全部有效谱面均标为版本零的曲目。未知版本保留。
bool StandardSelection(const Song& song);

/// 借用曲目内的谱面。空选区、越界下标或缺少真实文件时返回空指针。
const Chart* FindChart(const Song* song, int level);

/// 按演出槽顺序返回角色代号，重复登场的演员也保留。
std::string Performers(const Song& song);

/// 资源盘断开、文件为空或检查失败都视为不可用，调用方选择回退方式。
bool AvailableFile(const std::filesystem::path& path);
}  // namespace anydiva::catalog

#endif  // ANYDIVA_SRC_MENU_LIBRARY_CATALOG_H_
