#include "gameplay/progression.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <vector>

namespace {
namespace fs = std::filesystem;
using anydiva::PlayerRank;
using anydiva::RankChange;
using anydiva::RankGrade;
using anydiva::RankTable;

// Release 构建也必须执行检查，失败时保留具体档位或样例所在的行号。
void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 脱离 ROM 的单元测试只创建独立的 game_db.txt，退出时仅删除本次创建的文件。
struct Fixture {
  fs::path root;

  Fixture() {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    root =
        fs::temp_directory_path() / ("AnyDIVA-rank-" + std::to_string(stamp));
    Check(fs::create_directory(root), "Cannot create rank test directory");
  }

  ~Fixture() {
    std::error_code error;
    fs::remove(root / "game_db.txt", error);
    fs::remove(root, error);
  }

  // 每个异常表都从磁盘重新读取，避免前一张表的缓存影响缺键检查。
  RankTable Read(std::string_view contents) const {
    std::ofstream file(root / "game_db.txt", std::ios::binary);
    file << contents;
    file.close();
    Check(bool(file), "Cannot write rank fixture");
    return RankTable::Load(root);
  }
};

// 画廊按整数百分比截断，结算使用独立的 359 帧范围和档内浮点比例。
float GaugeFrame(const PlayerRank& rank) {
  if (rank.maxed)
    return 359.f;
  return 359.f * (rank.total - rank.lower) / (rank.upper - rank.lower);
}

// 从结算页起点每半个 AET 帧采样一次。仅检查边界、单调性和跨档特效，
// 原版没有证实的动画时长不作为测试条件。
void CheckGauge(const RankChange& change) {
  const auto& from = change.before;
  const auto& to = change.after;
  const int earned = to.total - from.total;
  const auto start = change.At(0);
  Check(change.Earned() == earned && start.total == from.total &&
            start.level == from.level && start.effect_frame < 0 &&
            std::abs(start.frame - GaugeFrame(from)) < .001f,
        "Wrong initial gauge");
  bool effect = false;
  bool filled = false;
  auto prior = start;
  for (int tick = 1; tick <= 1200; ++tick) {
    const auto current = change.At(tick / 120.);
    Check(
        current.total >= prior.total && current.total <= to.total &&
            current.level >= prior.level && current.level <= to.level &&
            current.frame >= 0 && current.frame <= 359 &&
            std::isfinite(current.effect_frame) && current.effect_frame <= 329,
        "Gauge outside result animation range at tick " + std::to_string(tick));
    if (current.level > prior.level)
      filled = current.total == from.upper && current.frame == 359.f;
    if (current.effect_frame >= 0) {
      Check(current.level == to.level &&
                current.effect_frame >= prior.effect_frame,
            "Rank-up effect timing");
      effect = true;
    }
    prior = current;
  }
  Check(effect == (to.level > from.level) && filled == effect,
        "Expected a full old band and effect only on level-up");
  Check(prior.complete && prior.level == to.level && prior.total == to.total &&
            prior.effect_frame < 0 &&
            std::abs(prior.frame - GaugeFrame(to)) < .001f,
        "Wrong final gauge");
  Check(change.At(0).total == from.total && change.At(-1).total == from.total &&
            change.At(std::numeric_limits<double>::quiet_NaN()).total ==
                from.total &&
            change.Earned() == earned,
        "Sampling changed the recorded award");
}

// 覆盖缺文件、旧平台字段、键号中断、非递增门槛和错误数值。
void Unit() {
  const Fixture fixture;
  const auto missing = RankTable::Load(fixture.root).At(0);
  Check(!missing.available && missing.Remaining() == 0,
        "Missing rank table treated as valid");
  for (const auto* data :
       {"", "rank_border.f_01=0\nrank_border.t_02=69\n",
        "rank_border.01=1\nrank_border.02=69\n",
        "rank_border.01=0\nrank_border.02=0\n",
        "rank_border.01=0\nrank_border.02=69\nrank_border.03=15\n",
        "rank_border.01=0\nrank_border.02=69\nrank_border.02=69\n",
        "rank_border.01=0\nrank_border.02=-42\n",
        "rank_border.01=0\nrank_border.02=69garbage\n",
        "rank_border.01=99999999999999999999999\n"}) {
    Check(!fixture.Read(data).At(100).available, "Invalid rank table accepted");
  }
  const auto table = fixture.Read(
      "\xef\xbb\xbfrank_border.02=69\r\nrank_border.01=0\r\nrank_border.03=143\r\n"
      "rank_border.05=310\r\nrank_border.f_04=224\r\nrank_point.easy.1=20\r\n"
      "rank_point.arcade.easy.standard=5\r\nrank_point.mix.easy.standard=10\r\n"
      "rank_point.arcade.normal.great=bad\r\nrank_point.arcade.normal.perfect=-5\r\n"
      "rank_point.arcade.normal.excellent=99999999999999999999999\r\n");
  Check(table.At(100).available && table.At(100).frame == 41 &&
            table.At(999).level == 3,
        "Legacy or non-contiguous border used");
  Check(table.Points(0, 2) == 5 && table.Points(0, 2, true) == 10 &&
            table.Points(1, 3) == 0 && table.Points(0, 5) == 0 &&
            table.Points(1, 4) == 0 && table.Points(1, 5) == 0,
        "Missing or malformed weight");
  Check(RankGrade("") == -1 && RankGrade("unknown") == -1 &&
            RankGrade("MISSxTAKE") == 0 && RankGrade("CHEAP") == 1 &&
            RankGrade("STANDARD") == 2 && RankGrade("GREAT") == 3 &&
            RankGrade("EXCELLENT") == 4 && RankGrade("PERFECT") == 5,
        "Invalid score grade mapping");
  CheckGauge({table.At(23), table.At(23)});
  CheckGauge({table.At(23), table.At(43)});
  CheckGauge({table.At(64), table.At(69)});
  CheckGauge({table.At(64), table.At(104)});
  Check(RankChange{table.At(100), table.At(80)}.Earned() == 0 &&
            RankChange{missing, table.At(80)}.Earned() == 0 &&
            RankChange{table.At(80), missing}.At(10).effect_frame < 0,
        "Invalid or negative experience awarded");
  const auto low = table.At(std::numeric_limits<int>::min());
  const auto high = table.At(std::numeric_limits<int>::max());
  Check(low.level == 1 && low.frame == 0 &&
            low.Remaining() == std::numeric_limits<int>::max() &&
            RankChange{low, high}.Earned() == std::numeric_limits<int>::max(),
        "Rank arithmetic overflow");
}

// 人为区分原谱、追加谱和 Mix 的金额。实际原包同值，单测仍需捕获误用同一张表。
void CheckVpConfig() {
  const Fixture fixture;
  Check(!RankTable::Load(fixture.root).Vp(0, -1, false),
        "Missing database yielded VP");
  const auto table = fixture.Read(
      "rank_border.01=1\n"
      "vocaloid_point.arcade.original.extreme.great=1000030\n"
      "vocaloid_point.arcade.extra.extreme.great=71\n"
      "vocaloid_point.arcade.original.easy.great=0\n"
      "vocaloid_point.arcade.original.easy.standard=31x\n"
      "vocaloid_point.arcade.original.easy.cheap=-4\n"
      "vocaloid_point.arcade.not_clear=11\n"
      "vocaloid_point.mix.original.easy.great=52\n"
      "vocaloid_point.mix.not_clear=8\n"
      "vocaloid_point.safety_coefficient=70\n");
  Check(!table.At(0).available && table.Vp(3, 3, false) == 1000030 &&
            table.Vp(3, 3, true) == 700020 && table.Vp(4, 3, false) == 71 &&
            table.Vp(4, 3, true) == 49,
        "Wrong VP edition or safety rounding");
  Check(table.Vp(0, 3, true, true) == 36 && table.Vp(0, -1, true, true) == 8 &&
            table.Vp(0, -1, true) == 11 && table.Vp(0, 3, true) == 11,
        "Wrong VP fallback or not-clear discount");
  Check(!table.Vp(0, 1, false) && !table.Vp(0, 2, true) &&
            !table.Vp(0, 5, false) && !table.Vp(4, 3, true, true) &&
            !table.Vp(5, -1, false) && !table.Vp(-1, 3, false) &&
            !table.Vp(0, 0, false) && !table.Vp(0, 6, true),
        "Unknown VP configuration yielded a reward");
  const auto missing = fixture.Read(
      "vocaloid_point.arcade.original.extreme.perfect=3000\n"
      "vocaloid_point.arcade.original.hard.perfect=0\n");
  Check(missing.Vp(3, 5, false) == 3000 && !missing.Vp(3, 5, true) &&
            !missing.Vp(4, 5, false) && !missing.Vp(2, 5, false),
        "Missing VP coefficient, extra or fallback key silently substituted");
  const auto overflow = fixture.Read(
      "vocaloid_point.arcade.original.easy.perfect=2147483647\n"
      "vocaloid_point.safety_coefficient=100\n");
  Check(!overflow.Vp(0, 5, true), "Out-of-range VP converted to int");
}

// 这些逆向表只含简单逗号分隔字段。包括行尾的空列都必须保留原位。
template <class Visitor>
void ReadCsv(const fs::path& path, int width, int count, Visitor visit) {
  std::ifstream input(path);
  std::string line;
  Check(bool(std::getline(input, line)), "Missing reference " + path.string());
  int seen = 0;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    std::istringstream stream(line + ',');
    std::vector<std::string> row(width);
    try {
      for (auto& field : row)
        Check(bool(std::getline(stream, field, ',')), "Short CSV row");
      Check(stream.peek() == std::char_traits<char>::eof(), "Extra CSV fields");
      visit(row);
    } catch (const std::runtime_error& error) {
      throw std::runtime_error(path.filename().string() + " line " +
                               std::to_string(seen + 2) + " " + error.what());
    }
    ++seen;
  }
  Check(seen == count, "Unexpected row count in " + path.string());
}

