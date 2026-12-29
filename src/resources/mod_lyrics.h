#ifndef ANYDIVA_SRC_RESOURCES_MOD_LYRICS_H_
#define ANYDIVA_SRC_RESOURCES_MOD_LYRICS_H_

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace anydiva {
class ChartTimeline;
struct Rom;
struct Song;

/// 仅无原生歌词指令的模组脚本可以借用独立时间表。所有非空文本必须与当前语种整组吻合。
/// 成功时写入相对 MUSIC_PLAY 的歌词轨，缺件、损坏或语言不符时保持原轨道不变。
bool ApplyModLyrics(const Rom& rom, const Song& song, ChartTimeline& timeline);

namespace mod_lyrics {
struct Entry {
  std::int64_t nanoseconds;  ///< 文件本地时刻，原点为 DSC 零点。
  std::string text;          ///< 空串是清屏事件。
};

/// 只查当前挂载中已启用的包含目录。每份候选表均由实际文件独立读取。
std::vector<std::filesystem::path> Candidates(const std::filesystem::path& root,
                                              int pv);

/// 解析独立歌词表。仅接受含 time 和 text 两项的有序数组，坏表抛出 runtime_error。
std::vector<Entry> Parse(std::string_view text);
}  // namespace mod_lyrics
}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_MOD_LYRICS_H_
