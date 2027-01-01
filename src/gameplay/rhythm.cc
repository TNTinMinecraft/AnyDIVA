#include "gameplay/rhythm.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <random>
#include <stdexcept>

#include "gameplay/progression.h"

namespace anydiva {
namespace {

constexpr const char* kJudgments[] = {"COOL", "FINE",  "SAFE",
                                      "SAD",  "WRONG", "WORST"};
constexpr int kBase[] = {500, 300, 100, 50, 250, 150, 50, 30, 0};
// FB92725 普通模式的生命表。同押只查一次，换码后的判定与单键同档。
constexpr int kHealth[][9] = {{3, 2, 1, -10, 0, -1, -3, -15, -20},
                              {2, 1, 0, -10, 0, -1, -3, -15, -20},
                              {2, 1, 0, -10, -3, -6, -9, -15, -20},
                              {2, 1, 0, -15, -6, -8, -10, -20, -25}};
constexpr int kGreat[] = {65, 75, 80, 85}, kExcellent[] = {80, 85, 90, 95};
// 40B685 从难度和选曲槽读取配置。普通单曲使用初始槽 0，EX EXTREME 沿用难度 3。
constexpr int kClear[] = {30, 50, 60, 70};
constexpr int kSafetySeconds[] = {60, 40, 30, 30};
// FBF248C 以百分比计入 HOLD，难度索引不含谱面变体。
constexpr float kHoldWeight[] = {400.f, 200.f, 50.f, 20.f};
constexpr double kTimeoutSeconds = .130;
constexpr int kSectionCap = 50;

// 普通连击每十组升一档，CHANCE 和连滑续点每组递增，两者均在 50 组封顶。
int ComboPoints(int count) {
  return 50 * std::min(count / 10, 5);
}

// 244F76 与 245044 先把计数本身限制在 50，再给每次成功加 10 倍当前计数。
int IncrementBonus(int& count) {
  count = std::min(count + 1, kSectionCap);
  return 10 * count;
}

// 245C50 的达成率分母与 HUD 累计共用第一套预扫。TARGET_FLAG 最低位同时
// 跳过区间奖励与本次区间计数，实战 CHANCE 分仍由实际判定另行累加。
int ReferencePoints(const RhythmGroup& group, int& combo, int& section) {
  int points = 500 * static_cast<int>(group.notes.size());
  if (!group.bonus || group.begins_bonus)
    section = 0;
  if (!group.PureContinuation()) {
    points += ComboPoints(++combo);
    if (group.bonus && !(group.flags & 1))
      points += IncrementBonus(section);
  }
  return points;
}

// 输入为绝对时间差（秒）。按单精度比较，四个判定窗均含右边界，8 表示窗外。
int Band(float error) {
  if (error <= .030f)
    return 0;
  if (error <= .070f)
    return 1;
  if (error <= .100f)
    return 2;
  if (error <= static_cast<float>(kTimeoutSeconds))
    return 3;
  return 8;
}

// TARGET 的位置、角度、距离与幅度用千分单位，最后一项为整数频率。
RhythmNote DecodeNote(std::span<const int> a, const std::string& file,
                      int offset) {
  int kind = a[0], lane;
  if (kind >= 0 && kind <= 7)
    lane = kind % 4;
  else if (kind >= 8 && kind <= 10)
    lane = -1;  // 等同组所有固定键已知后再分配。
  else if (kind >= 18 && kind <= 21)
    lane = kind - 18;
  else if (kind == 12 || kind == 15 || kind == 23)
    lane = 4;
  else if (kind == 13 || kind == 16 || kind == 24)
    lane = 5;
  else
    throw std::runtime_error(file + " at byte " + std::to_string(offset) +
                             ": unsupported TARGET " + std::to_string(kind));
  return {kind,          lane,          a[1] / 1000.f, a[2] / 1000.f,
          a[3] / 1000.f, a[4] / 1000.f, a[5] / 1000.f, a[6]};
}

// 254FD6–255140 先排除同组固定面键，再按文件顺序分配随机键，最后展开上组末键。
// 只改当前谱面副本。原始 DSC 仍可逐字审计，跨分支重读也不会重复改写脚本。
class TargetResolver {
 public:
  void Resolve(std::vector<RhythmNote>& notes) {
    unsigned available = 0x0f;
    unsigned candidates = 4;
    for (const auto& note : notes) {
      if (note.kind == 8 || note.kind == 9)
        continue;
      --candidates;
      if (note.kind <= 7)
        available &= ~(1u << note.lane);
    }
    for (auto& note : notes) {
      if (note.kind == 8 || note.kind == 9) {
        note.lane = Draw(available, candidates--);
        note.kind = note.lane + (note.kind == 9 ? 4 : 0);
        available &= ~(1u << note.lane);
      } else if (note.kind == 10) {
        note.kind = previous_kind_;
        note.lane = previous_lane_;
      }
    }
    previous_kind_ = notes.back().kind;
    previous_lane_ = notes.back().lane;
  }