// 参考整数必须完整解析，不能误把空字段、溢出或带后缀的值当成零。
int Number(std::string_view text) {
  int value = 0;
  const auto* end = text.data() + text.size();
  const auto [pos, error] = std::from_chars(text.data(), end, value);
  Check(error == std::errc{} && pos == end, "Invalid reference integer");
  return value;
}

// 同名难度在 Arcade 和 Mix 表中有不同值。追加难度只对 Arcade 借用 EXTREME。
void CheckWeights(const RankTable& table, const fs::path& file) {
  std::set<std::tuple<bool, int, int>> seen;
  ReadCsv(file, 8, 28, [&](const auto& row) {
    const bool mix = row[0] == "mix";
    const int difficulty = Number(row[1]);
    const int grade = Number(row[3]);
    Check((mix || row[0] == "arcade") && difficulty >= 0 &&
              difficulty < (mix ? 3 : 4) && grade >= 2 && grade <= 5 &&
              seen.emplace(mix, difficulty, grade).second,
          "Duplicate or unknown rank weight");
    Check(table.Points(difficulty, grade, mix) == Number(row[5]),
          "Different rank weight");
  });
}

// 独立核对原包 48 个模式、难度、评价组合以及每项的普通与不切歌金额。
void CheckRewards(const RankTable& table, const fs::path& file) {
  const std::vector<std::string> difficulties{"easy", "normal", "hard",
                                              "extreme"};
  std::set<std::tuple<bool, int, int>> seen;
  ReadCsv(file, 10, 48, [&](const auto& row) {
    const bool mix = row[0] == "mix";
    const bool extra = row[1] == "extra";
    auto found = std::find(difficulties.begin(), difficulties.end(), row[2]);
    Check((mix || row[0] == "arcade") && (extra || row[1] == "original") &&
              found != difficulties.end() &&
              (!extra || (!mix && row[2] == "extreme")),
          "Invalid VP edition or mode");
    const int difficulty = extra ? 4 : int(found - difficulties.begin());
    const int grade = Number(row[3]);
    Check(seen.emplace(mix, difficulty, grade).second &&
              table.Vp(difficulty, grade, false, mix) == Number(row[5]) &&
              table.Vp(difficulty, grade, true, mix) == Number(row[6]),
          "Duplicate VP reward or wrong amount");
  });
}

