#include "resources/mod_lyrics.h"

#include <algorithm>
#include <cmath>
#include <ios>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva {
namespace {
// 时间表在单曲加载线程读取。只接收非空完整文件，损坏或超限的表不影响其他候选。
std::vector<mod_lyrics::Entry> ReadLyrics(const std::filesystem::path& file) {
  std::error_code ec;
  const auto size = AssetSize(file, ec);
  if (ec || !size || size > 2u * 1024 * 1024)
    return {};
  AssetInput stream(file, std::ios::binary);
  std::string bytes(static_cast<std::size_t>(size), '\0');
  if (!stream.read(bytes.data(), static_cast<std::streamsize>(size)))
    return {};
  return mod_lyrics::Parse(bytes);
}

// 只取时间，不用独立文件替换当前语言的文字。不推断重复歌词的编号，
// 每条非空行依次与曲库的实际序号配对，缺一行或多一行都放弃整份候选。
std::vector<LyricCue> Bind(const std::vector<mod_lyrics::Entry>& rows,
                           const SlotNames& verses,
                           const ChartTimeline& timeline) {
  std::vector<LyricCue> result;
  auto line = verses.begin();
  for (const auto& row : rows) {
    // 表的零点为原始 DSC 的 TIME 0。不同难度可使用不同的 MUSIC_PLAY 原点。
    // 用精确的整数除数，避免 ARM64 融合乘减令整秒事件稍晚于采样点。
    const double seconds = row.nanoseconds / 1.e9 - timeline.music_start;
    if (seconds > timeline.end_time + 1.e-5)
      return {};
    int id = -1;
    if (!row.text.empty()) {
      if (line == verses.end() || line->second != row.text)
        return {};
      id = line->first;
      ++line;
    }
    result.push_back({seconds, id});
  }
  if (line != verses.end())
    return {};
  return result;
}
}  // namespace

bool ApplyModLyrics(const Rom& rom, const Song& song, ChartTimeline& timeline) {
  if (!song.mod_definition || song.verses.empty() || !timeline.lyrics.empty() ||
      !std::isfinite(timeline.music_start) || !(timeline.end_time > 0))
    return false;
  // 另一分支有歌词时，当前分支的静默可能是演出要求。原生 LYRIC 和 EDIT_LYRIC 优先。
  if (std::any_of(timeline.script.commands.begin(),
                  timeline.script.commands.end(),
                  [](const DscCommand& c) { return c.op == 24 || c.op == 34; }))
    return false;
  for (const auto& path : mod_lyrics::Candidates(rom.root, song.id)) {
    try {
      auto track = Bind(ReadLyrics(path), song.verses, timeline);
      if (!track.empty()) {
        timeline.lyrics = std::move(track);
        return true;
      }
    } catch (const std::runtime_error&) {
      // 未完成的表不覆盖当前数据，也不阻断其它有效语种。
    }
  }
  return false;
}
}  // namespace anydiva