 private:
  // 4CC630 使用 MT19937 输出与候选数乘积的高 32 位。以进程内稳定的种子支持
  // 同一演出的分支重建和重试，未同步原游戏进入曲目前的随机数消费。
  int Draw(unsigned available, unsigned count) {
    if (!random_) {
      static const auto seed = std::random_device{}();
      random_.emplace(seed);
    }
    const auto value = static_cast<std::uint64_t>((*random_)());
    auto index = static_cast<unsigned>((value * count) >> 32);
    for (unsigned i = 0; i < index; ++i)
      available &= available - 1;
    return std::countr_zero(available);
  }

  std::optional<std::mt19937> random_;
  int previous_kind_ = 1;  // 2550E6 首组没有前驱时将哨兵 25 映射为 1。
  int previous_lane_ = 1;
};
}  // namespace

std::pair<float, float> RhythmNote::Flight(float remaining) const {
  constexpr float pi = std::numbers::pi_v<float>;
  float radians = angle * (pi / 180);
  float dx = std::sin(radians), dy = -std::cos(radians);
  float wave = 20 * amplitude * std::sin(remaining * pi * frequency);
  return {x + dx * (distance * remaining) - dy * wave,
          y + dy * (distance * remaining) + dx * wave};
}

int RhythmGroup::Mask(bool holds_only) const {
  int result = 0;
  for (const auto& n : notes)
    if (!holds_only || n.Hold())
      result |= 1 << n.lane;
  return result;
}

bool RhythmGroup::PureContinuation() const {
  return continuation && !chain_head && !notes.empty() &&
         std::all_of(notes.begin(), notes.end(),
                     [](const RhythmNote& n) { return n.Chain(); });
}

bool RhythmGroup::BranchTarget() const {
  return !notes.empty() &&
         std::all_of(notes.begin(), notes.end(),
                     [](const RhythmNote& n) { return n.BranchNote(); });
}

int RhythmChart::DifficultyOf(std::string_view name) {
  std::string lower(name.substr(0, name.rfind('.')));
  for (auto& c : lower)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c + ('a' - 'A'));
  if (lower.ends_with("_easy"))
    return 0;
  if (lower.ends_with("_normal"))
    return 1;
  if (lower.ends_with("_hard"))
    return 2;
  return 3;
}