// 逐级核对闭区间，并以独立的递增扫描覆盖所有整数点，包括负值和满级以后。
void CheckLevels(const RankTable& table, const fs::path& file) {
  std::vector<int> borders;
  ReadCsv(file, 6, 39, [&](const auto& row) {
    const int level = Number(row[0]);
    const int lower = Number(row[1]);
    const auto rank = table.At(lower);
    Check(level == int(borders.size()) + 1 && rank.level == level &&
              rank.lower == lower && rank.total == lower && rank.available,
          "Wrong rank threshold");
    if (level < 39) {
      Check(!rank.maxed && rank.upper == Number(row[2]) &&
                rank.Remaining() == Number(row[3]) &&
                table.At(Number(row[4])).level == level,
            "Wrong rank interval");
    } else {
      Check(rank.maxed && rank.upper == lower && rank.Remaining() == 0,
            "Missing maximum level");
    }
    borders.push_back(lower);
  });
  int index = 0;
  for (int total = -100; total <= 8000; ++total) {
    if (index < 38 && total >= borders[index + 1])
      ++index;
    const auto rank = table.At(total);
    const int lo = borders[index];
    const int hi = borders[std::min(index + 1, 38)];
    const int frame =
        hi == lo ? 100 : std::max(0, (total - lo) * 100 / (hi - lo));
    Check(rank.level == index + 1 && rank.total == total && rank.lower == lo &&
              rank.upper == hi && rank.maxed == (index == 38) &&
              rank.Remaining() == std::max(0, hi - total) &&
              rank.frame == frame,
          "Rank sweep at " + std::to_string(total));
  }
}

