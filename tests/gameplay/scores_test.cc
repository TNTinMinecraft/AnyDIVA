#include "gameplay/scores.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

#include "gameplay/rhythm.h"
#include "resources/rom.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace anydiva;

void Require(bool ok, const std::string& reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

struct Scratch {
  fs::path dir;

  Scratch()
      : dir(fs::temp_directory_path() /
            ("AnyDIVA-scores-" + std::to_string(std::chrono::steady_clock::now()
                                                    .time_since_epoch()
                                                    .count()))) {
    Require(fs::create_directory(dir), "Cannot create test directory");
  }

  ~Scratch() {
    std::error_code error;
    fs::remove_all(dir, error);
  }
};

std::string Contents(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

void CheckGallery(const fs::path& dir) {
  // 24B97D uses single-precision multiplication and truncation, while
  // the legacy JSON and GalleryMenu.ListScores retain the unrounded value.
  auto packed = [](double percent) {
    return Best{1, percent, "OK"}.PackedAccuracy();
  };
  Require(packed(85.999) == 8599 && packed(85.9999999) == 8600 &&
              packed(102.25) == 10225 && packed(0) == 0,
          "Result percentage conversion");
  Require(
      packed(-1) == 0 && packed(std::numeric_limits<double>::max()) == 99999,
      "Out-of-range result display");

  auto path = dir / "gallery.json";
  std::ofstream(path) << R"({"PV043-1":{"Score":0,"Accuracy":0,"Grade":""}})";
  Scores table(path);
  Require(table.error.empty() && !table.Get(43, 1),
          "Empty grade treated as a played chart");
  Require(table.Save(43, 2, {1, 60, "STANDARD"}) &&
              table.Save(43, 3, {900, 85.998, "GREAT"}) &&
              table.Save(43, 4, {800, 85.999, "GREAT"}) &&
              table.Save(43, 5, {500, 102.25, "PERFECT"}) &&
              table.Save(1, 0, {900, 85.999, "GREAT"}) &&
              table.Save(2, 0, {900, 85.999, "GREAT"}),
          "Independent scores for each chart");
  for (int id : {700, 701, 999})
    Require(table.Save(id, 0, {1000, 100, "PERFECT"}), "Fixture");

  std::vector<Song> songs(5);
  auto add = [](Song& s, int pv, const char* label, bool exists = true) {
    s.id = pv;
    s.title = "PV" + std::to_string(pv);
    auto& c = s.charts.emplace_back();
    c.label = label;
    c.exists = exists;
  };
  for (auto level : {"EX EXTREME", "HARD", "EASY", "NORMAL", "EXTREME", "HARD"})
    add(songs[0], 43, level);
  add(songs[0], 43, "ENCORE", false);
  add(songs[1], 700, "EASY");
  add(songs[2], 2, "EASY");
  add(songs[3], 1, "EASY");
  add(songs[4], 701, "EASY");
  songs[1].tutorial = songs[4].tutorial = true;
  // 无教学标记时，即使编号与原始教程相同，普通谱仍然进入成绩表。
  auto ordinary = songs[1];
  ordinary.tutorial = false;
  Require(table.List({ordinary}, ScoreView::kAll).size() == 1,
          "PV number mistaken for tutorial");

  Scores loaded(path);
  auto all = loaded.List(songs, ScoreView::kAll);
  Require(all.size() == 7 && all[0].best.grade.empty() &&
              all[1].best.grade.empty() && all[2].level == 2 &&
              all[2].best.score == 1 && all[2].title == "PV43" &&
              all[3].level == 3 && all[3].best.score == 900 &&
              all[4].level == 4 && all[4].best.score == 800 &&
              std::string(all[4].difficulty) == "EX EXTREME",
          "Missing or duplicated difficulties");
  auto played = loaded.List(songs, ScoreView::kPlayed);
  Require(played.size() == 5 && played[0].level == 2 && played[3].pv == 2 &&
              played[4].pv == 1,
          "Played filter, missing charts or tutorial exclusion");
  auto score = loaded.List(songs, ScoreView::kByScore);
  Require(score.size() == 5 && score[0].pv == 2 && score[1].pv == 1 &&
              score[2].level == 3 && score[3].level == 4 && score[4].level == 2,
          "Score ties must sort by raw achievement then song order");
  auto rate = loaded.List(songs, ScoreView::kByAccuracy);
  Require(rate.size() == 5 && rate[0].pv == 2 && rate[1].pv == 1 &&
              rate[2].level == 4 && rate[3].level == 3 && rate[4].level == 2,
          "Achievement ties must sort by score then song order");
  Require(
      loaded.Save(43, 2, {900, 102.25, "PERFECT"}) && all[2].best.score == 1 &&
          loaded.List(songs, ScoreView::kByAccuracy).front().best.accuracy ==
              102.25,
      "Score replacement invalidated gallery snapshot or capped achievement");
}

void CheckPaths(const fs::path& dir) {
  const Best first{150, 60, "STANDARD"};
  Scores empty_path(fs::path{});
  Require(!empty_path.error.empty() && !empty_path.Save(1, 0, first),
          "Empty score path");
  Scores directory(dir);
  Require(!directory.error.empty() && !directory.Save(1, 0, first) &&
              fs::is_directory(dir),
          "Directory accepted as score file");
  auto path = dir / u8"新目录" / u8"子目录" / "scores.json";
  Scores nested(path);
  Require(nested.error.empty() && !fs::exists(path.parent_path()) &&
              nested.Save(1, 0, first) && Scores(path).Get(1, 0),
          "Nested Unicode path");
  auto occupied = dir / "parent-file";
  std::ofstream(occupied) << "occupied";
  Scores child(occupied / "scores.json");
  Require(!child.Save(1, 0, first) && !child.error.empty() &&
              Contents(occupied) == "occupied",
          "Parent file clobbered");
  auto before = Contents(path);
  Require(!nested.Save(1, 1, {500, 1, ""}) && !nested.error.empty() &&
              !nested.Save(1, -1, first) && !nested.Save(1, 6, first) &&
              !nested.Save(1, 1, {500, -1, "GREAT"}) &&
              Contents(path) == before,
          "Invalid score changed existing records");
#ifdef _WIN32
  // Permit reading the old file but prevent replacing it after a successful
  // write to the temporary file. Releasing the handle should allow retry.
  auto lock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  Require(lock != INVALID_HANDLE_VALUE, "Cannot lock temporary score fixture");
  const bool saved = nested.Save(1, 1, first);
  CloseHandle(lock);
  auto sidecar = path;
  sidecar += ".tmp";
  Require(!saved && !nested.error.empty() && !nested.Get(1, 1) &&
              !fs::exists(sidecar) && Contents(path) == before,
          "Failed replacement leaked partial scores or a sidecar");
  Require(nested.Save(1, 1, first) && nested.error.empty(),
          "Retry after failed replacement");
#endif
}

/// 在私有目录内模拟一张本体谱、两张高难谱和教程。复用正式回放产生 PERFECT，
/// 其余评级只改变用来比较的成绩，避免依赖录音设备、键盘时序或玩家存档。
void CheckProgression(const fs::path& dir) {
  Rom rom;
  rom.root = dir;
  std::ofstream(dir / "game_db.txt")
      << "rank_border.01=0\nrank_border.02=69\nrank_border.03=143\n"
         "rank_point.arcade.easy.standard=5\nrank_point.arcade.easy.perfect=20\n"
         "rank_point.arcade.hard.great=30\nrank_point.arcade.extreme.perfect=50\n"
         "vocaloid_point.arcade.original.hard.great=1500\n"
         "vocaloid_point.arcade.not_clear=10\n"
         "vocaloid_point.safety_coefficient=70\n";
  for (int id : {1, 2}) {
    auto& song = rom.songs.emplace_back();
    song.id = id;
    song.tutorial = id == 2;
    for (auto label : {"EASY", "HARD", "EXTREME", "EX EXTREME"}) {
      auto& chart = song.charts.emplace_back();
      chart.label = label;
      chart.exists = true;
    }
  }
  RhythmChart chart;
  chart.targets = 1;
  chart.groups.emplace_back().notes.push_back({0, 0});
  auto perfect = RhythmGame::Replay(chart, 0);
  Require(perfect.Grade() == "PERFECT" && perfect.Cleared(), "Fixture replay");
  auto standard = perfect;
  standard.counts.fill(0);
  standard.score = 600;
  standard.reference_score = 1000;
  auto great = RhythmGame::Replay(chart, 2);
  great.counts.fill(0);
  great.score = 810;
  great.reference_score = 1000;
  Require(standard.Grade() == "STANDARD" && great.Grade() == "GREAT",
          "Fixture grades");

  const auto file = dir / "rank.json";
  Scores scores(file, rom);
  Require(
      scores.Rank().available && scores.Rank().total == 0 && !fs::exists(file),
      "New profile created a file");
  // 通关奖励、未通关回退、缺失配置和不切歌折扣都走同一个 ROM 表。
  Require(scores.VpAward(2, great) == 1500 && !scores.VpAward(0, perfect),
          "VP reward and absent grade");
  auto insured = great;
  insured.no_fail = true;
  Require(scores.VpAward(2, insured) == 1050, "Insured VP");
  insured.life = 0;
  Require(scores.VpAward(2, insured) == 10, "Not-clear reward");
  insured.practice = true;
  Require(!scores.VpAward(2, insured), "Practice cannot earn VP");
  auto first = scores.Submit(1, 0, standard, 0);
  Require(first.new_score && first.rank.Earned() == 5, "First clear");
  const auto legacy = Contents(file);
  Scores other(file, rom);
  Require(other.Rank().total == 5 && Contents(file) == legacy &&
              legacy.find("GradeFlags") == std::string::npos,
          "Legacy load");
  Require(!scores.Submit(1, 0, standard, 0).rank.Earned() &&
              Contents(file) == legacy,
          "Repeated grade changed profile");
  auto higher = scores.Submit(1, 0, perfect, 0);
  Require(!higher.new_score && higher.rank.Earned() == 15 &&
              scores.Get(1, 0)->score == 600 &&
              scores.Get(1, 0)->grade_flags == 36 &&
              scores.Get(1, 0)->accuracy >= 100,
          "Lower raw score promotion");
  auto second = other.Submit(1, 2, great, 0);
  Require(second.rank.before.total == 20 && second.rank.Earned() == 30 &&
              other.Rank().total == 50,
          "Stale profile counted another play");

  // 已完成但不合资格的局不允许补登记历史，同时不能更改最高分。
  const auto before = Contents(file);
  for (int mode = 0; mode < 8; ++mode) {
    auto skipped = perfect;
    skipped.practice = mode == 0;
    skipped.no_fail = mode == 1;
    skipped.failed = mode == 2;
    skipped.finished = mode != 3;
    if (mode == 4)
      skipped.chart.groups.clear();
    auto result = other.Submit(mode == 5 ? 2 : 1, mode == 6 ? 1 : 3, skipped,
                               mode == 7 ? 1 : 0);
    Require(!result.new_score && !result.rank.Earned() &&
                other.Rank().total == 50 && Contents(file) == before,
            "Ineligible play changed profile");
  }
  const auto lock = dir / "rank.json.tmp";
  std::ofstream(lock) << "busy";
  auto blocked = other.Submit(1, 3, perfect, 0);
  Require(!blocked.new_score && !blocked.rank.Earned() &&
              !other.error.empty() && other.Rank().total == 50 &&
              Contents(file) == before && Contents(lock) == "busy",
          "Award before successful commit");
  fs::remove(lock);
  auto up = other.Submit(1, 3, perfect, 0);
  Require(up.new_score && up.rank.Earned() == 50 && up.rank.after.level == 2 &&
              up.rank.after.frame == 41 && up.rank.after.Remaining() == 43 &&
              other.error.empty(),
          "Level transition");
  auto max = scores.Submit(1, 4, perfect, 0);
  Require(max.rank.Earned() == 50 && max.rank.after.maxed &&
              max.rank.after.total == 150 && max.rank.after.frame == 100,
          "Extra edition must be independent");
  Require(scores.Save(1, 0, {700, 60, "STANDARD", 255}) &&
              scores.Get(1, 0)->grade_flags == 36 && scores.Rank().total == 150,
          "Legacy write erased history");
  Scores reload(file, rom);
  Require(reload.Rank().total == 150 && reload.Get(1, 0)->grade_flags == 36,
          "History did not survive reload");

  const auto invalid =
      R"({"PV001-0":{"Score":500,"Grade":"STANDARD","Accuracy":70,"GradeFlags":12}})";
  std::ofstream(file) << invalid;
  Scores bad(file, rom);
  Require(!bad.Rank().available &&
              !bad.Submit(1, 0, perfect, 0).rank.Earned() &&
              !bad.error.empty() && Contents(file) == invalid,
          "Invalid grade history overwritten");
  fs::remove(dir / "game_db.txt");
  Scores no_table(dir / "no-table.json", rom);
  auto unranked = no_table.Submit(1, 0, perfect, 0);
  Require(!no_table.Rank().available && unranked.new_score &&
              !unranked.rank.Earned(),
          "Missing table disabled scores");
}

void Run() {
  Scratch temp;
  CheckProgression(temp.dir);
  CheckGallery(temp.dir);
  CheckPaths(temp.dir);
  fs::path path = temp.dir / u8"成绩.json";
  Scores empty(path);
  Require(empty.error.empty() && !empty.Get(1, 0) && !fs::exists(path),
          "Missing file handling");
  Require(!empty.Save(1, 0, {0, 0, "MISSxTAKE"}) && !fs::exists(path),
          "Saved zero score");
  Require(empty.Save(1, 0, {123, 12.5, "STANDARD"}),
          "First save failed: " + empty.error);
  auto first = Contents(path);
  Require(first ==
              R"({"PV001-0":{"Score":123,"Accuracy":12.5,"Grade":"STANDARD"}})",
          "Legacy format");
  Require(!empty.Save(1, 0, {123, 100, "PERFECT"}) && empty.error.empty(),
          "Saved tied score");
  Require(!empty.Save(1, 0, {100, 100, "PERFECT"}) && Contents(path) == first,
          "Overwrote high score");

  std::ofstream(path, std::ios::binary) << "\xef\xbb\xbf" << R"(
    {
        "PV001-0": { "Grade":"GREAT", "Accuracy":8.5e1, "Score":54321 },
        "PV832-4": { "Score":123, "Grade":"\u5b8c\u7f8e \ud834\udd1e", "Accuracy":100.5 }
    })";
  Scores loaded(path);
  Require(loaded.error.empty(), loaded.error);
  Require(loaded.Get(1, 0) && loaded.Get(1, 0)->accuracy == 85,
          "Failed to parse reordered fields");
  Require(loaded.Get(832, 4) && loaded.Get(832, 4)->grade == "完美 𝄞",
          "Unicode grade");
  const double accuracy = std::nextafter(102.25, 103.0);
  Best next{200000, accuracy, "Test\n\"\\\t"};
  Require(loaded.Save(1, 0, next), "High score replacement");
  Require(empty.Save(23, 2, {5, 6.7, "OK"}), "Stale instance commit");
  Scores roundtrip(path);
  auto best = roundtrip.Get(1, 0);
  Require(best && best->score == next.score && best->accuracy == accuracy &&
              best->grade == next.grade,
          "Precision, quoting or stale writer changed existing data");
  Require(roundtrip.Get(832, 4) && roundtrip.Get(23, 2),
          "Lost unrelated records");
  Require(!roundtrip.Save(
              2, 0, {500, std::numeric_limits<double>::infinity(), "BAD"}) &&
              !roundtrip.error.empty(),
          "Stored non-finite accuracy");

  auto before = Contents(path);
  auto sidecar = path;
  sidecar += ".tmp";
  std::ofstream(sidecar) << "other writer";
  Require(!roundtrip.Save(1, 0, {999999, 100, "PERFECT"}) &&
              !roundtrip.error.empty(),
          "Reused another writer's temporary file");
  Require(roundtrip.Get(1, 0)->score == next.score &&
              Contents(path) == before && Contents(sidecar) == "other writer",
          "Failed write changed previous scores");
  Require(!roundtrip.Save(1, 0, next) && roundtrip.error.empty() &&
              !empty.Save(1, 0, {1, 90, "GREAT"}) && empty.error.empty() &&
              Contents(sidecar) == "other writer" && Contents(path) == before,
          "Tied or lower score required write access");
  fs::remove(sidecar);
  Require(roundtrip.Save(1, 0, {999999, 100, "PERFECT"}) &&
              roundtrip.error.empty() &&
              !empty.Save(1, 0, {999998, 101, "PERFECT"}) &&
              empty.error.empty() && empty.Get(1, 0)->score == 999999,
          "Recover from blocked writer and refresh stale scores");

  for (auto corrupt :
       {"", "{", "[]", R"({"PV001-1":{}})", R"({"k":{"Score":1,"Score":2}})",
        R"({"k":{"Score":1,"Accuracy":1.,"Grade":"GREAT"}})",
        R"({"k":{"Score":1,"Accuracy":1,"Grade":"\udfff"}})",
        R"({"k":{"Score":1,"Accuracy":1,"Grade":"ok","Unknown":42}})",
        "{}trailing"}) {
    std::ofstream(path, std::ios::binary) << corrupt;
    Scores bad(path);
    Require(!bad.error.empty() && !bad.Save(1, 1, next),
            "Malformed file not protected");
    Require(!roundtrip.Save(1, 1, next) && Contents(path) == corrupt &&
                !fs::exists(sidecar),
            "Overwrote externally modified file");
  }
}
}  // namespace

int main() try {
  Run();
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
