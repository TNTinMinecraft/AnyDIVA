#include "resources/rom.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string_view>

#include "resources/asset_io.h"
#include "resources/song_availability.h"

namespace {
namespace fs = std::filesystem;
using namespace anydiva;

void Check(bool ok, std::string_view message) {
  if (!ok)
    throw std::runtime_error(std::string(message));
}

template <class F>
void Reject(F action, std::string_view message) {
  try {
    action();
  } catch (const std::exception&) {
    return;
  }
  throw std::runtime_error(std::string(message));
}

struct Scratch {
  fs::path path;

  Scratch()
      : path(fs::temp_directory_path() /
             ("AnyDIVA-rom-" + std::to_string(std::chrono::steady_clock::now()
                                                  .time_since_epoch()
                                                  .count()))) {
    Check(fs::create_directory(path),
          "Cannot create a temporary test directory");
  }

  ~Scratch() {
    std::error_code error;
    fs::remove_all(path, error);
  }
};

// 列表长度可在补表中缩短。按原始槽号取文件，只有列表未命中时才回退单文件。
void MovieLists() {
  Scratch scratch;
  const auto dir = scratch.path;
  std::ofstream(dir / "pv_db.txt") << "pv_001.song_name=Two\n"
                                      "pv_001.movie_file_name=rom/old.usm\n"
                                      "pv_001.movie_list.1.name=rom/two.mp4\n"
                                      "pv_001.movie_list.0.name=rom/one.usm\n"
                                      "pv_001.movie_list.length=2\n"
                                      "pv_002.song_name=Fallback\n"
                                      "pv_002.movie_list.1.name=rom/one.usm\n"
                                      "pv_002.movie_list.length=2\n"
                                      "pv_002.movie_file_name=rom/old.usm\n"
                                      "pv_003.song_name=Sparse\n"
                                      "pv_003.movie_list.length=2\n"
                                      "pv_003.movie_list.1.name=rom/two.usm\n";
  std::ofstream(dir / "patch_pv_db.txt") << "pv_002.movie_list.length=1\n";
  for (auto name : {"old.usm", "one.usm", "two.usm"})
    std::ofstream(dir / name) << "sample";
  const auto rom = Rom::Open(dir);
  const auto& pair = rom.songs.at(0);
  const auto& fallback = rom.songs.at(1);
  const auto& sparse = rom.songs.at(2);
  Check(pair.movie_path == dir / "one.usm" &&
            pair.second_movie_path == dir / "two.usm",
        "Movie slot order or list precedence");
  Check(fallback.movie_path == dir / "old.usm" &&
            fallback.second_movie_path.empty(),
        "List length ignored across patches");
  Check(sparse.movie_path.empty() &&
            sparse.second_movie_path == dir / "two.usm" &&
            sparse.GetVideoLayer(1) == VideoLayer::kFull,
        "Sparse movie list lost slot identity");
}

// 同一场次在普通谱只存在一个零时长片段，在极难谱持续一秒。只淘汰实际用到缺图的谱。
void RequiredBackdrops() {
  Scratch scratch;
  const auto dir = scratch.path;
  const auto hard = dir / "extreme.dsc";
  const auto normal = dir / "normal.dsc";
  auto write = [](const fs::path& file, int second) {
    const std::int32_t words[]{0x16030121, 1,      0, 14,     1,
                               14,         second, 1, 100000, 0};
    std::ofstream(file, std::ios::binary)
        .write(reinterpret_cast<const char*>(words), sizeof(words));
  };
  write(hard, 1);
  write(normal, 2);
  Rom rom;
  rom.root = dir;
  Song song;
  song.id = 10;
  song.parts[0][1] = "IDLE";
  song.field_data[1]["spr_set_back"] = "SPR_EDIT_MISSING";
  for (const auto& path : {hard, normal}) {
    auto& chart = song.charts.emplace_back();
    chart.path = path;
    chart.label = path == hard ? "EXTREME" : "NORMAL";
    chart.difficulty = path.stem().string();
    chart.exists = true;
  }
  Check(song.Choose() == &song.charts.front(), "Initial chart");
  Song partial = song;
  Check(!CheckSceneDependencies(rom, partial) &&
            partial.Choose() == &partial.charts.back() &&
            !partial.Choose("extreme", partial.charts.front().edition),
        "Partial missing background should disable only its actual user");
  write(normal, 1);
  Song blocked = song;
  auto missing = CheckSceneDependencies(rom, blocked);
  Check(missing && missing->id == song.id && missing->missing_backdrop &&
            !missing->missing_motion && !missing->missing_stage &&
            !blocked.Choose(),
        "Every playable chart depends on the missing background");
  fs::create_directories(dir / "2d");
  std::ofstream(dir / "2d/spr_edit_missing.farc") << "sample";
  Check(!CheckSceneDependencies(rom, song) &&
            song.Choose() == &song.charts.front(),
        "Background pack restored");
}

// 同一份原始表分两组取文本。保留母语检索键、歌曲槽和稀疏歌词编号。
void LanguageFields() {
  Scratch scratch;
  const auto dir = scratch.path / "rom";
  fs::create_directory(dir);
  std::ofstream(dir / "pv_db.txt")
      << "pv_001.song_name=Native\n"
         "pv_001.song_name_en=Translated\n"
         "pv_001.song_name_en2=Alternate spelling\n"
         "pv_001.song_name_ro=Romanization\n"
         "pv_001.song_name_reading=First\n"
         "pv_001.song_name_reading_en=Second\n"
         "pv_001.songinfo.music=Composer\n"
         "pv_001.songinfo_en.music=Artist\n"
         "pv_001.songinfo.lyrics=Writer\n"
         "pv_001.songinfo_en.lyrics=Author\n"
         "pv_001.songinfo.arranger=Original\n"
         "pv_001.lyric.003=Base\n"
         "pv_001.lyric.007=Only base\n"
         "pv_001.lyric_en.003=Two\\nlines\n"
         "pv_001.ex_song.3.file=rom/v.ogg\n"
         "pv_001.ex_song.3.name=Vocal\n"
         "pv_001.ex_song.3.name_en=Singer\n"
         "pv_001.another_song.1.song_file_name=rom/alt.ogg\n"
         "pv_001.another_song.1.name=Alt\n"
         "pv_001.another_song.1.name_en=Mix\n"
         "pv_001.another_song.1.vocal_disp_name=Singer A\n"
         "pv_001.another_song.1.vocal_disp_name_en=Voice\n"
         "pv_002.song_name=Fallback\n"
         "pv_002.lyric.004=Fallback\n";
  for (std::string code :
       {"base", "cn", "tw", "en", "fr", "ge", "it", "sp", "kr"}) {
    AssetOptions options;
    options.language = code;
    options.dlc = false;
    const auto rom = Rom::Open(dir, options);
    Check(rom.songs.size() == 2 && rom.filtered_songs.empty(),
          "Loose ROM rejected a song without a separate DLC package");
    const bool en = code != "base" && code != "cn" && code != "tw";
    const auto& song = rom.songs.at(0);
    Check(song.title == (en ? "Translated" : "Native") &&
              song.reading == (en ? "Second" : "First") &&
              song.artist == (en ? "Artist" : "Composer") &&
              song.lyrics == (en ? "Author" : "Writer") &&
              song.arranger == "Original",
          "PV language group");
    Check(song.search_aliases.find(en ? "Native" : "Translated") !=
              std::string::npos,
          "Missing alternate search key");
    Check(song.search_aliases.find("Alternate spelling") != std::string::npos &&
              song.search_aliases.find("Romanization") != std::string::npos,
          "Secondary English title or romanization missing from aliases");
    Check(song.verses.at(3) == (en ? "Two\nlines" : "Base") &&
              song.verses.contains(7) != en,
          "Mixed lyric groups");
    Check(song.vocal_names.at(3) == (en ? "Singer" : "Vocal") &&
              song.alternate_names.at(1) ==
                  (en ? "Mix / Voice" : "Alt / Singer A"),
          "Localized variant name");
    Check(rom.songs.at(1).title == "Fallback" &&
              rom.songs.at(1).verses.at(4) == "Fallback",
          "No localized group fallback");
  }
}

void Unit() {
  Scratch scratch;
  auto dir = scratch.path / "rom";
  fs::create_directory(dir);
  std::ofstream(dir / "game_db.txt") << "game.npr_chara_lightness=1.25\n";
  std::ofstream(dir / "pv_db.txt", std::ios::binary)
      << "\xef\xbb\xbfpv_023.song_name=Original\r\n"
         "#pv_002.song_name=ignored\n"
         "pv_023.songinfo.music=A=B\n"
         "pv_023.lyric.001=one\\ntwo\n"
         "pv_023.performer.0.chara=ABC\n"
         "pv_023.performer.2.type=PSEUDO_SAME\n"
         "pv_023.performer.2.pseudo_same_id=1\n"
         "pv_023.performer.1.type=PSEUDO_SAME\n"
         "pv_023.motion.01=default\n"
         "pv_023.motion2P.01=partner\n"
         "pv_023.osage_init.02.motion=SECOND\n"
         "pv_023.osage_init.02.frame=0\n"
         "pv_023.osage_init.02.stage=ORIGINAL\n"
         "pv_023.osage_init.0.frame=0\n"
         "pv_023.osage_init.0.motion=FIRST\n"
         "pv_023.osage_init.0.stage=STG_A\n"
         "pv_023.osage_init.1.unknown=unused\n"
         "pv_023.osage_init.-1.motion=invalid\n"
         "pv_023.osage_init.3.motion=NO_FRAME\n"
         "pv_023.osage_init.4.frame=12bad\n"
         "pv_023.osage_init.5.frame=-2\n"
         "pv_023.osage_init.6.frame=15\n"
         "pv_023.osage_init.length=7\n"
         "pv_023.movie_file_name=rom/clip.mp4\n"
         "pv_023.song_file_name=rom/invalid.ogg\n"
         "pv_023.edit_effect.00=020\n"
         "pv_023.edit_effect.01=018\n"
         "pv_023.edit_effect_low_field.00=1\n"
         "pv_023.difficulty.extreme.0.script_file_name=rom/high.dsc\n"
         "pv_023.difficulty.extreme.0.edit_effect.00=071\n"
         "pv_023.difficulty.extreme.0.edit_effect_low_field.00=0\n"
         "pv_023.difficulty.extreme.0.field.01.stage=high\n"
         "pv_023.difficulty.extreme.0.field.01.auth_3d_list.2=cue\n"
         "pv_023.difficulty.extreme.0.field.01.auth_3d_frame_list.2=-1\n"
         "pv_023.difficulty.extreme.0.field.02.stage=outside\n"
         "pv_023.difficulty.extreme.0.field.length=1\n"
         "pv_023.difficulty.normal.0.script_file_name=low.dsc\n"
         "pv_023.difficulty.normal.0.level=PV_LV_03_5\n"
         "pv_023.difficulty.normal.0.motion.01=override\n"
         "pv_023.difficulty.normal.0.field.01.stage=undeclared\n"
         "pv_023.difficulty.extreme.1.script_file_name=missing.dsc\n"
         "pv_003.tutorial=1\n"
         "pv_003.song_name=Other\n";
  std::ofstream(dir / "patch_pv_db.txt")
      << "pv_023.song_name=Patched\n"
         "pv_023.osage_init.length=6\n"
         "pv_023.osage_init.2.stage= STG_B \n";
  std::ofstream(dir / "pv_field.txt")
      << "pv_023.field.01.stage=low\n"
         "pv_023.field.01.auth_3d_list.2=other_cue\n"
         "pv_023.field.01.auth_3d_frame_list.2=17\n"
         "pv_023.field.01.light=low_light\n"
         "pv_023.field.02.spr_set_back=background\n"
         "pv_023.field.length=2\n"
         "pv_003.field.01.aet_back=title\n";
  std::ofstream(dir / "stage_data.bin", std::ios::binary)
      << std::string(32, '\xff');
  for (auto name : {"high.dsc", "low.dsc", "clip.usm", "invalid.ogg"})
    std::ofstream(dir / name, std::ios::binary) << "12345678";

  auto rom = Rom::Open(scratch.path);
  Check(rom.root == dir && rom.songs.size() == 2 && rom.songs.front().id == 3,
        "Wrong mount or order");
  Check(rom.Find(3)->AnimationOnly(), "AET-only song not identified");
  Check(rom.Find(3)->tutorial && !rom.Find(23)->tutorial,
        "Tutorial flag not read from PV metadata");
  Check(rom.Find(23) && !rom.Find(99), "Wrong PV lookup");
  const auto& song = *rom.Find(23);
  Check(song.title == "Patched" && song.artist == "A=B" &&
            song.npr_lightness == 1.25f,
        "Table precedence");
  Check(song.movie_path == dir / "clip.usm" && !song.MusicOnly(),
        "USM substitution");
  Check(song.movie_surface.empty() &&
            song.GetVideoLayer(1) == VideoLayer::kBack &&
            song.GetVideoLayer(0) == VideoLayer::kHidden &&
            song.GetVideoLayer(2) == VideoLayer::kTextureOnly,
        "Implicit movie surface or MOVIE_DISP mode");
  auto front = song;
  front.movie_surface = "FRONT";
  Check(front.GetVideoLayer(1) == VideoLayer::kFront &&
            front.GetVideoLayer(2) == VideoLayer::kTextureOnly,
        "Explicit FRONT or texture-only video");
  front.parts.clear();
  Check(front.GetVideoLayer(1) == VideoLayer::kFull &&
            front.GetVideoLayer(0) == VideoLayer::kHidden,
        "Standalone video layer");
  Check(song.cast.at(2) == "ABC" && song.verses.at(1) == "one\ntwo",
        "Cast alias or lyric escape");
  Check(song.field_auth.at(1).at(2) == "cue" &&
            song.field_auth_frames.at(1).at(2) == -1,
        "Auth track");
  Check(song.charts.size() == 3 && song.charts[0].level == "3.5" &&
            song.Choose() == &song.charts[1],
        "Default difficulty");
  Check(!song.charts.back().exists && song.charts.back().label == "EX EXTREME",
        "Alternate difficulty");
  auto normal = song.ForChart(song.charts[0]);
  // 两条不同动作可在同一局部帧准备。补表改变舞台及长度后，不应抹去其他字段或填补空行。
  const auto& init = normal.osage_init;
  Check(rom.Find(3)->osage_init.empty() && init.size() == 5 &&
            init.begin()->first == 0 && !init.contains(1) && !init.contains(6),
        "Invalid osage_init indices or length");
  Check(init.at(0).motion == "FIRST" && init.at(0).frame == 0 &&
            init.at(0).stage == "STG_A" && init.at(2).motion == "SECOND" &&
            init.at(2).frame == 0 && init.at(2).stage == "STG_B",
        "Lost osage_init same-frame records or table precedence");
  Check(init.at(3).frame == -1 && init.at(3).stage.empty() &&
            init.at(4).frame == -1 && init.at(4).motion.empty() &&
            init.at(5).frame == -1,
        "Invalid osage_init frame became zero");
  // 难度表整体取代曲目表，低优先级的值为槽索引。切回公共表仍可取回第二项。
  Check(song.edit_effects.size() == 1 && song.edit_effects.at(0) == 71 &&
            song.edit_effect_low == std::set<int>{0} &&
            normal.edit_effects.size() == 2 &&
            normal.edit_effects.at(0) == 20 &&
            normal.edit_effects.at(1) == 18 &&
            normal.edit_effect_low == std::set<int>{1},
        "EDIT_EFFECT difficulty table leaked");
  const auto whole = rom.Prepare(song), single = rom.Prepare(normal);
  auto missing = [](const Bundle& bundle, std::string_view file) {
    return std::count(bundle.warnings.begin(), bundle.warnings.end(),
                      "Not found: " + std::string(file));
  };
  Check(
      missing(whole, "aet_gam_eff071.bin") == 1 &&
          missing(whole, "spr_gam_eff020.farc") == 1 &&
          missing(single, "aet_gam_eff071.bin") == 0 &&
          missing(single, "aet_gam_eff018.bin") == 1,
      "EDIT_EFFECT preflight checked the wrong difficulty or repeated a missing resource");
  auto unknown = song;
  unknown.edit_effects[8] = 84;
  auto invalid = rom.Prepare(unknown);
  Check(std::find(invalid.warnings.begin(), invalid.warnings.end(),
                  "Unknown edit_effect[8] = 84") != invalid.warnings.end(),
        "Unknown EDIT_EFFECT not diagnosed");
  unknown.mod_definition = true;
  unknown.edit_effects[9] = 1042;
  auto extended = rom.Prepare(unknown);
  Check(missing(extended, "aet_gam_eff084.bin") == 1 &&
            missing(extended, "spr_gam_eff1042.farc") == 1,
        "Mod EDIT_EFFECT extension was dropped or truncated");
  Check(song.fields.at(1) == "high" && normal.fields.at(1) == "low",
        "Field overrides leaked");
  // 专用表按长度整张选取。未声明长度的 NORMAL 键不能覆盖通用表。
  Check(song.field_length == 1 && song.field_data.size() == 1 &&
            !song.fields.contains(2) && song.stage_lighting.empty() &&
            !song.SpriteBackdrop(2) && normal.field_length == 2 &&
            normal.field_auth.at(1).at(2) == "other_cue" &&
            normal.field_auth_frames.at(1).at(2) == 17 &&
            normal.stage_lighting.at(1) == "low_light" &&
            normal.SpriteBackdrop(2),
        "Field length, source, or derived index leaked");
  Check(song.Motion(0, 1) == "default" && normal.Motion(0, 1) == "override" &&
            normal.Motion(1, 1) == "partner",
        "Actor motion override");
  Reject([&] { song.ForChart(song.charts.back()); }, "Missing chart accepted");
  Check(!rom.warnings.empty() && rom.stage_count == 0,
        "Invalid stage index accepted");
  Check(
      OggDuration(song.audio_path) == 0 && !rom.Prepare(song).warnings.empty(),
      "Invalid media accepted");
  for (auto name : {"../a", "rom//file", "rom/../a", "C:\\outside", "a:stream",
                    "con.txt", "./a", "x./y"})
    Reject([&] { rom.Local(name); }, "Unsafe relative path accepted");
  std::ofstream(dir / "patch_pv_db.txt")
      << "pv_023.song_file_name=rom/../outside.ogg\n";
  Reject([&] { Rom::Open(dir); }, "Path traversal accepted in PV table");
}

// 本机 Steam 主表与补表合并后应与原始 osage_init 索引一致。准备帧不等于所有动作边界。
void CheckOsageInit(const Rom& rom) {
  int songs = 0, rows = 0;
  for (const auto& song : rom.songs) {
    if (song.osage_init.empty())
      continue;
    ++songs;
    int expected = 0;
    for (const auto& [index, entry] : song.osage_init) {
      Check(index == expected++ && !entry.motion.empty() && entry.frame >= 0 &&
                !entry.stage.empty(),
            "Incomplete osage_init record");
      ++rows;
    }
  }
  std::cout << "osage_init songs " << songs << ", rows " << rows << '\n';
  Check(songs == 31 && rows == 316, "Unexpected Steam osage_init totals");
  const auto* song = rom.Find(219);
  Check(song && song->osage_init.size() == 47, "PV219 osage_init table");
  const auto& table = song->osage_init;
  Check(table.at(16).motion == "PV219_GIRL" && table.at(16).frame == 5528 &&
            table.at(16).stage == "STGPV219S09" && table.at(17).frame == 5570 &&
            table.at(17).stage == "STGPV219S09" && table.at(18).frame == 5622 &&
            table.at(18).stage == "STGPV219S04",
        "PV219 consecutive preparation keys");
  for (const auto& [index, entry] : table)
    Check(entry.frame != 2614 && entry.frame != 5602 && entry.frame != 6738,
          "Invented an osage_init record at a field or motion boundary");
}

// 原始七张难度表既有比通用表长的，也有更短的。逐谱核对直接键和派生索引。
void CheckFieldTables(const Rom& rom) {
  struct Fixture {
    int pv;
    std::string_view label;
    int length;
    std::string_view first_stage;
  };

  constexpr Fixture expected[] = {
      {401, "NORMAL", 11, "STGNS013"}, {402, "EASY", 4, "STGNS002"},
      {402, "NORMAL", 4, "STGNS002"},  {403, "NORMAL", 4, "STGNS032"},
      {404, "NORMAL", 6, "STGNS006"},  {405, "EASY", 3, "STGNS033"},
      {405, "NORMAL", 3, "STGNS033"}};
  std::size_t found = 0;
  for (const auto& song : rom.songs) {
    for (const auto& chart : song.charts) {
      if (chart.field_length < 0)
        continue;
      const auto* it = std::find_if(
          std::begin(expected), std::end(expected), [&](const Fixture& item) {
            return song.id == item.pv && chart.label == item.label;
          });
      Check(it != std::end(expected), "Unexpected difficulty field table");
      const auto selected = song.ForChart(chart);
      Check(selected.field_length == it->length &&
                selected.fields.at(1) == it->first_stage &&
                selected.field_data == chart.field_overrides,
            "Steam difficulty field table differs from declared fields");
      if (song.id == 405) {
        Check(!selected.field_data.at(1).contains("aet_front") &&
                  !selected.fields.contains(4) && song.field_length == 6 &&
                  song.field_data.at(1).at("aet_front") == "bg_grd_white",
              "PV405 inherited a common overlay or stale stage");
      }
      ++found;
    }
  }
  Check(found == std::size(expected), "Missing Steam difficulty field table");
  const auto* sprite = rom.Find(413);
  Check(sprite && !sprite->SpriteBackdrop(1) && sprite->SpriteBackdrop(2) &&
            !sprite->SpriteBackdrop(0) && !sprite->SpriteBackdrop(3),
        "PV413 stage and sprite-only background");
}

void Integration(const fs::path& path) {
  auto rom = Rom::Open(path);
  CheckOsageInit(rom);
  CheckFieldTables(rom);
  for (const auto& warning : rom.warnings)
    std::cerr << warning << '\n';
  Check(rom.warnings.empty() && rom.stage_count > 0, "Invalid ROM indices");
  int last = -1, charts = 0, missing = 0, three_d = 0, video = 0, animated = 0,
      files = 0, warnings = 0;
  for (const auto& song : rom.songs) {
    Check(song.id > last && rom.Find(song.id) == &song, "Invalid song order");
    last = song.id;
    Check(OggDuration(song.audio_path) > 0, "Invalid OGG duration");
    Check(song.Choose() != nullptr, "No available chart");
    if (!song.MusicOnly())
      ++three_d;
    else if (song.AnimationOnly())
      ++animated;
    else if (!song.movie_path.empty())
      ++video;
    for (const auto& chart : song.charts) {
      if (chart.exists)
        ++charts;
      else
        ++missing;
    }
    auto resources = rom.Prepare(song);
    Check(!resources.files.empty() &&
              resources.bytes_read <=
                  96 * resources.files.size() + 96 * resources.warnings.size(),
          "Invalid header scan");
    files += static_cast<int>(resources.files.size());
    warnings += static_cast<int>(resources.warnings.size());
  }
  std::cout << "Songs " << rom.songs.size() << ", 3D " << three_d << ", video "
            << video << ", animation " << animated << ", stages "
            << rom.stage_count << ", available charts " << charts
            << ", missing charts " << missing << ", file headers " << files
            << ", resource warnings " << warnings << '\n';
}
}  // namespace

// 不传参数运行独立测试，指定 ROM 时同时核对原始资源。
int main(int argc, char** argv) {
  try {
    MovieLists();
    RequiredBackdrops();
    LanguageFields();
    Unit();
    if (argc > 1)
      Integration(argv[1]);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
