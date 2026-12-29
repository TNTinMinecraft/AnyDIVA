#include "gameplay/progression.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <system_error>

#include "resources/asset_io.h"

namespace anydiva {
namespace {

constexpr std::array<std::string_view, 4> kDifficulties{"easy", "normal",
                                                        "hard", "extreme"};
constexpr std::array<std::string_view, 6> kGrades{
    "misstake", "cheap", "standard", "great", "excellent", "perfect"};

/// 数据库键是 ASCII。仅去掉表格两端的空白，保留数字内部的非法字符供校验。
std::string_view Trim(std::string_view s) {
  constexpr std::string_view kSpace = " \t\r";
  auto start = s.find_first_not_of(kSpace);
  if (start == s.npos)
    return {};
  return s.substr(start, s.find_last_not_of(kSpace) + 1 - start);
}

/// 点数与门槛必须是完整非负十进制整数，溢出时不接受截断前缀。
int Value(std::string_view s) {
  if (s.empty())
    return -1;
  int result = 0;
  auto end = s.data() + s.size();
  auto parsed = std::from_chars(s.data(), end, result);
  return parsed.ec == std::errc{} && parsed.ptr == end && result >= 0 ? result
                                                                      : -1;
}

/// 只识别 mode.difficulty.grade 的活动表。旧平台键和未知扩展都不参与结算。
template <class Rows>
void ReadPoints(Rows& rows, std::string_view key, int value) {
  const auto dot = key.find('.');
  if (dot == key.npos || value < 0)
    return;
  for (std::size_t d = 0; d < rows.size(); ++d) {
    if (key.substr(0, dot) != kDifficulties[d])
      continue;
    for (std::size_t g = 0; g < kGrades.size(); ++g)
      if (key.substr(dot + 1) == kGrades[g])
        rows[d][g] = value;
    return;
  }
}

/// 648D85 使用单精度区间比例。没有下一档时始终停在末帧。
float ResultFrame(const PlayerRank& rank, float points) {
  if (rank.upper <= rank.lower)
    return 359.f;
  return std::clamp((points - rank.lower) / (rank.upper - rank.lower), 0.f,
                    1.f) *
         359.f;
}
}  // namespace

int RankGrade(std::string_view grade) {
  constexpr std::array<std::string_view, 6> kNames{
      "MISSxTAKE", "CHEAP", "STANDARD", "GREAT", "EXCELLENT", "PERFECT"};
  for (int i = 0; i < int(kNames.size()); ++i)
    if (grade == kNames[i])
      return i;
  return -1;
}

RankTable RankTable::Load(const std::filesystem::path& rom_root) {
  namespace fs = std::filesystem;
  RankTable table;
  const auto file = rom_root / "game_db.txt";
  std::error_code ec;
  if (!AssetIsFile(file, ec) || ec || AssetSize(file, ec) > 64 * 1024 * 1024 ||
      ec)
    return {};
  AssetInput input(file, std::ios::binary);
  if (!input)
    return {};
  // 1E59E4 以两位编号查询。先收集再连续遍历，源文件重新排序不会改变等级。
  std::array<int, 100> levels;
  levels.fill(-1);
  bool valid_levels = true;
  std::string line;
  while (std::getline(input, line)) {
    std::string_view s = line;
    if (s.starts_with("\xef\xbb\xbf"))
      s.remove_prefix(3);
    const auto eq = s.find('=');
    if (eq == s.npos)
      continue;
    auto key = Trim(s.substr(0, eq));
    if (key.starts_with("vocaloid_point.")) {
      key.remove_prefix(std::string_view("vocaloid_point.").size());
      table.ReadVp(key, Value(Trim(s.substr(eq + 1))));
      continue;
    }
    if (!key.starts_with("rank_"))
      continue;
    const int value = Value(Trim(s.substr(eq + 1)));
    if (key.starts_with("rank_border.")) {
      key.remove_prefix(std::string_view("rank_border.").size());
      if (key.size() != 2)
        continue;
      const int i = Value(key);
      if (i <= 0)
        continue;
      if (levels[i] != -1 || value < 0)
        valid_levels = false;
      levels[i] = value;
    } else if (key.starts_with("rank_point.arcade.")) {
      ReadPoints(table.arcade_,
                 key.substr(std::string_view("rank_point.arcade.").size()),
                 value);
    } else if (key.starts_with("rank_point.mix.")) {
      ReadPoints(table.mix_,
                 key.substr(std::string_view("rank_point.mix.").size()), value);
    }
  }
  if (input.bad())
    return {};
  for (std::size_t i = 1; i < levels.size() && levels[i] >= 0; ++i) {
    if (levels[i] <= levels[i - 1])
      valid_levels = false;
    table.borders_.push_back(levels[i]);
  }
  // 经验和消费货币使用两套互不依赖的表，门槛损坏时仍可读取有效 VP。
  if (!valid_levels || levels[1] != 0) {
    table.borders_.clear();
    table.arcade_ = {};
    table.mix_ = {};
  }
  return table;
}

// 1E5D80 为两种模式分别读取原谱和追加谱。not_clear 只跟随模式。
void RankTable::ReadVp(std::string_view key, int value) {
  if (value < 0)
    return;
  if (key == "safety_coefficient") {
    safety_percent_ = value;
    return;
  }
  const auto dot = key.find('.');
  if (dot == key.npos)
    return;
  const auto mode = key.substr(0, dot);
  if (mode != "arcade" && mode != "mix")
    return;
  auto& table = mode == "arcade" ? arcade_vp_ : mix_vp_;
  key.remove_prefix(dot + 1);
  if (key == "not_clear")
    table.not_clear = value;
  else if (key.starts_with("original."))
    ReadPoints(table.original, key.substr(std::string_view("original.").size()),
               value);
  else if (key.starts_with("extra."))
    ReadPoints(table.extra, key.substr(std::string_view("extra.").size()),
               value);
}

// 652970 对明确的零金额回查一次未通关项。其余正常通关奖励才应用不切歌系数。
std::optional<int> RankTable::Vp(int difficulty, int reward_grade, bool insured,
                                 bool mix) const {
  if (difficulty < 0 || difficulty > (mix ? 2 : 4))
    return std::nullopt;
  const auto& table = mix ? mix_vp_ : arcade_vp_;
  if (reward_grade == -1)
    return table.not_clear;
  if (reward_grade < 1 || reward_grade >= int(kGrades.size()))
    return std::nullopt;
  const auto& grades =
      difficulty == 4 ? table.extra[3] : table.original[difficulty];
  const auto amount = grades[reward_grade];
  if (amount == 0)
    return table.not_clear;
  if (!insured || !amount)
    return amount;
  if (!safety_percent_)
    return std::nullopt;
  // 652950 / 6529FD 先用单精度乘整数百分数，再乘 0.01f，最后向零截断。
  const float product = static_cast<float>(*safety_percent_) * *amount;
  const float adjusted = product * .01f;
  if (static_cast<double>(adjusted) > std::numeric_limits<int>::max())
    return std::nullopt;
  return static_cast<int>(adjusted);
}

int RankTable::Points(int difficulty, int grade, bool mix) const {
  if (difficulty < 0 || grade < 0 || grade >= int(kGrades.size()))
    return 0;
  if (mix)
    return difficulty < int(mix_.size()) ? mix_[difficulty][grade] : 0;
  // 追加版在存档中独立，原包只有基础难度 3 的评价行，故共用这一行权重。
  if (difficulty == 4)
    difficulty = 3;
  return difficulty < int(arcade_.size()) ? arcade_[difficulty][grade] : 0;
}

PlayerRank RankTable::At(int total) const {
  // 6456F0 对门槛使用 <=。upper_bound 恰好返回已达到的门槛数。
  const auto next = std::upper_bound(borders_.begin(), borders_.end(), total);
  return AtLevel(std::max(1, int(next - borders_.begin())), total);
}

PlayerRank RankTable::AtLevel(int level, int total, int last_frame) const {
  if (borders_.empty())
    return {};
  PlayerRank rank;
  rank.available = true;
  rank.level = level;
  rank.total = total;
  const int count = int(borders_.size());
  rank.lower = borders_[std::clamp(level, 1, count) - 1];
  rank.upper = borders_[std::clamp(level, 0, count - 1)];
  rank.maxed = level == count;
  last_frame = std::max(last_frame, 0);
  if (rank.maxed) {
    rank.frame = last_frame;
  } else if (rank.upper > rank.lower) {
    // 6B6C95 使用 100 作乘数，最后才按资源帧数截断。用宽整数避免乘法溢出。
    auto points = std::int64_t(total) - rank.lower;
    rank.frame = int(std::clamp<std::int64_t>(
        points * 100 / (rank.upper - rank.lower), 0, last_frame));
  }
  return rank;
}

int PlayerRank::Remaining() const {
  if (!available || maxed)
    return 0;
  return int(std::clamp<std::int64_t>(std::int64_t(upper) - total, 0,
                                      std::numeric_limits<int>::max()));
}

int RankChange::Earned() const {
  if (!before.available || !after.available)
    return 0;
  return int(std::clamp<std::int64_t>(std::int64_t(after.total) - before.total,
                                      0, std::numeric_limits<int>::max()));
}

RankGauge RankChange::At(double seconds) const {
  if (!after.available)
    return {};
  const int gain = Earned();
  if (!gain)
    return {after.level, ResultFrame(after, float(after.total)), after.total};
  // 648CC0 与 648DF0 将填满旧档、切档分开。增长速率和停顿时长沿用本地 UI
  // 时钟，原版步长来源尚未确认。用绝对时间采样使暂停或低帧率不会丢失跨档事件。
  constexpr double kRate = 40.;
  constexpr double kPause = .25;
  const double elapsed = std::isnan(seconds) ? 0. : std::max(0., seconds);
  const bool up = after.level > before.level;
  const double crossing = before.Remaining() / kRate;
  const bool crossed = up && elapsed >= crossing;
  const double age = elapsed - crossing;
  float effect = -1.f;
  if (crossed && age < 330. / 60.)
    effect = std::min(329.f, float(age * 60.));
  if (crossed && age < kPause)
    return {after.level, 359.f, before.upper, effect, false};
  const double time = elapsed - (crossed ? kPause : 0.);
  if (time >= gain / kRate)
    return {after.level, ResultFrame(after, float(after.total)), after.total,
            effect, true};
  const double points = before.total + time * kRate;
  const auto& shown = crossed ? after : before;
  // 升级特效可能持续到经验条停止之后。增长音只跟随当前档的有效填充区间。
  return {shown.level, ResultFrame(shown, float(points)),
          int(points), effect,
          false,       !shown.maxed && shown.upper > shown.lower};
}

}  // namespace anydiva
