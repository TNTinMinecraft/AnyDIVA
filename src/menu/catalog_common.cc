#include <algorithm>
#include <cstdio>

#include "menu/library_catalog.h"
#include "resources/asset_io.h"

namespace anydiva::catalog {
std::string Pv(int id) {
  char b[32];
  std::snprintf(b, sizeof(b), "PV%03d", id);
  return b;
}

// 7344 与 10220 均显示 250 首。这是与两批录帧一致的列表推断，不作为 ROM 挂载条件。
// 不能按音频或日文读音去重，共用音源的不同编舞也可能拥有独立的正式谱面。
bool StandardSelection(const Song& song) {
  if (song.tutorial)
    return false;
  // 追加表也可能把正式谱面标成 version=0。只有本体表使用旧版隐藏规则。
  // 没有音轨和谱面的残缺定义仍可在 ImGui 资源页检查。
  if (song.mod_definition)
    return !song.audio_path.empty() &&
           (song.Choose() || song.HasMovie() || song.AnimationOnly());
  bool has_chart = false;
  for (const auto& chart : song.charts) {
    if (!chart.exists)
      continue;
    has_chart = true;
    if (chart.version != 0)
      return true;
  }
  return !has_chart;
}

const Chart* FindChart(const Song* song, int level) {
  if (!song || level < 0 || level >= kLevelCount)
    return nullptr;
  for (const auto& entry : song->charts)
    if (entry.exists && entry.label == kLevels[level])
      return &entry;
  return nullptr;
}

std::string Performers(const Song& song) {
  std::string names;
  for (auto& [slot, name] : song.cast) {
    if (!names.empty())
      names += "  /  ";
    names += name;
  }
  return names;
}

bool AvailableFile(const std::filesystem::path& path) {
  return AssetAvailable(path);
}

bool Less(const Song& a, const Song& b, int column) {
  if (column == 0)
    return a.id < b.id;
  if (column == 1)
    return a.title < b.title;
  if (column == 2)
    return a.artist < b.artist;
  return a.bpm < b.bpm;
}

// 只折叠 ASCII 大小写，保留 UTF-8 中的曲名和作者原字节。
bool Matches(const Song& s, std::string_view text, std::string_view cast) {
  if (text.empty() && cast.empty())
    return true;
  const auto names = Performers(s);
  if (!cast.empty() && names.find(cast) == std::string::npos)
    return false;
  if (text.empty())
    return true;
  const auto fields = Pv(s.id) + " " + s.title + " " + s.english + " " +
                      s.reading + " " + s.artist + " " + s.search_aliases +
                      " " + names;
  auto upper = [](char c) { return c >= 'a' && c <= 'z' ? c - 32 : int(c); };
  return !std::ranges::search(fields, text, std::ranges::equal_to{}, upper,
                              upper)
              .empty();
}
}  // namespace anydiva::catalog
