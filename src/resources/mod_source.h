#ifndef ANYDIVA_SRC_RESOURCES_MOD_SOURCE_H_
#define ANYDIVA_SRC_RESOURCES_MOD_SOURCE_H_

#include <filesystem>

namespace anydiva {

/// 仅在挂载索引的最终胜出文件来自已启用的数据模组时返回真。
bool IsModAsset(const std::filesystem::path& path);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_MOD_SOURCE_H_
