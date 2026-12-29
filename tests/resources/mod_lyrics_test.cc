#include "resources/mod_lyrics.h"

#include <chrono>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "resources/song_backdrop.h"

namespace {
namespace fs = std::filesystem;
using namespace anydiva;

void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 确认损坏或语义不完整的独立表不会发布前半段行。
void ParseFailures() {
  for (std::string_view input : {
           "lyrics=[{time=00:00:60,text='x'}]",
           "lyrics=[{time=24:00:00,text='x'}]",
           "lyrics=[{time=00:00:01.1234567890,text='x'}]",
           "lyrics=[{time=00:00:01,text=3}]",
           "lyrics=[{text='x',text='x'}]",
           "lyrics=[{text='x',time=00:00:01},{time=00:00:00,text=''}]",
           "lyrics=[{text='x',time=00:00:01}] trailing",
           "lyrics=[{text='\xff',time=00:00:01}]",
       }) {
    try {
      mod_lyrics::Parse(input);
    } catch (const std::runtime_error&) {
      continue;
    }
    throw std::runtime_error("invalid lyric table accepted");
  }
}

// 临时目录只含合成资源，实盘模式不复用写接口。
struct Fixture {
  fs::path dir =
      fs::temp_directory_path() /
      ("anydiva-lyrics-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));

  Fixture() { Require(fs::create_directory(dir), "fixture already exists"); }

  ~Fixture() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }

