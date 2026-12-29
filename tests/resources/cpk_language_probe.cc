// 只读实盘验证。对每种语言分别挂载本体与完整 DLC，报告数值和包内来源，不导出歌词或图片。
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "menu/option_text.h"
#include "resources/asset_io.h"
#include "resources/cpk_reader.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "sprites/sprites.h"
#include "sprites/sprites_aet.h"

namespace {
namespace fs = std::filesystem;
using namespace anydiva;
using std::string;
using std::string_view;

struct Language {
  const char* code;
  bool english;
  bool european;
};

// 2A261C 的跳表给出 1–8 对应目录。4B119F 按 1、4–8 选择英文 PV 字段。
// 日文的 CPK 根没有额外后缀，界面使用 ja，动态菜单字符串表使用 jp。
constexpr Language kLanguages[]{
    {"base", false, false}, {"en", true, false}, {"cn", false, false},
    {"tw", false, false},   {"kr", true, false}, {"fr", true, true},
    {"it", true, true},     {"ge", true, true},  {"sp", true, true}};

// 非空的完整十进制索引。只对表中的数值字段允许后接空白和注释。
int Number(string_view input, bool comment = false) {
  const char* end = input.data() + input.size();
  int n = -1;
  auto [next, ec] = std::from_chars(input.data(), end, n);
  return ec == std::errc{} &&
                 (next == end || (comment && (*next == ' ' || *next == '\t')))
             ? n
             : -1;
}

// 只保留包名和包内路径，模组路径不含用户安装位置。
string Source(const fs::path& file) {
  auto source = sprites::Lower(AssetSource(file));
  if (source.empty())
    return {};
  auto marker = source.find("!/");
  if (marker == string::npos)
    return "mod";
  auto pos = source.find_last_of("/\\", marker);
  return source.substr(pos == string::npos ? 0 : pos + 1);
}

// 覆盖优先级来自 2A23E0，故意不调用生产 AssetPrefixes。语言根优先于物理包。
std::vector<string> Roots(Language language, bool dlc) {
  std::vector<string> roots;
  if (dlc)
    roots = {"rom_steam_region_dlc_kr", "rom_steam_region_dlc",
             "rom_steam_dlc"};
  const string lang = language.code;
  if (lang != "base") {
    roots.push_back("rom_steam_region_" + lang);
    roots.push_back("rom_steam_" + lang);
  }
  if (language.european)
    roots.insert(roots.end(), {"rom_steam_region_en", "rom_steam_en"});
  roots.insert(roots.end(), {"rom_steam_region", "rom_steam"});
  if (!language.european && lang != "base")
    roots.push_back("rom_switch_" + lang);
  roots.insert(roots.end(), {"rom_switch", "rom_ps4_patch", "rom_ps4_dlc",
                             "rom_ps4", "", "rom_ps4_fix"});
  return roots;
}

using FileMap = std::map<string, string>;
using Inventory = std::map<string, FileMap>;

struct PackIndex {
  std::array<Inventory, 2> roots;
  std::set<string> jackets;
};

constexpr string_view kCoverPrefix = "2d/spr_sel_pv", kCoverSuffix = ".farc";

// 数字部分保留前导零，与原始图块名一致。缩略图的 pvtmb 不能当专用图集。
string JacketId(string_view file) {
  if (!file.starts_with(kCoverPrefix) || !file.ends_with(kCoverSuffix))
    return {};
  const auto id =
      file.substr(kCoverPrefix.size(),
                  file.size() - kCoverPrefix.size() - kCoverSuffix.size());
  return Number(id) >= 0 ? string(id) : string{};
}

// 以真实语言目录判定专用层，不能用目录名长度。rom_steam_dlc 和 rom_switch_en 等长。
bool LanguageRoot(const string& root) {
  for (const auto& language : kLanguages)
    if (string_view(language.code) != "base" &&
        root.ends_with(string("_") + language.code))
      return true;
  return false;
}

// 检查真实目录索引而非按曲号猜测应该有多少语言专属资源。只保留本测试涉及的文件。
PackIndex IndexFiles(const fs::path& game) {
  PackIndex index;
  for (const string name : {"diva_dlc00_region.cpk", "diva_dlc00.cpk",
                            "diva_main_region.cpk", "diva_main.cpk"}) {
    if (!AssetIsFile(game / name))
      throw std::runtime_error("Missing " + name);
    CpkReader pack(game / name);
    for (const auto& path : pack.Names()) {
      auto key = sprites::Lower(path);
      const auto pos = key.find("rom/");
      if (pos == string::npos || (pos && key[pos - 1] != '/'))
        continue;
      const auto root = pos ? key.substr(0, pos - 1) : string{};
      const auto file = key.substr(pos + 4);
      if (file != "pv_db.txt" && file != "mdata_pv_db.txt" &&
          !file.starts_with("lang2/") && !file.starts_with("2d/aet_") &&
          !file.starts_with("2d/spr_") && !file.starts_with("movie/") &&
          !file.starts_with("photo_print/"))
        continue;
      if (!name.starts_with("diva_dlc"))
        index.roots[0][root].try_emplace(file, name + "!/" + key);
      index.roots[1][root].try_emplace(file, name + "!/" + key);
      // 语言专用图集和 DLC 图集均需要与当前实际可见的文件、图块逐项核对。
      auto id = JacketId(file);
      if (!id.empty() && (name.starts_with("diva_dlc") || LanguageRoot(root)))
        index.jackets.insert(id);
    }
  }
  return index;
}

struct Definition {
  std::map<string, string> fields;
  SlotNames original, english;
  int date = -1;

