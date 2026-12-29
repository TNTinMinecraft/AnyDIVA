#ifndef ANYDIVA_SRC_RESOURCES_SONG_AVAILABILITY_H_
#define ANYDIVA_SRC_RESOURCES_SONG_AVAILABILITY_H_

#include <optional>

#include "resources/rom.h"

namespace anydiva {
/// 仅供关闭独立 DLC 的 CPK 挂载使用。按实际演出指令排除缺件难度，
/// 只有全部现有谱面都无法演出时才返回整曲的缺件原因。
std::optional<FilteredSong> CheckSceneDependencies(const Rom& rom, Song& song);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_SONG_AVAILABILITY_H_