RhythmChart RhythmChart::Read(const DscScript& script, int branch,
                              int difficulty, int mode) {
  using Ns = std::int64_t;
  const int music = script.MusicTick(branch);
  const auto relative = [music](int t) -> Ns {
    return (Ns(t) - music) * 10000;
  };
  if (difficulty < 0)
    difficulty = DifficultyOf(script.name);
  int bit = 1 << std::clamp(difficulty, 0, 3);
  RhythmChart result;
  result.music_start = music / 100000.;
  std::vector<std::pair<Ns, Ns>> intervals;
  std::optional<Ns> start;
  std::optional<int> tick;
  std::vector<RhythmNote> pending;
  TargetResolver resolver;
  int flags = 0, last_slots = 0, older_slots = 0;
  float active_flight = 1.f, group_flight = 1.f;
  Ns last_ns = 0, older_ns = 0;
  struct Flight {
    Ns ns = -1;
    bool from_bar = false;
  };
  Flight current, previous;
  auto& groups = result.groups;

  // 下一个 TIME 才封组，即便时间戳相同也要分组。最后一个 TARGET 之后仍可修改飞行时长。
  auto flush = [&] {
    if (pending.empty())
      return;
    // 255175、245E65：28 和 58 共用时长。写零时到达仍取前组历史，
    // 但本组区间判断及之后的组已经使用零。未写入则沿用上组设置。
    const Flight flight = current.ns == 0 && previous.ns > 0 ? previous : current;
    previous = current;
    if (flight.ns < 0)
      throw std::runtime_error(script.name + " group " +
                               std::to_string(groups.size() + 1) +
                               " lacks a flight time");
    // 245CBB 将预扫时钟清零。首个 TIME 之前的 TARGET 先封组，再写入新时刻。
    const Ns spawn = relative(tick.value_or(0));
    resolver.Resolve(pending);
    if (spawn > std::numeric_limits<Ns>::max() - flight.ns)
      throw std::runtime_error(script.name + ": invalid target time");
    const Ns hit = spawn + flight.ns;
    int slots = 0;
    for (std::size_t i = 0; i < pending.size(); ++i)
      if (pending[i].Chain())
        slots |= (pending[i].kind - 13) << (i * 2);
    bool head = slots != 0 && slots != last_slots;
    if (slots && slots == last_slots && slots == older_slots &&
        !groups.back().chain_head) {
      // 以单精度毫秒比较。间隔越出前一拍的 0.5–1.5 倍时另起一条连滑。
      float old_gap = static_cast<float>(last_ns - older_ns);
      float gap = static_cast<float>(spawn - last_ns) * 1e-6f;
      head = gap < old_gap * 5e-7f || gap > old_gap * 1.5e-6f;
    }
    bool continuation = slots && !head;
    if (last_slots && !continuation)
      groups.back().chain_end = true;
    result.targets += static_cast<int>(pending.size());
    auto& g = groups.emplace_back(RhythmGroup{
        spawn / 1e9, hit / 1e9, std::move(pending), head, continuation, false,
        false, flags, flight.from_bar, group_flight});
    g.bonus_at_spawn = current.ns == 0 && flight.ns > 0;
    result.longest_flight =
        std::max(result.longest_flight, g.hit - g.spawn + .000001);
    older_slots = last_slots;
    last_slots = slots;
    older_ns = last_ns;
    last_ns = spawn;
    pending.clear();
    flags = 0;
  };

  for (const auto& c : script.commands) {
    if (!c.Enabled(branch))
      continue;
    if (c.op == 0 || c.op == 32) {
      flush();
      break;
    }
    auto a = script.Args(c);
    switch (c.op) {
      case 1:
        flush();
        tick = a[0];
        break;
      case 6:
        if (pending.size() >= 4)
          throw std::runtime_error(script.name + " at byte " +
                                   std::to_string(c.offset) +
                                   ": too many targets");
        // 26E740 在本组第一次 TARGET 时读取当前速度。后续速度指令只影响下一组。
        if (pending.empty())
          group_flight = active_flight;
        pending.push_back(DecodeNote(a, script.name, c.offset));
        break;
      case 26:    // MODE_SELECT
      case 82: {  // EDIT_MODE_SELECT
        // 254960 只接受 EASY 和 NORMAL。仅现代 26 有难度掩码，82 和旧版 26 只有事件值。
        const bool masked = c.op == 26 && script.modern;
        if (difficulty >= 2 || !tick || (masked && !(a[0] & bit)))
          break;
        const int event = a[masked ? 1 : 0];
        if (event == 1)
          start = relative(*tick);
        else if (event == 3 && start) {
          intervals.emplace_back(*start, relative(*tick));
          start.reset();
        }
        break;
      }
      case 28: {
        // 10456FC0 先按单精度算每拍纳秒数并截断，再乘拍数。
        const Ns beat = a[0] > 0 ? static_cast<Ns>((60.f / a[0]) * 1e9f) : 0;
        const Ns beats = Ns(a[1]) + 1;
        if (beat > 0 && beats > std::numeric_limits<Ns>::max() / beat)
          throw std::runtime_error(script.name + ": invalid BAR_TIME_SET");
        if (beat > 0 && beats > 0) {
          current = {beat * beats, true};
          active_flight = (60.f / a[0]) * static_cast<float>(beats);
        }
        break;
      }
      case 58:
        if (a[0] >= 0) {
          current = {Ns(a[0]) * 1000000, false};
          active_flight = a[0] * .001f;
        }
        break;
      case 84:
        flags = a[0];
        break;
    }
  }
  if (last_slots)
    groups.back().chain_end = true;
  auto by_hit = [](const auto& a, const auto& b) { return a.hit < b.hit; };
  if (!std::is_sorted(groups.begin(), groups.end(), by_hit))
    std::stable_sort(groups.begin(), groups.end(), by_hit);
  auto interval = intervals.begin();
  // 103CDC7A 的预扫保留区间。103B050E 的播放分派另外通过 23FC00 排除旁路模式。
  const bool enabled =
      mode != 2 && mode != 3 && mode != 4 && mode != 6 && mode != 8;
  int previous_window = 0;
  for (auto& g : groups) {
    // 命中排序只保证常规组的区间时钟递增。58(0) 的特例单独查找，保留原游标。
    const double time = g.bonus_at_spawn ? g.spawn : g.hit;
    auto it = g.bonus_at_spawn ? intervals.begin() : interval;
    while (it != intervals.end() && time > it->second / 1e9)
      ++it;
    if (!g.bonus_at_spawn)
      interval = it;
    if (it != intervals.end() && time >= it->first / 1e9)
      g.bonus_window = static_cast<int>(it - intervals.begin()) + 1;
    g.bonus = enabled && g.bonus_window != 0;
    g.begins_bonus = g.bonus && previous_window != g.bonus_window;
    previous_window = g.bonus_window;
  }
  return result;
}

