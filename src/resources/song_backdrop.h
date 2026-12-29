#ifndef ANYDIVA_SRC_RESOURCES_SONG_BACKDROP_H_
#define ANYDIVA_SRC_RESOURCES_SONG_BACKDROP_H_

namespace anydiva {
struct Rom;
struct Song;

/// 检查已按当前难度选好场次表的单个场次。仅缺失唯一静态背景时返回 true。
/// 调用方用实际 CHANGE_FIELD 筛选场次，不据此拒绝脚本未使用的资源。
bool MissingSongBackdrop(const Rom& rom, const Song& song, int field);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_SONG_BACKDROP_H_