  // 未声明的备用字段不在有效表中生成空记录。
  const string& Get(const string& key) const {
    static const string empty;
    auto it = fields.find(key);
    return it == fields.end() ? empty : it->second;
  }
};

using Catalog = std::map<int, Definition>;

// 单独按行读取原始数据。歌词中的空格、标点和反斜线保留，只还原脚本换行。
void AddText(Definition& row, string_view key, string value) {
  if (key.starts_with("lyric.") || key.starts_with("lyric_en.")) {
    auto& lines = key.starts_with("lyric_en.") ? row.english : row.original;
    int n = Number(key.substr(key.find('.') + 1));
    if (n < 0)
      return;
    for (auto pos = value.find("\\n"); pos != string::npos;
         pos = value.find("\\n", pos + 1))
      value.replace(pos, 2, 1, '\n');
    if (value.empty())
      lines.erase(n);
    else
      lines[n] = std::move(value);
    return;
  }
  if (key == "date" || key == "bpm" || key == "song_file_name" ||
      key.starts_with("song_name") || key.starts_with("songinfo.") ||
      key.starts_with("songinfo_en."))
    row.fields[string(key)] = value.find_first_not_of(" \t\r\n") == string::npos
                                  ? string{}
                                  : std::move(value);
}

// 每张表在自身范围内组装定义。官方按日期选新记录，启用追加表时完整的后项覆盖前项。
Catalog ReadCatalog(const Rom& rom) {
  Catalog catalog;
  const bool extensions = !AssetPvTables(rom.root).empty();
  for (const auto& path : TablePaths(rom, "pv_db.txt")) {
    AssetInput input(path, std::ios::binary);
    if (!input)
      throw std::runtime_error("Cannot read PV source");
    Catalog rows;
    string line;
    while (std::getline(input, line)) {
      if (line.starts_with("\xef\xbb\xbf"))
        line.erase(0, 3);
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      auto dot = line.find('.'), equal = line.find('=');
      if (!line.starts_with("pv_") || dot == string::npos ||
          equal == string::npos || dot >= equal)
        continue;
      const string_view text(line);
      int pv = Number(text.substr(3, dot - 3));
      if (pv > 0)
        AddText(rows[pv], text.substr(dot + 1, equal - dot - 1),
                line.substr(equal + 1));
    }
    if (input.bad())
      throw std::runtime_error("Failed reading PV source");
    for (auto& [id, row] : rows) {
      row.date = Number(row.Get("date"), true);
      if (row.date < 0 || Number(row.Get("bpm"), true) < 0 ||
          row.Get("song_name").empty() ||
          row.Get("song_name_reading").empty() ||
          row.Get("song_file_name").empty())
        continue;
      if (extensions || !catalog.contains(id) || catalog.at(id).date < row.date)
        catalog.insert_or_assign(id, std::move(row));
    }
  }
  return catalog;
}

struct Stats {
  int errors = 0, title_en = 0, reading_en = 0, music_en = 0, words_en = 0,
      arrangement_en = 0;
  int lyric_songs = 0, lyric_lines = 0, lyrics_en = 0, lyrics_fallback = 0;
  int routes = 0, overlays = 0, local_aet = 0, local_spr = 0,
      english_fallback = 0;
  int check_jackets = 0, changed_logos = 0, changed_jackets = 0,
      changed_backgrounds = 0;
  std::set<int> songs;
  std::set<string> localized_jackets;
  std::set<string> excluded_jackets, missing_audio, partial_charts, no_charts;
  std::set<string> hidden, missing_movie, missing_motion, missing_stage,
      missing_backdrop;
  int mod_songs = 0, declared_mod_songs = 0, missing_scripts = 0;