RhythmGame::RhythmGame(RhythmChart source, int level, bool on_practice,
                       bool insurance, double practice_start)
    : chart(std::move(source)),
      no_fail(on_practice || insurance),
      practice(on_practice),
      practice_start_(on_practice && practice_start > 0. ? practice_start : 0.),
      difficulty_(std::clamp(level, 0, 3)) {
  // 24F274、24F381 按 TIME 截止。已出现但还在飞行的组同样跳过，边界本身保留。
  // 先按单精度截断脚本 tick，再减去 MUSIC_PLAY，避免同刻的浮点相减误差。
  if (practice_start_ > 0.) {
    const double tick = std::trunc(float(practice_start_) * 100000.f);
    const double cut = (tick - std::round(chart.music_start * 1e5)) / 1e5;
    const auto prior = [cut](const RhythmGroup& g) { return g.spawn < cut; };
    auto& groups = chart.groups;
    auto first = std::find_if_not(groups.begin(), groups.end(), prior);
    // 模组的飞行时长变化可能让命中排序跨过起点。只在这种情况下整理剩余组。
    if (std::any_of(first, groups.end(), prior))
      first = std::stable_partition(first, groups.end(), prior);
    // 105216A9..B6 可禁止链滑续点入队。这里只处理定位已越过链头的纯续点，
    // 保留同刻起链、混合组及之后的完整链。跳过的点不计入本局参考分。
    if (first != groups.begin())
      while (first != groups.end() && first->PureContinuation())
        ++first;
    next = first - groups.begin();
  }
  int section = 0;
  for (std::size_t i = next; i < chart.groups.size(); ++i) {
    const auto& group = chart.groups[i];
    if (group.notes.size() > 4)
      throw std::invalid_argument("More than four targets in a rhythm group");
    if (!branch_index_ && group.BranchTarget())
      branch_index_ = i;
    if (!slides_)
      slides_ = std::any_of(group.notes.begin(), group.notes.end(),
                            [](const auto& n) { return n.Slide(); });
    reference_score += ReferencePoints(group, judged_groups_, section);
  }
  border_basis = reference_score;
}

int RhythmGame::GreatLine() const {
  return kGreat[difficulty_];
}

int RhythmGame::ExcellentLine() const {
  return kExcellent[difficulty_];
}

int RhythmGame::ClearLine() const {
  return kClear[difficulty_];
}

int RhythmGame::SafetyDuration() const {
  return kSafetySeconds[difficulty_];
}

float RhythmGame::SafetyRemaining(double time) const {
  const int duration = SafetyDuration();
  if (duration <= 0)
    return 0.f;
  const float elapsed = static_cast<float>(time + chart.music_start);
  return std::max(0.f, duration - elapsed);
}

bool RhythmGame::SafetyAt(double time) const {
  return SafetyRemaining(time) > 0.f;
}

float RhythmGame::BorderProgress() const {
  return border_basis == 0
             ? 0.f
             : std::min(1.f, border_points / static_cast<float>(border_basis));
}

float RhythmGame::CurrentClearLine() const {
  if (border_basis <= 0)
    return 0.f;
  const float limit = static_cast<float>(ClearLine());
  if (border_points >= border_basis)
    return limit;
  // 2462B4 mulss → 2462BB divss。先把积分变为进度再乘通关线在部分边界相差一个浮点间距。
  const float scaled = static_cast<float>(border_points) * limit;
  return std::min(limit, scaled / static_cast<float>(border_basis));
}

double RhythmGame::HoldSeconds() const {
  if (!hold_mask)
    return 0.;
  return hold_.live ? hold_.SegmentSeconds()
                    : std::clamp(last_time_ - hold_start_, 0., 5.);
}

// 65AF4E 会在检查校准上下限之前关闭快照写入，反复操作不能刷新冻结值。
void RhythmGame::FreezeScore() {
  if (!frozen_score_)
    frozen_score_ = ResultScore();
}

RhythmGame::ScoreSnapshot RhythmGame::ResultScore() const {
  return frozen_score_.value_or(
      ScoreSnapshot{score, hold_score, chain_bonus, multi_score, slide_score});
}

