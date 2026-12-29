#ifndef ANYDIVA_SRC_RESOURCES_MOD_PLAN_H_
#define ANYDIVA_SRC_RESOURCES_MOD_PLAN_H_

#include <cstddef>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "resources/camera_settings.h"

namespace anydiva {

/// 原版逻辑路径的物理前缀，按优先级排列。空字符串代表当前根。
std::vector<std::string> AssetPrefixes(std::string_view language, bool dlc);

/// 只描述模组数据。两个目录序列均为绝对路径，保留配置中的顺序和重复项。
struct ModPlan {
  std::vector<std::filesystem::path> includes;  ///< 展开语言分支前的目录。
  std::vector<std::filesystem::path> roots;     ///< 展开后实际存在的搜索根。
  std::vector<std::string> warnings;
  CameraSettings camera;  ///< 按模组优先级选中的只读镜头设置。

  /// 查询指定类别和有符号编号。未命中时返回空串，调用方可沿用原名称。
  std::string Lookup(std::string_view group, int id) const;

  /// 别名和被高优先级遮盖的重复项不重复计数。
  std::size_t StringCount() const;

 private:
  friend ModPlan ReadModPlan(const std::filesystem::path&, std::string_view,
                             const std::filesystem::path&, bool);
  std::map<std::string, std::map<int, std::string>, std::less<>> strings_;
};

/// 从游戏目录的 DML 配置构建只读计划。同一目录保留白名单。
/// 外接目录沿用明确指向它的父配置，无法确认归属时独立枚举。
/// 无效根配置关闭自动发现，单项错误只跳过出错项。未知语言抛出 invalid_argument。
ModPlan ReadModPlan(const std::filesystem::path& game_dir,
                    std::string_view language,
                    const std::filesystem::path& mods_override = {},
                    bool dlc = true);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_MOD_PLAN_H_