  // 只打印少量字段标识，不显示用户目录、曲名或歌词正文。
  void Require(bool ok, const string& context) {
    if (!ok && ++errors <= 6)
      std::cerr << "mismatch " << context << '\n';
  }
};

// 将完整曲库里的文件映射回本体，不能直接检查完整挂载的文件。
fs::path InBase(const Rom& base, const Rom& complete, const fs::path& path) {
  if (path.empty())
    return {};
  return base.Local(path.lexically_relative(complete.root).generic_string());
}

// 已排除主轨、脚本和影片缺失。独立核查所有难度是否都实际引用了独立 DLC 的资源。
// 从完整游戏的物理包反向取证，不依赖生产端的静态候选或缓存。
void CheckScenes(const Rom& base, const Rom& complete, const Song& song,
                 const FilteredSong& hidden, Stats& stats) {
  const auto id = sprites::PvCode(song.id);
  bool motion = false, stage = false, backdrop = false;
  int playable = 0;
  for (const auto& chart : song.charts) {
    const auto path = InBase(base, complete, chart.path);
    if (!AssetAvailable(path))
      continue;
    ++playable;
    bool blocked = false;
    const auto script = DscScript::Load(path);
    const auto view = song.ForChart(chart);
    for (int branch = 1; branch <= (script.has_alternates ? 2 : 1); ++branch) {
      const auto timeline = ChartTimeline::Project(script, branch, view.edit);
      auto require_motion = [&](int performer, int slot) {
        const auto name = view.Motion(performer, slot, &chart);
        if (base.MotionPath(name).empty() &&
            Source(complete.MotionPath(name)).starts_with("diva_dlc"))
          motion = blocked = true;
      };
      bool primary = false;
      for (const auto& cue : timeline.motions) {
        primary |= cue.performer == 0;
        require_motion(cue.performer, cue.index);
      }
      if (!primary)
        require_motion(0, 1);
      for (std::size_t i = 0; i < timeline.fields.size(); ++i) {
        const auto& cue = timeline.fields[i];
        auto field = view.fields.find(cue.index);
        if (field != view.fields.end()) {
          if (base.StagePath(field->second).empty() &&
              Source(complete.StagePath(field->second)).starts_with("diva_dlc"))
            stage = blocked = true;
          continue;
        }
        const double end = i + 1 < timeline.fields.size()
                               ? timeline.fields[i + 1].time
                               : timeline.end_time;
        if (end <= cue.time || !view.SpriteBackdrop(cue.index))
          continue;
        const auto& row = view.field_data.at(cue.index);
        const auto file = "2d/" + sprites::Lower(row.at("spr_set_back"));
        if (!AssetAvailable(base.Local(file + ".bin")) &&
            !AssetAvailable(base.Local(file + ".farc")) &&
            Source(complete.Local(file + ".farc")).starts_with("diva_dlc"))
          backdrop = blocked = true;
      }
    }
    stats.Require(blocked, id + " hidden despite playable " + chart.label);
  }
  stats.Require(playable > 0 && motion == hidden.missing_motion &&
                    stage == hidden.missing_stage &&
                    backdrop == hidden.missing_backdrop,
                id + " scene dependency sources");
}

// 不能把曲库声明等同可播放。按原始音轨名与各难度实际脚本分别核对，缺件单独披露。
void CheckAvailability(const Rom& rom, const Song& song, const Definition& row,
                       Stats& stats, const Rom* complete,
                       const FilteredSong* hidden) {
  const auto id = sprites::PvCode(song.id);
  stats.declared_mod_songs += song.mod_definition;
  stats.mod_songs += song.mod_definition && !hidden;
  const auto audio = rom.Local(row.Get("song_file_name"));
  const bool present = AssetIsFile(audio);
  if (!hidden)
    stats.Require(present ? song.audio_path == audio : song.audio_path.empty(),
                  id + " main audio");
  if (!present)
    stats.missing_audio.insert(id);
  bool any = false;
  for (const auto& chart : song.charts) {
    const auto path = hidden ? InBase(rom, *complete, chart.path) : chart.path;
    const bool exists = sprites::Lower(path.extension().string()) == ".dsc" &&
                        AssetIsFile(path);
    if (!hidden)
      stats.Require(chart.exists == exists, id + " chart visibility");
    stats.missing_scripts += !exists;
    if (!exists)
      stats.partial_charts.insert(id);
    any |= exists;
  }
  if (!any)
    stats.no_charts.insert(id);
  if (!hidden) {
    stats.Require(any == (song.Choose() != nullptr), id + " chart selection");
    return;
  }
  const bool movie =
      song.MusicOnly() && !song.AnimationOnly() &&
      !AssetAvailable(InBase(rom, *complete, song.movie_path)) &&
      !AssetAvailable(InBase(rom, *complete, song.second_movie_path));
  const bool chart = !any && (!song.MusicOnly() || movie);
  stats.Require(hidden->missing_audio == !present &&
                    hidden->missing_chart == chart &&
                    hidden->missing_movie == movie,
                id + " playback dependencies");
  if (movie)
    stats.missing_movie.insert(id);
  if (hidden->missing_motion)
    stats.missing_motion.insert(id);
  if (hidden->missing_stage)
    stats.missing_stage.insert(id);
  if (hidden->missing_backdrop)
    stats.missing_backdrop.insert(id);
  if (present && !movie && !chart)
    CheckScenes(rom, *complete, song, *hidden, stats);
}

// 独立比较标题、读音、作曲、作词、编曲及全部歌词行。英文缺整组才回退，不逐行拼接。
void CheckText(const Rom& rom, Language lang, Stats& stats,
               const Rom* complete) {
  auto catalog = ReadCatalog(rom);
  stats.Require(
      rom.songs.size() + rom.filtered_songs.size() == catalog.size() &&
          !catalog.empty(),
      "catalog size");
  auto check = [&](const Song& song, const FilteredSong* hidden) {
    auto it = catalog.find(song.id);
    const auto id = std::to_string(song.id);
    stats.Require(it != catalog.end(), id + " definition");
    if (it == catalog.end())
      return;
    const auto& row = it->second;
    CheckAvailability(rom, song, row, stats, complete, hidden);
    auto field = [&](const string& value, const string& base, const string& en,
                     int& counter) {
      const auto& english = row.Get(en);
      const auto& primary = row.Get(base);
      bool use = !english.empty() && (lang.english || primary.empty());
      counter += use;
      stats.Require(value == (use ? english : primary), id + " " + base);
    };
    field(song.title, "song_name", "song_name_en", stats.title_en);
    field(song.reading, "song_name_reading", "song_name_reading_en",
          stats.reading_en);
    field(song.artist, "songinfo.music", "songinfo_en.music", stats.music_en);
    field(song.lyrics, "songinfo.lyrics", "songinfo_en.lyrics", stats.words_en);
    field(song.arranger, "songinfo.arranger", "songinfo_en.arranger",
          stats.arrangement_en);
    stats.Require(song.english == row.Get("song_name_en"),
                  id + " English search title");
    const bool use =
        !row.english.empty() && (lang.english || row.original.empty());
    const auto& lines = use ? row.english : row.original;
    stats.lyrics_en += use;
    stats.lyrics_fallback += !lines.empty() && lang.english != use;
    stats.lyric_songs += !lines.empty();
    stats.lyric_lines += int(lines.size());
    stats.Require(song.verses == lines, id + " lyric group");
  };
  for (const auto& song : rom.songs) {
    stats.Require(stats.songs.insert(song.id).second, "duplicate song");
    check(song, nullptr);
  }
  for (const auto& hidden : rom.filtered_songs) {
    const auto id = sprites::PvCode(hidden.id);
    const auto* source = complete ? complete->Find(hidden.id) : nullptr;
    stats.Require(!rom.Find(hidden.id) && stats.hidden.insert(id).second &&
                      source && hidden.title == source->title,
                  id + " filtered definition");
    if (source)
      check(*source, &hidden);
  }
}

// 统计选中包层和英文回退层。模组单独计数，不把高优先级的本地文件当成 CPK 名字不匹配。
void CheckRoutes(const Rom& rom, const PackIndex& index, Language language,
                 bool dlc, bool mods, Stats& stats) {
  std::set<string> seen;
  const auto& all = index.roots[dlc];
  const string lang = language.code;
  for (const auto& root : Roots(language, dlc)) {
    auto files = all.find(root);
    if (files == all.end())
      continue;
    for (const auto& [file, expected] : files->second) {
      if (!seen.insert(file).second)
        continue;
      auto source = Source(rom.Local(file));
      ++stats.routes;
      if (mods && source == "mod") {
        ++stats.overlays;
        continue;
      }
      stats.Require(source == expected, file + " source");
      if (root.ends_with("_" + lang)) {
        stats.local_aet +=
            file.starts_with("2d/aet_") && file.ends_with(".bin");
        stats.local_spr +=
            file.starts_with("2d/spr_") && file.ends_with(".farc");
        auto number = JacketId(file);
        if (!number.empty())
          stats.localized_jackets.insert(number);
      }
      if (language.european && root.ends_with("_en"))
        ++stats.english_fallback;
    }
  }
  // 关闭 DLC 时补充表不能由包中泄漏，用户主动叠加的同名松散表允许生效。
  const auto main = Source(rom.Local("pv_db.txt"));
  const auto extra = Source(rom.Local("mdata_pv_db.txt"));
  stats.Require(!main.empty(), "missing main table");
  stats.Require((mods && extra == "mod") || dlc == !extra.empty(),
                "DLC table visibility");
  stats.Require(stats.routes > 0, "empty routing inventory");
}

using Images = std::map<string, SceneImage>;

// 从物理目录判断本挂载组合能否找到专用图集，不借用生产路径选择结果。
bool Indexed(const PackIndex& index, Language language, bool dlc,
             const string& file) {
  const auto& all = index.roots[dlc];
  for (const auto& root : Roots(language, dlc)) {
    auto it = all.find(root);
    if (it != all.end() && it->second.contains(file))
      return true;
  }
  return false;
}

// 只解码真实语言层或 DLC 层出现过的图集。模组可独立声明 DLC 曲目或替换图集。
void CheckJackets(const Rom& rom, const PackIndex& index, Language language,
                  bool dlc, bool mods, Images& baseline, Stats& stats) {
  for (const auto& id : index.jackets) {
    const auto file = string(kCoverPrefix) + id + string(kCoverSuffix);
    const auto source = Source(rom.Local(file));
    const bool available = Indexed(index, language, dlc, file);
    const bool excluded =
        !dlc && !available && Indexed(index, language, true, file);
    stats.Require((mods && source == "mod") || available == !source.empty(),
                  id + " jacket source");
    if (!rom.Find(Number(id)) && !stats.hidden.contains(id))
      continue;
    auto art = sprites::Load(rom.root, "sel_pv" + id);
    if (excluded && source.empty() && art.empty()) {
      stats.excluded_jackets.insert(id);
      continue;
    }
    if (!available && source.empty() && art.empty())
      continue;  // 该语言从未包含此图集。
    for (const string layer : {"song_jk", "song_logo", "song_bg"}) {
      auto name = layer + id;
      auto tile = art.find(name);
      stats.Require(tile != art.end(), name + " tile");
      if (tile == art.end())
        continue;
      auto image = tile->second.Decode();
      stats.Require(image.width > 0 && image.height > 0, name + " empty");
      if (layer == "song_jk")
        ++stats.check_jackets;
      if (string_view(language.code) == "base") {
        baseline.emplace(name, std::move(image));
        continue;
      }
      auto old = baseline.find(name);
      if (old == baseline.end())
        continue;  // 仅本语言模组声明的额外曲目。
      const auto& ref = old->second;
      if (image.width == ref.width && image.height == ref.height &&
          image.rgba == ref.rgba)
        continue;
      stats.changed_jackets += layer == "song_jk";
      stats.changed_logos += layer == "song_logo";
      stats.changed_backgrounds += layer == "song_bg";
    }
  }
}

// 动态菜单文字源自 str_array，选曲图形分别从 AET 和 SPR 读取。打开后检查实际合成和像素。
void CheckSelector(const Rom& rom, Language language, Stats& stats) {
  const string code = language.code;
  OptionText options;
  stats.Require(options.Load(rom.root, code == "base" ? "ja" : code) &&
                    !options.Lookup(0x2e, "").empty(),
                "option text");
  auto data = sprites::Read(
      sprites::AnimationPath(rom.root, "nswgam_songselector"), 64u << 20);
  sprites::Bank bank(data);
  auto atlas = sprites::Load(rom.root, "nswgam_songselector");
  stats.Require(!bank.comps.empty() && !atlas.empty(), "selector bank");
  if (!atlas.empty())
    stats.Require(atlas.begin()->second.Decode().width > 0, "selector sprite");
}

// 以分号列出物理语言覆盖到的曲目，不输出绝对安装路径、歌曲正文或图像数据。
string Join(const std::set<string>& values) {
  string text;
  for (const auto& value : values) {
    if (!text.empty())
      text += ";";
    text += value;
  }
  return text;
}

// 同一轮对照共用日文的像素样本。每个语言独立持有并释放 ROM 挂载，避免不同查找顺序互相缓存。
int Probe(const fs::path& game, const fs::path& output, bool mods) {
  const auto index = IndexFiles(game);
  std::ofstream csv;
  csv.exceptions(std::ios::badbit | std::ios::failbit);
  csv.open(output, std::ios::binary);
  csv << "language,dlc,mods,songs,english_titles,english_readings,english_music,"
         "english_lyricists,english_arrangers,lyric_songs,lyric_lines,english_verses,"
         "verse_group_fallbacks,routes,mod_overrides,localized_aet,localized_spr,"
         "english_fallback_files,localized_cover_ids,art_samples,changed_jackets,"
         "changed_logos,changed_backgrounds,pv_table,dlc_table,strings,selector_aet,"
         "selector_spr,thumbnails,mod_songs,dlc_excluded_covers,dlc_excluded_cover_ids,"
         "missing_main_audio,missing_main_audio_ids,missing_scripts,missing_script_pv_ids,"
         "no_charts,no_chart_ids,declared_songs,declared_mod_songs,filtered_songs,filtered_ids,missing_movie_ids,"
         "missing_motion_ids,missing_stage_ids,missing_backdrop_ids,errors\n";
  int errors = 0;
  std::array<std::set<int>, 2> base_songs;
  for (bool dlc : {false, true}) {
    Images baseline;
    for (auto language : kLanguages) {
      const string code = language.code;
      AssetOptions options;
      options.language = code;
      options.dlc = dlc;
      options.mods = mods;
      const auto rom = Rom::Open(game, options);
      Stats s;
      s.Require((!dlc && mods) || rom.filtered_songs.empty(),
                "unexpected filtering");
      std::optional<Rom> complete;
      if (!rom.filtered_songs.empty()) {
        options.dlc = true;
        complete = Rom::Open(game, options);
      }
      CheckRoutes(rom, index, language, dlc, mods, s);
      CheckText(rom, language, s, complete ? &*complete : nullptr);
      CheckSelector(rom, language, s);
      CheckJackets(rom, index, language, dlc, mods, baseline, s);
      if (code == "base")
        base_songs[dlc] = s.songs;
      if (!mods) {
        s.Require(base_songs[dlc] == s.songs, "different language catalog");
        if (dlc)
          s.Require(
              s.songs.size() > base_songs[0].size() &&
                  std::includes(s.songs.begin(), s.songs.end(),
                                base_songs[0].begin(), base_songs[0].end()),
              "DLC catalog");
      }
      auto source = [&](const string& path) { return Source(rom.Local(path)); };
      csv << code << ',' << dlc << ',' << mods << ',' << s.songs.size() << ','
          << s.title_en << ',' << s.reading_en << ',' << s.music_en << ','
          << s.words_en << ',' << s.arrangement_en << ',' << s.lyric_songs
          << ',' << s.lyric_lines << ',' << s.lyrics_en << ','
          << s.lyrics_fallback << ',' << s.routes << ',' << s.overlays << ','
          << s.local_aet << ',' << s.local_spr << ',' << s.english_fallback
          << ',' << Join(s.localized_jackets) << ',' << s.check_jackets << ','
          << s.changed_jackets << ',' << s.changed_logos << ','
          << s.changed_backgrounds << ',' << source("pv_db.txt") << ','
          << source("mdata_pv_db.txt") << ','
          << source("lang2/" + (code == "base" ? string("jp") : code) +
                    "/str_array.bin")
          << ',' << source("2d/aet_nswgam_songselector.bin") << ','
          << source("2d/spr_nswgam_songselector.farc") << ','
          << source("2d/spr_sel_pvtmb.farc") << ',' << s.mod_songs << ','
          << s.excluded_jackets.size() << ',' << Join(s.excluded_jackets) << ','
          << s.missing_audio.size() << ',' << Join(s.missing_audio) << ','
          << s.missing_scripts << ',' << Join(s.partial_charts) << ','
          << s.no_charts.size() << ',' << Join(s.no_charts) << ','
          << s.songs.size() + s.hidden.size() << ',' << s.declared_mod_songs
          << ',' << s.hidden.size() << ',' << Join(s.hidden) << ','
          << Join(s.missing_movie) << ',' << Join(s.missing_motion) << ','
          << Join(s.missing_stage) << ',' << Join(s.missing_backdrop) << ','
          << s.errors << std::endl;
      std::cout << code << " dlc=" << dlc << " mods=" << mods
                << " songs=" << s.songs.size() << " routes=" << s.routes
                << " filtered=" << s.hidden.size()
                << " lyrics=" << s.lyric_lines << " mismatches=" << s.errors
                << std::endl;
      errors += s.errors;
    }
  }
  return errors ? 1 : 0;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3 || argc > 4 ||
      (argc == 4 && std::string_view(argv[3]) != "--mods")) {
    std::cerr << "usage: cpk_language_probe GAME OUTPUT.csv [--mods]\n";
    return 2;
  }
  try {
    return Probe(argv[1], argv[2], argc == 4);
  } catch (const std::exception& e) {
    std::cerr << "language probe failed " << e.what() << '\n';
    return 1;
  }
}