double RhythmGame::Accuracy() const {
  if (reference_score <= 0)
    return 0;
  // 246130 分开计算普通分和 HOLD，每次乘除均使用单精度，最后才相加。
  // 合并为一次除法会改变 HUD 百分位，甚至改变临界档的结果。
  const auto result = ResultScore();
  const int ordinary = std::max(0, result.total - result.chain - result.hold);
  const float base =
      ordinary == reference_score ? 100.f : ordinary * 100.f / reference_score;
  const float hold = result.hold * kHoldWeight[difficulty_] / reference_score;
  return base + std::min(5.f, hold);
}

int RhythmGame::PackedAccuracy() const {
  // 24B97D 的 mulss 后接 cvttss2si。改用 double 会改变部分百分位边界。
  return static_cast<int>(static_cast<float>(Accuracy()) * 100.f);
}

HitTiming RhythmGame::GetHitTiming() const {
  // 27951E–279546 使用剩余时间，和此处“输入时刻减命中时刻”的符号相反。
  float error = static_cast<float>(last_error / 1000.);
  if (error > 1.f / 120)
    return HitTiming::kLate;
  if (error < -1.f / 120)
    return HitTiming::kEarly;
  return HitTiming::kCenter;
}

std::array<int, 5> RhythmGame::ResultCounts(bool include_wrong) const {
  // 2431E2 的两排都保留 WORST，按需合并错键时不修改 HUD 的六桶统计。
  std::array<int, 5> row{counts[0], counts[1], counts[2], counts[3], counts[5]};
  if (include_wrong)
    for (int i = 0; i < 4; ++i)
      row[i] += code_counts[4 + i];
  return row;
}

RhythmResultRows RhythmGame::ResultRows() const {
  RhythmResultRows out;
  out.count = {counts[0], counts[1], counts[2], counts[3],
               counts[4] + counts[5]};
  const auto points = ResultScore();
  out.multi_hold = points.multi + points.hold;
  // 原版录屏 306s 的 58/649 和 14/649 分别为 8.94% 和 2.16%。
  // 各行独立舍入，使用宽整数避免浮点误差。总达成率沿用 24B97D 的截断规则。
  if (judged_groups_ > 0)
    for (std::size_t i = 0; i < out.count.size(); ++i)
      out.percent[i] =
          int((std::int64_t(out.count[i]) * 10000 + judged_groups_ / 2) /
              judged_groups_);
  return out;
}

// 40B8A0 通过外层百分位比较后才使用内部评级。未通关也是有效的查表键。
std::optional<int> RhythmGame::VpGrade() const {
  if (!finished || practice || chart.groups.empty())
    return std::nullopt;
  return Cleared() ? RankGrade(Grade()) : -1;
}

std::string RhythmGame::Grade() const {
  return GradeAt(ClearLine());
}

// 2462E0 先检查是否允许评级。保险允许零血完奏，24637E 仍会将评级覆盖到零。
std::string RhythmGame::GradeAt(int clear_line) const {
  if (failed || (no_fail && life == 0))
    return "MISSxTAKE";
  if (judged_groups_ > 0 && counts[0] + counts[1] == judged_groups_)
    return "PERFECT";
  const float percent = static_cast<float>(Accuracy());
  if (percent >= ExcellentLine())
    return "EXCELLENT";
  if (percent >= GreatLine())
    return "GREAT";
  // 2462E0 先判断固定的 40%，再读取本局通关线。
  return percent >= 40.f || percent >= clear_line ? "STANDARD" : "MISSxTAKE";
}

bool RhythmGame::Cleared() const {
  // 40B8A0 比较封装后的百分位整数，评级与通关仍分开处理。
  return !failed && life > 0 && PackedAccuracy() >= ClearLine() * 100;
}

void RhythmGame::Advance(double time, int pressed, int held, int pressed_keys,
                         int source_keys) {
  cues_.clear();
  vocal_command_.reset();
  chain_input_ = false;
  if (finished || !std::isfinite(time))
    return;
  floor_hit = false;
  if (hold_.live) {
    // 切入离线事件回放时丢弃在途计时。已判的部分组仍要保留给命中特效。
    targets_.clear();
    active_slots_ = 0;
    dispatched_ = next;
    partial_groups_.erase(partial_groups_.lower_bound(next),
                          partial_groups_.end());
  }
  hold_.live = false;
  step_ = 0.f;
  last_time_ = time = std::max(last_time_, time);
  pressed &= 63;
  held &= 63;
  const std::size_t first = next;
  const int judged = border_combo_;
  if (source_keys < 0)
    source_keys = held;
  if (pressed_keys < 0)
    pressed_keys = pressed;
  pressed_keys |= source_keys & ~keys_;
  JudgeGroups(time, pressed, held);
  if (hold_mask)
    UpdateHold(time, held);
  RecordInput(time, pressed, held, pressed_keys, source_keys, first, judged);
}

