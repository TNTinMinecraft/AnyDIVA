#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_PROFILES_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_PROFILES_H_

#include <map>
#include <set>
#include <string>
#include <string_view>

namespace anydiva {
struct Rom;
struct Song;
class ChartTimeline;

namespace rig {

/// 一个演员的 SKP 查询计划。键来自所选难度和分支，服装决定哪些归档成员真正需要解压。
struct OsageProfiles {
  std::string performance;
  std::map<std::string, std::set<int>> starts;

  /// 收集本槽的动作和整数帧。真实挂载用 MOT 库校验初始化项，内存测试可省略数据库。
  static OsageProfiles Collect(const Song& song, const ChartTimeline& timeline,
                               int slot, const Rom* rom = nullptr);

  /// 与原始 59AD96 的 %s_%d 对应。负值只取动作名，帧号不补零。
  static std::string MotionKey(std::string_view name, int start);
};

/// 按 patch2、patch、基础包的优先级读取单件装备的配置。空键查询归档中的通用对象项。
/// 未找到或坏包返回空串，不用散装内置参数代替缺失的专用配置。
std::string ReadSettings(const Rom& rom, std::string_view key,
                         std::string_view object);
}  // namespace rig
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_PROFILES_H_