  void Put(const fs::path& name, std::string_view text) const {
    auto path = dir / name;
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    Require(bool(out << text), "cannot write fixture");
  }
};

// 无舞台且没有背景动画时，场次的背景图是必要资源。只查索引，不在启动时解码。
void Backdrops(const Rom& rom) {
  Song song;
  song.field_data[1] = {{"spr_set_back", "SPR_EDIT_X"}};
  song.field_data[2] = {{"spr_set_back", "SPR_EDIT_Y"}};
  song.field_data[3] = {{"spr_set_back", "SPR_EDIT_Z"}};
  Require(
      !MissingSongBackdrop(rom, song, 1) && !MissingSongBackdrop(rom, song, 2),
      "loose or packed backdrop excluded");
  Require(MissingSongBackdrop(rom, song, 3), "missing backdrop accepted");
  song.fields[3] = "TEST";
  Require(!MissingSongBackdrop(rom, song, 3), "3D stage hidden");
  song.fields.clear();
  song.field_data[3]["aet_back"] = "animation";
  Require(!MissingSongBackdrop(rom, song, 3), "animated background hidden");
  Require(
      !MissingSongBackdrop(rom, song, 0) && !MissingSongBackdrop(rom, song, 4),
      "undeclared background rejected");
}

// 采用非连续歌词键、重复时间、显式清屏、未启用模组和更高层错误文本。
void Mounted() {
  Fixture tmp;
  tmp.Put("rom/pv_db.txt", "placeholder");
  tmp.Put("rom/2d/spr_edit_x.bin", "x");
  tmp.Put("rom/2d/spr_edit_y.farc", "y");
  tmp.Put("config.toml", "mods='mods'\npriority=['off','high','low']");
  tmp.Put("mods/off/config.toml", "enabled=false\ninclude=['.']");
  tmp.Put("mods/high/config.toml", "include=['.']");
  tmp.Put("mods/low/config.toml", "include=['.']");
  tmp.Put("mods/off/lyrics_eden/17.toml", "lyrics=[]");
  tmp.Put("mods/high/lyrics_eden/17_jp.toml",
          "lyrics=[{time=00:00:00,text='A'},{time=00:00:01,text='wrong'}]");
  tmp.Put("mods/high/lyrics_eden/17_en2.toml", "lyrics=[invalid]");
  tmp.Put("mods/low/lyrics_eden/17.toml",
          "\xef\xbb\xbf# fixture\r\nlyrics=[\n"
          "{time=00:00:00,text=''},\n"
          "{time=00:00:03.250,text='A'},\n"
          "{time=00:00:04,text=''},\n"
          "{text=\"\\u0042\\nC\",time=00:00:04},\n"
          "{time=00:00:05.000000001,text=''},\n]\n");
  Rom rom;
  AssetOptions opts;
  rom.mount = MountAssets(tmp.dir, opts);
  rom.root = rom.mount->Root();
  Backdrops(rom);
  Song song;
  song.id = 17;
  song.mod_definition = true;
  song.verses = {{3, "A"}, {9, "B\nC"}};
  Require(mod_lyrics::Candidates(rom.root, song.id).size() == 3,
          "disabled mod discovered");
  ChartTimeline tl;
  tl.music_start = 2.5;
  tl.end_time = 5;
  Require(ApplyModLyrics(rom, song, tl), "valid table skipped");
  Require(tl.lyrics.size() == 5 && tl.lyrics[0].time == -2.5 &&
              tl.lyrics[1].id == 3 &&
              std::abs(tl.lyrics[1].time - .75) < 1.e-12 &&
              tl.lyrics[3].id == 9 &&
              std::abs(tl.lyrics.back().time - 2.500000001) < 1.e-12,
          "invalid source origin or lyric identity");
  LyricClock clock;
  for (auto mode : {1, 3}) {
    clock.Reset();
    clock.Advance(tl.lyrics, .8, mode);
    Require(clock.Key() == 3, "first caption missing");
    clock.Advance(tl.lyrics, 1.5, mode);
    Require(clock.Key() == 9, "simultaneous clear won over later caption");
    clock.Advance(tl.lyrics, 3., mode);
    Require(clock.Key() < 0, "caption not cleared");
    clock.Advance(tl.lyrics, 0., mode);
    Require(clock.Key() < 0, "rewind left stale caption");
  }
  Require(!ApplyModLyrics(rom, song, tl), "existing track overwritten");
  tl.lyrics.clear();
  for (int op : {24, 34}) {
    tl.script.commands = {{0, 0, 2, op}};
    Require(!ApplyModLyrics(rom, song, tl), "other branch muted intentionally");
  }
  tl.script.commands.clear();
  tl.end_time = 1;
  Require(!ApplyModLyrics(rom, song, tl), "out-of-range timing accepted");
  tl.end_time = 5;
  song.mod_definition = false;
  Require(!ApplyModLyrics(rom, song, tl), "official chart altered");
  song.mod_definition = true;
  song.verses[9] = "other";
  Require(!ApplyModLyrics(rom, song, tl) && tl.lyrics.empty(),
          "partial match accepted");
  opts.mods = false;
  auto clean = MountAssets(tmp.dir, opts);
  Require(mod_lyrics::Candidates(clean->Root(), song.id).empty(),
          "disabled mount used");
}

// 可选实盘验证只输出曲号、难度和计数。原生指令优先，所有正键必须属于当前语言。
void Installed(const fs::path& game, int pv) {
  for (const std::string lang : {"base", "en"}) {
    AssetOptions options;
    options.language = lang;
    auto rom = Rom::Open(game, options);
    int native = 0, added = 0, empty = 0;
    for (const auto& song : rom.songs) {
      if (!song.mod_definition || (pv && pv != song.id))
        continue;
      for (const auto& chart : song.charts) {
        if (!chart.exists)
          continue;
        auto tl = ChartTimeline::Load(chart.path, 1, song.edit);
        const auto before = tl.lyrics.size();
        const bool used = ApplyModLyrics(rom, song, tl);
        if (before) {
          Require(!used && tl.lyrics.size() == before,
                  "original lyrics overwritten");
          ++native;
        } else if (used) {
          ++added;
          std::size_t active = 0;
          double first = -1;
          for (const auto& cue : tl.lyrics)
            if (cue.id >= 0) {
              if (!active)
                first = cue.time;
              ++active;
              Require(song.verses.contains(cue.id), "invalid lyric slot");
            }
          Require(active == song.verses.size(), "unexpected text count");
          std::cout << lang << " pv=" << song.id << " chart=" << chart.label
                    << " events=" << tl.lyrics.size() << " lines=" << active
                    << " first=" << first << '\n';
        } else
          ++empty;
      }
    }
    Require(native + added + empty > 0, "no mod charts");
    std::cout << lang << " native=" << native << " added=" << added
              << " no_lyrics=" << empty << '\n';
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    ParseFailures();
    Mounted();
    if (argc > 1)
      Installed(argv[1], argc > 2 ? std::stoi(argv[2]) : 0);
    std::cout << "mod lyric and backdrop checks passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "mod lyric test failed " << e.what() << '\n';
    return 1;
  }
}