// 所有来源一次性登记。HUD 与按键音只消费本轮新事件，松手仍可结束连滑循环。
void RhythmGame::RecordInput(double time, int pressed, int held,
                             int pressed_keys, int source_keys,
                             std::size_t first, int judged) {
  if (pressed & 15)
    cues_.push_back(RhythmCue::kButton);
  if ((pressed & 48) && !chain_input_)
    cues_.push_back(RhythmCue::kSlide);
  // 稀疏事件没有逐帧滑动量，只能用持续键近似。实机由每个点的判定决定断链。
  if (!hold_.live) {
    armed_ &= held;
    sustained_ &= held;
    if (intact_ && !sustained_)
      cues_.push_back(RhythmCue::kChainFailure);
    if (!sustained_)
      intact_ = false;
  }
  if (!pressed && !pressed_keys && keys_ == source_keys && first == next)
    return;
  if (history.size() == kHistoryLimit)
    history.pop_front();
  auto& event = history.emplace_back();
  event.time = time;
  event.pressed = pressed;
  event.held = held;
  event.pressed_keys = pressed_keys;
  event.released_keys = keys_ & ~source_keys;
  event.source_keys = keys_ = source_keys;
  event.first = first;
  // 实时更新只消费一组，满槽时 next 可以跨过没有派发的组。
  event.end = hold_.live ? std::min(first + 1, next) : next;
  if (judged != border_combo_) {
    event.judge = last_judge;
    event.code = last_code;
    if (last_judge != "WORST")
      event.error = last_error;
  }
  event.score = score;
  event.life = life;
  event.combo = combo;
}

// 同一批按下事件只能用于一次普通判定，但时间推进可跨过多个超时组或连滑续点。
void RhythmGame::JudgeGroups(double time, int pressed, int held,
                             const RhythmInputFrame* input) {
  while (!failed && next < chart.groups.size()) {
    if (hold_.live && targets_.empty())
      break;
    const auto& group = Group(next);
    double error = hold_.live ? -targets_.front().remaining : time - group.hit;
    int mask = group.Mask();
    bool chain = group.chain_head || group.continuation;
    bool slide = (mask & 48) != 0;
    // 稀疏回放可以一次跨过多个续点，实机必须逐点检查外窗和累计距离。
    if (!input && chain && static_cast<float>(error) >= -.030f &&
        (armed_ == mask ||
         (group.continuation && sustained_ == mask && error >= 0))) {
      Resolve(group, 0, std::min(time, group.hit), std::min(error, 0.),
              sustained_ | armed_);
      continue;
    }
    int window = Band(std::abs(static_cast<float>(error)));
    if (window == 8) {
      if (error < 0)
        break;
      // 逐组推进到超时点。致命漏键会提前结束游戏，不能提前发放五秒 MAX。
      if (hold_.live) {
        RecordHoldMember(time, slide);
        Resolve(group, slide_fallback_, time,
                slide_fallback_ == 8 ? error : fallback_error_, held);
        return;
      }
      if (hold_mask)
        UpdateHold(group.hit + kTimeoutSeconds, hold_mask);
      Timeout(group);
      continue;
    }
    if (input && slide && group.notes.size() == 1) {
      JudgeSingleSlide(group, time, error, window, *input);
      return;
    }
    if (input && !chain && group.notes.size() == 2 && group.notes[0].Slide() &&
        group.notes[1].Slide()) {
      JudgeSlidePair(group, time, error, window, *input);
      return;
    }
    if (!pressed)
      break;
    if (chain && (pressed & mask & 48))
      chain_input_ = true;
    if (chain && static_cast<float>(error) < -.030f) {
      armed_ |= pressed & held & mask;
      break;
    }
    int code = chain ? 0 : slide ? window / 2 : window;
    int extra = pressed & (slide ? 48 : 15) & ~mask;
    if (slide && extra && !(pressed & mask)) {
      slide_fallback_ = 4 + window / 2;
      fallback_error_ = error;
      break;
    }
    int match = (extra ? mask : pressed) & mask & ~hit_mask;
    if (extra)
      code += 4;
    if (!match)
      break;
    // 273120 在同押未齐时也会结束被重按的旧段。完整组仍可在本帧重新开始，
    // 已结算的持续分不回收。错键的占位掩码不能冒充实际按下的键。
    if (hold_.live) {
      accumulated_ |= pressed;
      RecordHoldMember(time, slide);
    } else if (pressed & match & hold_mask) {
      UpdateHold(time, held);
      if (hold_mask)
        EndHold(time, false);
    }
    RecordChord(group, match, code, error);
    if (hit_mask != mask)
      break;
    if (!hold_.live && hold_mask)
      UpdateHold(time, held);
    Resolve(group, worst_, time, worst_error_, held);
    if (hold_.live)
      return;
    pressed = 0;
  }
}