// 画廊输入允许等级与累计经验不符，必须使用调用方给出的等级和实际 AET 尾帧。
void Reference(const RankTable& table, const fs::path& root) {
  CheckRewards(table, root / "rewards.csv");
  CheckWeights(table, root / "level/points.csv");
  CheckLevels(table, root / "level/levels.csv");
  ReadCsv(root / "level/threshold-tests.csv", 7, 120, [&](const auto& row) {
    const auto rank = table.At(Number(row[0]));
    Check(rank.level == Number(row[1]) && rank.lower == Number(row[2]) &&
              rank.upper == Number(row[3]) &&
              rank.total - rank.lower == Number(row[4]) &&
              rank.Remaining() == Number(row[5]) &&
              rank.frame == Number(row[6]),
          "Rank boundary mismatch");
  });
  ReadCsv(root / "profile/gallery-examples.csv", 7, 14, [&](const auto& row) {
    const auto rank =
        table.AtLevel(Number(row[0]), Number(row[1]), Number(row[2]));
    Check(rank.lower == Number(row[3]) && rank.upper == Number(row[4]) &&
              rank.frame == Number(row[6]),
          "Gallery frame mismatch");
  });
  std::cout
      << "Checked 96 VP amounts, 28 weights, 39 levels, 8101 totals, 120 thresholds, "
         "14 gallery examples\n";
}

// ROM 测试不要求外部参考目录。满级后累计值继续增加，显示保持满条。
void Integration(const fs::path& root, const fs::path& reference) {
  const auto table = RankTable::Load(root);
  Check(table.At(0).available && table.At(68).level == 1 &&
            table.At(69).level == 2 && table.At(100).frame == 41 &&
            table.At(6744).level == 38 && table.At(6745).maxed,
        "Steam rank database not loaded");
  Check(table.Points(3, 5) == 50 && table.Points(2, 3, true) == 38,
        "Missing Arcade or Mix weights");
  Check(table.Vp(2, 3, false) == 1500 && table.Vp(2, 3, true) == 1050 &&
            table.Vp(4, 5, false) == 3000 && table.Vp(4, -1, true) == 10,
        "Missing VP database entries");
  for (int grade = 2; grade <= 5; ++grade) {
    Check(table.Points(4, grade) == table.Points(3, grade) &&
              table.Points(3, grade, true) == 0 &&
              table.Points(4, grade, true) == 0,
          "Invalid edition mapping");
  }
  for (bool mix : {false, true}) {
    for (int grade : {-1, 0, 1, 6, std::numeric_limits<int>::max()})
      Check(table.Points(0, grade, mix) == 0, "Invalid grade awarded points");
    for (int difficulty : {-1, 5, std::numeric_limits<int>::max()})
      Check(table.Points(difficulty, 5, mix) == 0, "Invalid difficulty");
  }
  const auto high = table.At(std::numeric_limits<int>::max());
  Check(high.maxed && high.level == 39 && high.frame == 100 &&
            high.total == std::numeric_limits<int>::max() &&
            high.Remaining() == 0,
        "Cumulative points clamped at maximum level");
  CheckGauge({table.At(6744), table.At(6794)});
  CheckGauge({table.At(6794), table.At(6814)});
  if (!reference.empty())
    Reference(table, reference);
}
}  // namespace

// 无参只测合成表，额外参数依次为 ROM 根目录和 divamegamix/progression。
int main(int argc, char** argv) try {
  Unit();
  CheckVpConfig();
  if (argc > 1)
    Integration(argv[1], argc > 2 ? argv[2] : "");
  std::cout << "Progression tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
