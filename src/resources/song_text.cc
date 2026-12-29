#include <charconv>
#include <string>
#include <string_view>
#include <utility>

#include "resources/rom.h"

namespace anydiva {
namespace {

// 2A261C 的语言序号与 4B119F 的共用标志。简繁中文的文字表仍用基础 PV 字段，
// 韩语菜单有独立图集，曲名、读音和歌词则与英语及四种欧洲语言共用。
bool UsesEnglishFields(std::string_view language) {
  return language == "en" || language == "kr" || language == "fr" ||
         language == "it" || language == "ge" || language == "sp";
}

// 模组经常只提供一种语言。空串视作缺项，不借用其他插入层的同编号文字。
std::string_view Field(const TableRow& fields, const std::string& key) {
  auto it = fields.find(key);
  if (it == fields.end() ||
      it->second.find_first_not_of(" \t\r\n") == std::string::npos)
    return {};
  return it->second;
}

// 4B1BBF 一次选择整组歌词，DSC 按原编号查行。英文组稀疏时保留空槽，
// 仅在整组缺失时允许模组回退。原始换行转义在进入字形排版前还原。
SlotNames Lines(const TableRow& fields, const std::string& prefix) {
  SlotNames result;
  for (auto it = fields.lower_bound(prefix);
       it != fields.end() && it->first.starts_with(prefix); ++it) {
    auto id = std::string_view(it->first).substr(prefix.size());
    int n = -1;
    const auto end = id.data() + id.size();
    const auto [ptr, ec] = std::from_chars(id.data(), end, n);
    if (ec != std::errc{} || ptr != end || n < 0 || it->second.empty())
      continue;
    auto& line = result[n];
    line = it->second;
    for (auto pos = line.find("\\n"); pos != line.npos;
         pos = line.find("\\n", pos + 1))
      line.replace(pos, 2, 1, '\n');
  }
  return result;
}

// 4B6FD9、4B7D0F 与 4B7E0B 的名称选项独立于文件名。两种表中均可有槽 0。
std::string TrackText(const TableRow& fields, const std::string& prefix,
                      const std::string& name, bool use_english) {
  const auto base = Field(fields, prefix + name);
  const auto en = Field(fields, prefix + name + "_en");
  if (!en.empty() && (use_english || base.empty()))
    return std::string(en);
  return std::string(base);
}

}  // namespace

void Song::SelectText(const TableRow& fields, std::string_view language) {
  const bool use_english = UsesEnglishFields(language);
  search_aliases.clear();
  auto select = [&](const char* key, const char* alt, bool searchable) {
    const auto base = Field(fields, key);
    const auto en = Field(fields, alt);
    const bool english_selected = !en.empty() && (use_english || base.empty());
    const auto other = english_selected ? base : en;
    if (searchable && !other.empty() &&
        other != (english_selected ? en : base)) {
      if (!search_aliases.empty())
        search_aliases += ' ';
      search_aliases += other;
    }
    return std::string(english_selected ? en : base);
  };
  english = Field(fields, "song_name_en");
  title = select("song_name", "song_name_en", true);
  // 编辑包可能额外给出第二个译名和罗马字。仅作检索，不改变原始语言分组与显示标题。
  for (const char* key : {"song_name_en2", "song_name_ro"}) {
    const auto alias = Field(fields, key);
    if (alias.empty() || alias == title || alias == english ||
        search_aliases.find(alias) != std::string::npos)
      continue;
    if (!search_aliases.empty())
      search_aliases += ' ';
    search_aliases += alias;
  }
  reading = select("song_name_reading", "song_name_reading_en", true);
  artist = select("songinfo.music", "songinfo_en.music", true);
  lyrics = select("songinfo.lyrics", "songinfo_en.lyrics", false);
  arranger = select("songinfo.arranger", "songinfo_en.arranger", false);
  verses = Lines(fields, use_english ? "lyric_en." : "lyric.");
  if (verses.empty())
    verses = Lines(fields, use_english ? "lyric." : "lyric_en.");

  for (const auto& [slot, file] : vocal_files) {
    const auto prefix = "ex_song." + std::to_string(slot) + ".";
    auto label = TrackText(fields, prefix, "name", use_english);
    if (!label.empty())
      vocal_names.emplace(slot, std::move(label));
  }
  for (const auto& [slot, file] : alternate_files) {
    const auto prefix = "another_song." + std::to_string(slot) + ".";
    auto label = TrackText(fields, prefix, "name", use_english);
    const auto singer =
        TrackText(fields, prefix, "vocal_disp_name", use_english);
    if (label.empty())
      label = singer;
    else if (!singer.empty() && label.find(singer) == label.npos)
      label += " / " + singer;
    if (!label.empty())
      alternate_names.emplace(slot, std::move(label));
  }
}
}  // namespace anydiva