// 26C8A0 按谱面顺序取同押中的最差档。同档用最前成员的偏差（秒），不依赖按键先后。
void RhythmGame::RecordChord(const RhythmGroup& group, int match, int code,
                             double error) {
  hit_mask |= match;
  if (code < worst_)
    return;
  auto first_hit = std::find_if(
      group.notes.begin(), group.notes.end(),
      [match](const auto& note) { return match & (1 << note.lane); });
  RecordMember(static_cast<std::size_t>(first_hit - group.notes.begin()), code,
               error);
}

// 26C8BC 按谱面顺序保留首个最差档。双滑可逆序命中，只有同档时才比较位置。
void RhythmGame::RecordMember(std::size_t slot, int code, double error) {
  if (code > worst_ || (code == worst_ && slot < worst_slot_)) {
    worst_ = code;
    worst_slot_ = slot;
    worst_error_ = error;
  }
}

// 反向滑动在窗口关闭前仍可纠正，超时才采用此前的错键档与偏差。
void RhythmGame::Timeout(const RhythmGroup& group) {
  Resolve(group, slide_fallback_, group.hit + kTimeoutSeconds,
          slide_fallback_ == 8 ? kTimeoutSeconds : fallback_error_, 0);
}

// 同押仅正确键基础分乘组大小。满生命奖励检查本组加血前的值，每组至多一次。
void RhythmGame::ScoreBase(const RhythmGroup& group, int code) {
  int size = static_cast<int>(group.notes.size());
  border_points += ReferencePoints(group, border_combo_, border_section_);
  int basis = kBase[code] * (code < 4 ? size : 1);
  score += basis;
  if (size > 1)
    multi_score += basis;
  if (group.Mask() & 48)
    slide_score += basis;
  if (!group.bonus && code == 0 && life == 255) {
    life_bonus += 10;
    score += 10;
  }
  if (!group.bonus || group.begins_bonus)
    section_count_ = 0;
}

// 每个普通组只更新一次判定桶和连击。奖励段按实际命中情况独立累加 CHANCE。
void RhythmGame::ScoreJudgement(const RhythmGroup& group, int code, double time,
                                double error) {
  const int size = static_cast<int>(group.notes.size());
  const bool success = code < 2;
  int bucket = code < 4 ? code : code == 8 ? 5 : 4;
  last_code = code < 4 && size > 1 ? 9 + 4 * (size - 2) + code : code;
  ++code_counts[last_code];
  ++counts[bucket];
  last_judged_ = next;
  last_hit = time;
  last_error = error * 1000;
  last_judge = kJudgments[bucket];
  combo = success ? std::min(combo + 1, 9999) : 0;
  max_combo = std::max(max_combo, combo);
  int bonus = ComboPoints(combo);
  score += bonus;
  combo_bonus += bonus;
  if (group.bonus) {
    if (!success)
      section_count_ = 0;
    int section = success ? IncrementBonus(section_count_) : 0;
    score += section;
    bonus_score += section;
    if (section)
      chance_award = {time, next, section};
  }
}

// 只有从首点到尾点逐个成功时，最后一次增量才加 1000。
void RhythmGame::ScoreSlide(const RhythmGroup& group, bool success, double time,
                            int held) {
  // 在计分清除完整状态前记录实际判定，不能从最后一条历史或分数差推断续点。
  // 断开后重新命中仍有途经音，只有完整命中才发成功音。
  if (group.chain_head && success) {
    cues_.push_back(RhythmCue::kChainFirst);
    if (group.chain_end)
      cues_.push_back(RhythmCue::kChainSuccess);
  } else if (group.continuation && success) {
    cues_.push_back(group.chain_end && intact_ ? RhythmCue::kChainSuccess
                                               : RhythmCue::kChainSub);
  } else if (intact_) {
    cues_.push_back(RhythmCue::kChainFailure);
  }
  if (group.chain_head)
    intact_ = success;
  if (group.continuation && !group.chain_head && success) {
    int extra =
        IncrementBonus(chain_count_) + (group.chain_end && intact_ ? 1000 : 0);
    slide_award = {time, next, extra};
    chain_bonus += extra;
    slide_score += extra;
    score += extra;
  } else
    chain_count_ = 0;
  // 26CAB7 / 26CC4D / 26CF17 分别开始、兑现、取消尾奖。松手本身不是失败。
  if (hold_.live) {
    if (!success || group.chain_end ||
        (!group.continuation && !group.chain_head))
      intact_ = false;
    return;
  }
  // 无步长的稀疏回放只继承连滑方向。普通面键不能自动命中下一组。
  sustained_ = 0;
  if ((group.chain_head || group.continuation) && success && !group.chain_end) {
    for (const auto& n : group.notes)
      if (n.Chain())
        sustained_ |= held & (1 << n.lane);
    // 同押可以在方向键已经松开后才凑齐。此时首点判定成立，但没有可继续的方向，
    // 必须在本次反馈内结束循环音，不能等下一帧检查已经清空的 intact_。
    if (intact_ && !sustained_)
      cues_.push_back(RhythmCue::kChainFailure);
  }
  if (!sustained_)
    intact_ = false;
}

// time 和 error 均为秒，code 为 0–8 的组判定档。奖励归属当前 next，完成后才推进组号。
void RhythmGame::Resolve(const RhythmGroup& group, int code, double time,
                         double error, int held) {
  // 243251–2432A1 读取本轮组判定。纯续点虽不写 last_code，成功仍恢复歌声。
  // WORST 在纯续点或已过门槛的 HOLD 中不改开关，结算补齐的漏键也不派发。
  if (!finished) {
    if (code != 8)
      vocal_command_ = true;
    else if (!group.PureContinuation() &&
             !(hold_mask && hold_.CrossedThreshold()))
      vocal_command_ = false;
  }
  // 26D021–26D043 在双/三/四押换码前检查类型 18–24 和无符号判定值 ≤ 1。
  // 沿用本地组判定 0/1 作为候选。原程序另有内部开关，尚未完整确认其开启条件。
  if (branch_index_ && next >= *branch_index_ && !branch_hit_ &&
      static_cast<unsigned>(code) <= 1 && group.BranchTarget())
    branch_hit_ = BranchHit{next, time, code};
  // 26C91D 统计不同方向，保留跨帧同押的边沿。1133D50 用于提示和免伤，
  // 与分数特殊标志 1133D54 分离。错键仍然中断连击。
  if (!group.PureContinuation()) {
    const bool eligible =
        assist && group.notes.size() > 1 && !(group.Mask() & 48) && code >= 4 &&
        code <= 6 &&
        std::popcount(unsigned(accumulated_)) == int(group.notes.size());
    last_almost = eligible ? code - 3 : 0;
  }
  ScoreBase(group, code);
  if (!group.PureContinuation())
    ScoreJudgement(group, code, time, error);
  // FB9270D 奖励区间完全跳过生命处理。纯续点和零血保险只清增减量，
  // 仍执行限幅和保护下限。未开保险时零血会在本组结束后立即结算。
  if (!group.bonus) {
    const bool frozen = group.PureContinuation() || (life == 0 && no_fail);
    int delta = frozen ? 0 : kHealth[difficulty_][code];
    if (last_almost && delta < 0)
      delta = 0;
    life = life_before_floor = std::clamp(life + delta, 0, 255);
    if (SafetyAt(time) && life <= 76) {
      floor_hit = true;
      life = 76;
    }
    failed = !no_fail && !life;
  }
  ScoreSlide(group, code < 2, time, held);
  if (code < 4)
    AppendHold(group, time, held);
  ReleaseHead(group);
  hold_.ClearGroup();
  accumulated_ = 0;
  slide_hits_ = 0;
  hit_mask = armed_ = 0;
  worst_ = -1;
  slide_fallback_ = 8;
  if (failed)
    Finish();
}

void RhythmGame::Finish() {
  if (finished)
    return;
  finished = true;
  while (!failed && next < chart.groups.size())
    Timeout(Group(next));
  hold_mask = 0;
}

RhythmGame RhythmGame::Replay(RhythmChart chart, int difficulty) {
  RhythmGame game(std::move(chart), difficulty, false);
  for (const auto& group : game.chart.groups) {
    int mask = group.Mask();
    game.Advance(group.hit, group.PureContinuation() ? 0 : mask, mask);
    if (group.chain_end || (!group.chain_head && !group.continuation))
      game.Advance(group.hit, 0, 0);
  }
  game.Finish();
  return game;
}

}  // namespace anydiva
