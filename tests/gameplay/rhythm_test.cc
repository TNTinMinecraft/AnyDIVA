#include "gameplay/rhythm.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace anydiva {
struct RhythmScoreProbe {
  // 用计分入口注入四押无法构成的组外按键，验证给定判定码后的得分。
  static void Wrong01(RhythmGame& game) {
    const auto& g = game.chart.groups.at(game.next);
    game.Resolve(g, 4, g.hit, 0, 0);
  }

  // results.csv 人工指定统一的 60% 线。逐条传入，避免用某一难度的默认槽代替。
  static std::string GradeAt(const RhythmGame& game, int clear_line) {
    return game.GradeAt(clear_line);
  }

  // 对照 244F76 和 245044 的内部饱和计数，避免只检查封顶后的显示分数。
  static std::pair<int, int> BonusCounters(const RhythmGame& game) {
    return {game.chain_count_, game.section_count_};
  }
};
}  // namespace anydiva

namespace {

using namespace anydiva;
namespace fs = std::filesystem;

int checks = 0;

// Release 配置也执行条件并累计通过数，失败消息由外层补齐发生错误的脚本名。
void Check(bool condition, std::string_view why) {
  if (!condition)
    throw std::runtime_error(std::string(why));
  ++checks;
}

// 无效输入必须在解码或建谱阶段被明确拒绝，不能静默生成空对象。
template <class Callback>
void Reject(Callback test, std::string_view why) {
  try {
    test();
  } catch (const std::exception&) {
    return;
  }
  throw std::runtime_error("accepted " + std::string(why));
}

// 按 DSC 小端字节序组装最小样本，不依赖测试机原生整数布局。
DscScript Decode(const std::vector<int>& words) {
  std::vector<std::uint8_t> bytes;
  for (int word : words) {
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(
          static_cast<std::uint8_t>(static_cast<std::uint32_t>(word) >> shift));
  }
  return DscScript::Decode(bytes);
}

// 指令 58 可先于第一条 TIME。随机键不能占用已确定的面键，10 继承解出的末键。
void PreparedTargetTests() {
  std::vector<int> words{0x14050921, 58, 1832};
  auto add = [&](int kind) {
    words.insert(words.end(), {6, kind, 1000, 2000, 0, 0, 0, 0});
  };
  add(10);
  words.insert(words.end(), {1, 0, 1, 45801});
  for (int kind : {9, 4, 2, 3})
    add(kind);
  words.insert(words.end(), {1, 88500, 25, 1, 100000});
  for (int kind : {8, 9, 8, 9})
    add(kind);
  for (int t : {150000, 200000}) {
    words.insert(words.end(), {1, t});
    add(10);
  }
  words.push_back(0);
  const auto script = Decode(words);
  const auto chart = RhythmChart::Read(script, 1);
  const auto other = RhythmChart::Read(script, 2);
  const auto& g = chart.groups;
  Check(g.size() == 5 && chart.targets == 11 && g[0].notes[0].kind == 1 &&
            std::abs(g[0].spawn + .885) < 1e-9 &&
            std::abs(g[0].hit - .947) < 1e-9 &&
            std::abs(g[1].hit - 1.40501) < 1e-9,
        "pre-TIME target origin or first inherited lane");
  Check(g[1].Mask() == 15 && g[1].notes[0].kind == 5 && g[1].Mask(true) == 3,
        "random HOLD collides with a fixed lane");
  Check(g[2].Mask() == 15 &&
            std::popcount(static_cast<unsigned>(g[2].Mask(true))) == 2,
        "random chord lane reuse");
  for (int i : {3, 4})
    Check(g[i].notes[0].kind == g[2].notes.back().kind &&
              g[i].Mask(true) == (1 << g[2].notes.back().lane),
          "previous resolved target");
  for (size_t i = 0; i < g[2].notes.size(); ++i)
    Check(g[2].notes[i].kind == other.groups.at(2).notes.at(i).kind,
          "branch rebuild rerolled a shared target");
  Check(script.Args(script.commands.at(1))[0] == 10 &&
            script.Args(script.commands.at(4))[0] == 9,
        "mutated original DSC");
}

// 无 ROM 也可运行。覆盖截断、未知类型、旧版指令重映射及分支过滤。
void ScriptTests() {
  constexpr int h = 0x16030121;
  Reject([] { Decode({}); }, "empty DSC");
  Reject([] { DscScript::Decode(std::vector<std::uint8_t>(7)); },
         "unaligned data");
  Reject([] { DscScript::Decode(std::vector<std::uint8_t>(180004)); },
         "oversized data");
  Reject([] { Decode({h + 1, 0}); }, "future version");
  Reject([] { Decode({h, -1, 0}); }, "negative opcode");
  Reject([] { Decode({h, 107, 0}); }, "unknown opcode");
  Reject([] { Decode({h, 7, 0, 1, -1}); }, "truncated SET_MOTION");
  Reject([] { Decode({h, 1, 0, 25, 32}); }, "missing END");
  Reject([] { Decode({h, 0, 0}); }, "data after END");
  Reject([] { Decode({h, 1, 5, 1, 4, 107, 0}); },
         "unknown opcode after an expired TIME");
  Reject([] { Decode({h, 1, 5, 1, 4, 1}); }, "truncated TIME after rollback");
  Reject([] { Decode({20, 0, 12, 100, -1, 0}); }, "bad legacy hand");
  Reject([] { Decode({0}).MusicTick(0); }, "branch zero");
  Reject(
      [] { RhythmChart::Read(Decode({h, 1, 0, 6, 0, 0, 0, 0, 0, 0, 0, 0})); },
      "missing flight");
  Reject(
      [] {
        RhythmChart::Read(
            Decode({h, 58, 900, 1, 0, 6, 25, 0, 0, 0, 0, 0, 0, 0}));
      },
      "invalid TARGET");

  std::vector<int> old = {1,  0, 25, 19, 6,  100, -1, 20, 1,  7,     0,  -1,
                          22, 0, 0,  -1, 30, 3,   0,  34, 10, 32800, 32, 0};
  for (int i = 0; i < 2; ++i) {
    auto script = Decode(old);
    const auto& c = script.commands;
    Check(c.size() == 9 && c[6].op == 49 && c[0].offset == i * 4 &&
              script.Args(c[2])[0] == 28 && script.Args(c[3])[1] == 14 &&
              script.Args(c[4])[0] == 52 && script.Args(c[5])[0] == 53,
          "legacy remapping");
    auto tl = ChartTimeline::Project(script);
    Check(tl.faces.size() == 4 && tl.hands.at(0).index == 14,
          "legacy playback");
    old.insert(old.begin(), 0x10101513);
  }
  auto branches = Decode(
      {h, 65, 0, 1, 0, 25, 26, 5, 3, 82, 1, 65, 2, 14, 40, 1, 20, 32, 0});
  auto& cmds = branches.commands;
  Check(cmds.size() == 10 && !cmds[0].tick && cmds[6].op == 14 &&
            !cmds[6].Enabled(1) && cmds[6].Enabled(2) && cmds[7].Enabled(1) &&
            cmds[8].Enabled(1) && cmds[9].Enabled(1),
        "branch control");
  // 分支内的 PV_END 对两条路线都封组并终止。尾部 TARGET 仍可供原始指令审计。
  auto tail = Decode({h, 1, 0, 25, 58, 500, 6, 1, 0, 0, 0, 0, 0, 0,
                      65, 2, 32, 65, 0, 6, 2, 0, 0, 0, 0, 0, 0, 0});
  for (int branch : {1, 2}) {
    const auto chart = RhythmChart::Read(tail, branch);
    Check(tail.commands.size() == 9 && chart.targets == 1 &&
              chart.groups.size() == 1 && chart.groups[0].Mask() == 2,
          "PV_END failed to flush or accepted a trailing target");
  }
  auto equal = Decode(
      {0x10101514, 1, 0, 25, 1, 100, 14, 1, 1, 100, 14, 2, 1, 101, 32, 0});
  Check(equal.LastAt(.001, 1) == 5 && equal.LastAt(.00099, 1) == 1,
        "same-tick order");

  // 2501B4 按游标派发。连续两个已过期的 TIME 仍在上一屏障之后同轮执行，
  // 不得把第二次提前到第一次的原始刻度，也不能改写调试器读取的参数。
  auto expired = Decode(
      {h, 1, 6000, 25, 14, 1, 1, 1, 14, 2, 1, 2, 14, 3, 1, 10600, 32, 0});
  const auto& commands = expired.commands;
  Check(commands.at(3).offset == 24 && expired.Args(commands[3])[0] == 1 &&
            expired.Args(commands[5])[0] == 2 && commands[5].tick == 6000 &&
            expired.MusicTick(1) == 6000,
        "expired TIME lost original words or music origin");
  Check(expired.LastAt(-.00001, 1) == -1 && expired.LastAt(0, 1) == 6 &&
            expired.LastAt(.04599, 2) == 6 && expired.LastAt(.046, 2) == 9,
        "expired TIME changed seek order");

  // 254D82 预扫独立使用原始刻度。歌词不能提前，目标也不能因前一行
  // 歌词的屏障而改写谱面的出生或到达时间。
  auto interleaved =
      Decode({h, 1, 0, 25,   58, 500, 1,  10000, 6,     0,     0,  0,  0, 0,
              0, 0, 1, 9000, 24, 3,   -1, 1,     20000, 24,    4,  -1, 1, 15000,
              6, 0, 0, 0,    0,  0,   0,  0,     1,     30000, 32, 0});
  const auto cues = ChartTimeline::Project(interleaved);
  const auto notes = RhythmChart::Read(interleaved);
  Check(cues.lyrics.size() == 2 && cues.lyrics[0].time == .1 &&
            cues.lyrics[1].time == .2 && notes.groups.size() == 2 &&
            notes.groups[1].spawn == .15 && notes.groups[1].hit == .65,
        "TIME dispatch leaked into target pre-scan");

  auto actors = Decode({h, 1,  0, 25, 8, 0,  1,    8, 1, 1,    1,  100000, 8,
                        0, -1, 7, 0,  1, -1, 1000, 7, 1, 1,    -1, 1000,   65,
                        2, 37, 2, 65, 0, 27, -1,   0, 0, 1300, 32, 0});
  auto normal = ChartTimeline::Project(actors, 1);
  auto success = ChartTimeline::Project(actors, 2);
  Check(normal.motions.at(0).frame == 0 &&
            std::abs(normal.motions.at(1).frame - 60) < .001 &&
            normal.motions.at(2).performer == 1 &&
            success.motions.at(2).performer == 2 &&
            normal.motions[2].index == 0 &&
            normal.motions[2].start_permille == 1000,
        "actor-local motion anchors and implicit slot");
  auto tracks = ChartTimeline::Project(
      Decode({h,  1, 0,  25,     66,   0, 1,  67, 1, 1, 100000, 66, 1, 1,
              67, 0, 1,  200000, 13,   0, 1,  13, 1, 1, 13,     0,  2, 13,
              2,  3, 69, 1,      1000, 0, 90, 0,  0, 1, 300000, 32, 0}));
  Check(tracks.cameras.at(0).frame == 120 && tracks.cameras.at(1).frame == 60 &&
            tracks.cameras.at(2).frame == 0 && tracks.cameras.at(3).frame == 0,
        "camera anchors");
  Check(tracks.MovieAt(2.5) == std::pair{2.5, 1} &&
            tracks.WindScale(1, 2) == 0 && tracks.WindScale(0, 2) == 1 &&
            !tracks.CastsShadow(0, 2) && tracks.CastsShadow(0, 1.99),
        "MOVIE_PLAY zero, wind and shadow channels");

  auto effects = ChartTimeline::Project(Decode(
      {h, 1, 0, 25, 52,     1000, 0, 1000, 1000, 0,  0, 53, 1000, 1000, 1000,
       0, 0, 0, 54, 800,    103,  4, 0,    0,    99, 1, 2,  3,    88,   1000,
       0, 0, 0, 1,  100000, 103,  9, 0,    0,    99, 4, 5,  6,    32,   0}));
  Check(effects.Fade(.5) == 0x80ff0000u && effects.Fade(-.5) == 0 &&
            effects.VisualAt(.5).chara_position->x == 1 &&
            effects.VisualAt(1).chara == 9 &&
            !effects.VisualAt(1).chara_position &&
            effects.VisualAt(.5).tone->scale.y == -1 &&
            effects.ToonAt(1)->mode == 4 && effects.ToonAt(.5)->mode == 1,
        "visual seek semantics");

  auto timing = RhythmChart::Read(Decode(
      {h, 1, 0, 6, 1, 5000, 10000, 0, 7000, 0,  0,   58, 2000,   84, 7, 1,
       0, 6, 2, 0, 0, 0,    0,     0, 0,    58, 500, 1,  100000, 25, 0}));
  Check(
      timing.groups.size() == 2 && timing.groups[0].spawn == -1 &&
          timing.groups[0].hit == -.5 && timing.groups[1].hit == 1 &&
          timing.groups[1].flags == 7 &&
          timing.groups[1].notes.front().Flight(1) == std::pair{5.f, 3.f},
      "late timing changes, pre-roll, repeated TIME, stable hit order, flight");

  // 28 和 58 最后一次有效写入决定预扫到达。播放端在首个 TARGET 就取值。
  auto speeds = RhythmChart::Read(Decode(
      {h, 1, 0, 25, 58, 650, 28, 120, 3, 58, -1, 6, 1, 0, 0, 0, 0, 0, 0,
       1, 300000, 6, 0, 0, 0, 0, 0, 0, 0, 58, 500,
       1, 400000, 58, -1, 6, 2, 0, 0, 0, 0, 0, 0, 0}));
  Check(speeds.groups.size() == 3 && speeds.groups[0].from_bar &&
            speeds.groups[0].hit == 2. && speeds.groups[0].flight_seconds == 2.f &&
            !speeds.groups[1].from_bar && speeds.groups[1].hit == 3.5 &&
            speeds.groups[1].flight_seconds == 2.f &&
            speeds.groups[2].hit == 4.5 && speeds.groups[2].flight_seconds == .5f,
        "BAR_TIME_SET and TARGET_FLYING_TIME precedence or dispatch timing");

  // 58(0) 只让本组的预扫到达沿用 650 ms。实时派发和区间比较立即使用零。
  const auto reset = Decode(
      {h, 1, 0, 25, 58, 650, 1, 50000, 6, 0, 0, 0, 0, 0, 0, 0,
       1, 100000, 82, 1, 58, 0, 6, 1, 0, 0, 0, 0, 0, 0,
       1, 110000, 82, 3, 1, 200000, 6, 2, 0, 0, 0, 0, 0, 0, 0});
  RhythmGame zero(RhythmChart::Read(reset, 1, 0), 0, true, false, 1.);
  const auto& groups = zero.chart.groups;
  Check(groups.size() == 3 && !groups[0].bonus && groups[1].bonus &&
            groups[1].hit == 1.65 && groups[1].flight_seconds == 0.f &&
            groups[2].hit == 2. && !groups[2].bonus,
        "explicit zero flight lost its independent interval or history");
  zero.AdvanceFrame(1., 0.f, {}, 16);
  Check(zero.Active(1) && zero.Remaining(1, 1.) == 0.f,
        "explicit zero flight fell back to pre-scan time at dispatch");

  // 到达时刻恰等于闭区间末端。EDIT_MODE_SELECT 只有事件参数，
  // MODE_SELECT 即使指定位掩码也只在 EASY/NORMAL 打开。
  auto edit = Decode({h, 1, 0, 25, 82, 1, 58,    500, 6, 0,  0,
                      0, 0, 0, 0,  0,  1, 50000, 82,  3, 32, 0});
  auto mode_script = Decode({h, 1, 0, 25, 26, 14, 1,     58, 500, 6, 0,  0,
                             0, 0, 0, 0,  0,  1,  50000, 26, 14,  3, 32, 0});
  for (int level = 0; level < 4; ++level) {
    Check(RhythmChart::Read(edit, 1, level).groups.at(0).bonus == (level < 2),
          "EDIT_MODE_SELECT difficulty or inclusive boundary");
    Check(RhythmChart::Read(mode_script, 1, level).groups.at(0).bonus ==
              (level == 1),
          "MODE_SELECT mask or difficulty");
  }
}

// 构造单组输入，独立复述 DSC 的面键、滑轨和成功目标映射。
RhythmGroup Group(double hit, std::initializer_list<int> kinds) {
  RhythmGroup g;
  g.spawn = hit - 1;
  g.hit = hit;
  for (int k : kinds) {
    int lane = k >= 18 && k <= 21 ? k - 18 : k % 4;
    if (k == 12 || k == 15 || k == 23)
      lane = 4;
    if (k == 13 || k == 16 || k == 24)
      lane = 5;
    g.notes.push_back({k, lane});
  }
  return g;
}

// 构造允许生命归零后继续的 EASY 测试局，便于隔离各组的计分行为。
RhythmGame Game(std::vector<RhythmGroup> groups) {
  return RhythmGame(RhythmChart{std::move(groups)}, 0, true);
}

// 26D021 先比较特殊目标和组原码，再由 26D046 把四押 0/1 映成 17/18。
// 这里只验证本地候选信号，不将其误作已切换的场次或已播出的音效。
void BranchTests() {
  auto chord = Game({Group(1, {0}), Group(2, {18, 21, 20, 19}), Group(3, {23}),
                     Group(4, {0})});
  Check(chord.BranchGroup() == 1 && !chord.BranchSuccess() &&
            !chord.FirstBranchHit() &&
            !std::isfinite(chord.BranchSuccessTime()),
        "initial branch signal");
  chord.Advance(1, 1, 1);
  chord.Advance(2, 13, 13);
  Check(!chord.BranchSuccess() && chord.hit_mask == 13,
        "incomplete special chord activated branch");
  chord.Advance(2.05, 2, 15);
  const auto* first = chord.FirstBranchHit();
  Check(chord.BranchSuccess() && chord.last_code == 18 && first &&
            first->group == 1 && first->code == 1 && first->time == 2.05 &&
            chord.BranchSuccessTime() == 2.05,
        "four-button FINE signal");
  chord.Advance(3, 16, 16);
  chord.Finish();
  Check(chord.BranchSuccessTime() == 2.05 && chord.counts[5] == 1,
        "branch flag lost after a later miss");
  for (int kind : {18, 19, 20, 21, 23, 24}) {
    const auto target = Group(1, {kind});
    const auto bit = target.Mask();
    auto hit = Game({target});
    hit.Advance(.99, bit, bit);
    Check(hit.BranchSuccess() && hit.BranchSuccessTime() == .99 &&
              hit.FirstBranchHit()->code == 0,
          "valid success target did not produce a signal");
    auto miss = Game({target});
    miss.Finish();
    Check(!miss.BranchSuccess(), "timeout activated special target");
    auto wrong = Game({target});
    int other = kind >= 23 ? 48 ^ bit : 15 ^ bit;
    wrong.Advance(1, other, other);
    wrong.Finish();
    Check(!wrong.BranchSuccess(), "wrong key activated special target");
  }
  for (double time : {1.09, 1.12}) {
    auto late = Game({Group(1, {18})});
    late.Advance(time, 1, 1);
    Check(!late.BranchSuccess(), "SAFE/SAD activated special target");
  }
  auto mixed = Game({Group(1, {18, 1})});
  mixed.Advance(1, 3, 3);
  Check(!mixed.BranchGroup() && !mixed.BranchSuccess(),
        "unverified mixed branch group was inferred");
}

// 结果百分比按全曲可判定组数独立舍入。双滑基础与 HOLD 分项可能重叠，显示时禁止再次求和。
void ResultRowTests() {
  auto combined = Game(
      {Group(1, {4, 5}), Group(2, {12, 12}), Group(3, {0}), Group(4, {1})});
  combined.Advance(1, 3, 3);
  combined.Advance(2, 16, 16);
  combined.Advance(3, 2, 2);
  combined.Finish();
  auto rows = combined.ResultRows();
  Check(combined.HasSlides() && combined.hold_score == 1200 &&
            rows.multi_hold == 3200 && combined.slide_score == 1000 &&
            combined.score == 3450,
        "overlapping MULTI/HOLD/SLIDE display");
  Check(rows.count == std::array<int, 5>{2, 0, 0, 0, 2} &&
            rows.percent == std::array<int, 5>{5000, 0, 0, 0, 5000},
        "combined WRONG and WORST board row");
  Check(combined.ResultCounts(true)[0] == 3 &&
            combined.ResultCounts(false)[0] == 2,
        "board rows replaced the raw result buckets");
  // C# RhythmResult.Statistics 明确引用 433 / 443 显示为 97.74%。
  auto played = Game(std::vector<RhythmGroup>(443, Group(1, {0})));
  played.counts[0] = 433;
  Check(played.ResultRows().percent[0] == 9774,
        "percentage counted only played groups");
  // 原版 306s 的五档统计同时覆盖进位、舍去和合并错键。
  auto observed = Game(std::vector<RhythmGroup>(649, Group(1, {0})));
  observed.counts = {58, 52, 14, 6, 10, 20};
  Check(observed.ResultRows().percent ==
            std::array<int, 5>{894, 801, 216, 92, 462},
        "per-row percentages disagree with the original results screen");
  // 提前失败要在 30 秒的保护期之后触发。
  RhythmGame failed(RhythmChart{std::vector<RhythmGroup>(443, Group(31, {0}))},
                    3, false);
  failed.Finish();
  Check(failed.failed && failed.next == 6 &&
            failed.ResultRows().percent[4] == 135,
        "early failure rescaled the missed percentage");
  Check(Game({}).ResultRows().percent == std::array<int, 5>{},
        "empty chart percentage");
}

// 对照 246250 的整数分支、单精度乘除次序，以及到达或超过基准时的钳位。
void ClearLineTests() {
  RhythmGame play(RhythmChart{}, 2, true);
  Check(play.CurrentClearLine() == 0.f, "empty chart clear line");
  play.border_basis = 1000;
  play.border_points = 250;
  Check(play.CurrentClearLine() == 15.f, "quarter clear line");
  for (int points : {1000, 1100}) {
    play.border_points = points;
    Check(play.CurrentClearLine() == 60.f, "saturated clear line");
  }
  // 7 个单键首组的动态线。若先除后乘则结果比参考值高一个单精度间距。
  RhythmGame seven(RhythmChart{std::vector<RhythmGroup>(7, Group(1, {0}))}, 2,
                   true);
  seven.Advance(1, 1, 1);
  Check(seven.border_points == 500 && seven.border_basis == 3500 &&
            seven.CurrentClearLine() == 8.5714282989501953125f &&
            seven.CurrentClearLine() !=
                seven.BorderProgress() * seven.ClearLine(),
        "clear line must multiply before dividing");
}

// 预扫与实战的 CHANCE 计数独立。窗口外的纯续点仍需累计基础分。
void RateTests() {
  auto first = Group(1, {0});
  auto second = Group(2, {0});
  first.bonus = second.bonus = true;
  first.flags = 1;
  RhythmGame game(RhythmChart{{first, second}}, 0, false);
  Check(game.reference_score == 1010 && game.border_basis == 1010,
        "first scan must skip flagged CHANCE increments");
  game.Advance(1, 1, 1);
  Check(game.border_points == 500 && game.bonus_score == 10 &&
            game.CurrentClearLine() == 15000.f / 1010,
        "flagged group separates score and dynamic line");
  game.Advance(2, 1, 1);
  Check(game.border_points == 1010 && game.bonus_score == 30 &&
            game.CurrentClearLine() == 30,
        "flagged group must not advance the reference counter");
  game.reference_score = 255000;
  game.score = 163710;
  Check(game.PackedAccuracy() == 6419, "float32 achievement before truncation");
  game.reference_score = 100000;
  game.score = 101250;
  game.hold_score = 1250;
  Check(game.PackedAccuracy() == 10500, "EASY HOLD cap");
  game.chain_bonus = game.score;
  Check(game.PackedAccuracy() == 500, "clamp negative ordinary score to zero");
}

// 首段临界值、异键追加与同押首键重按均按分组提交顺序驱动。
void HoldThresholdTests() {
  auto initial = Game({Group(0, {4})});
  initial.Advance(0, 1, 1);
  initial.Advance(10. / 60, 0, 1);
  Check(!initial.hold_score && !initial.HoldVisual().mask,
        "first ten HOLD ticks must remain invisible and unpaid");
  initial.Advance(11. / 60, 0, 1);
  Check(initial.hold_score == 110 && initial.HoldVisual().mask == 1,
        "first paid tick must backfill from the beginning");
  auto added = Game({Group(0, {4}), Group(.15, {5}), Group(.3, {4, 5})});
  added.Advance(0, 1, 1);
  added.Advance(.15, 2, 3);
  Check(!added.hold_score && added.HoldVisual().added && added.hold_mask == 3,
        "short initial HOLD must not pay when extended");
  added.Advance(.3, 1, 3);
  Check(added.hold_score == 180 && !added.hold_mask && added.next == 2 &&
            added.HoldVisual().end == .3,
        "partial chord must release an overlapping HOLD before completion");
  added.Advance(.31, 2, 3);
  Check(added.hold_origin == 180 && !added.HoldVisual().added &&
            added.hold_mask == 3 && added.HoldSince() == .31,
        "new HOLD starts only when the chord completes");
}

// 逐项复算 score/examples.csv 的 mixed 样例，外加两个奖励计数器达到上限后的状态。
void BonusTests() {
  auto mixed = Group(1, {15, 0});
  mixed.continuation = mixed.bonus = true;
  auto play = Game({mixed});
  play.combo = 9;
  play.hold_score = play.score = 20;  // 样例指定判定前已计入 20 分 HOLD。
  play.Advance(1, 17, 17);
  Check(play.score == 1090 && play.multi_score + play.hold_score == 1020 &&
            play.slide_score == 1010 && play.combo == 10 &&
            play.last_code == 9 && play.counts[0] == 1 &&
            play.bonus_score == 10 && play.chain_bonus == 10 &&
            play.combo_bonus == 50 && play.JudgementCount() == 1,
        "mixed slide must also count as an ordinary double");
  Check(play.chance_award.points == 10 && play.slide_award.points == 10 &&
            play.reference_score == 1010 && play.Grade() == "PERFECT",
        "mixed slide awards or grade");

  std::vector<RhythmGroup> notes;
  for (int i = 0; i < 55; ++i) {
    auto& n = notes.emplace_back(Group(i, {0}));
    n.bonus = true;
  }
  auto chance = RhythmGame::Replay(RhythmChart{std::move(notes)}, 0);
  Check(chance.bonus_score == 15250 && chance.chance_award.points == 500 &&
            RhythmScoreProbe::BonusCounters(chance).second == 50,
        "CHANCE counter did not saturate");
  std::vector<RhythmGroup> slides;
  for (int i = 0; i <= 55; ++i) {
    auto& n = slides.emplace_back(Group(i, {15}));
    n.chain_head = i == 0;
    n.continuation = i > 0;
    n.chain_end = i == 55;
  }
  auto chain = RhythmGame::Replay(RhythmChart{std::move(slides)}, 0);
  Check(chain.chain_bonus == 16250 && chain.slide_award.points == 1500 &&
            RhythmScoreProbe::BonusCounters(chain).first == 50 &&
            chain.combo == 1 && chain.JudgementCount() == 1 &&
            chain.Accuracy() == 100.,
        "chain counter or cap");
}

// 使用合成谱逐项控制输入时间、按住状态和生命，覆盖慢帧追赶及重复采样。
void ScoringTests() {
  constexpr int correct[] = {500, 300, 100, 50}, wrong[] = {250, 150, 50, 30};
  constexpr float bounds[] = {.030f, .070f, .100f, .130f};
  for (int i = 0; i < 4; ++i) {
    for (int sign : {-1, 1}) {
      auto tap = Game({Group(0, {0})});
      tap.Advance(sign * bounds[i], 1, 1);
      Check(tap.score == correct[i] && tap.counts[i] == 1,
            "inclusive boundary");
      auto bad = Game({Group(0, {0})});
      bad.Advance(sign * bounds[i], 3, 3);
      Check(bad.score == wrong[i] && bad.counts[4] == 1, "wrong key boundary");
      auto outside = Game({Group(0, {0})});
      outside.Advance(sign * std::nextafter(bounds[i], 1.f), 1, 1);
      Check(i < 3      ? outside.counts[i + 1] == 1
            : sign < 0 ? outside.next == 0
                       : outside.counts[5] == 1,
            "outside boundary");
    }
  }
  auto fine = Game({Group(1, {0})});
  fine.Advance(1.045, 1, 1);
  fine.Finish();
  Check(fine.Accuracy() == 60 && fine.Grade() == "PERFECT",
        "perfect outranks percentage");
  auto chord =
      Game({Group(1, {0, 1}), Group(2, {1, 2}), Group(3, {0, 1, 2, 3})});
  chord.Advance(1, 1, 1);
  Check(chord.next == 0 && chord.hit_mask == 1 && chord.score == 0,
        "partial chord");
  chord.Advance(1.045, 2, 3);
  Check(chord.counts[1] == 1 && chord.score == 600 && chord.combo == 1 &&
            std::abs(chord.last_error - 45) < .001,
        "worst chord member");
  chord.Advance(2, 3, 3);
  Check(chord.counts[4] == 1 && chord.score == 850 && chord.combo == 0,
        "wrong chord");
  chord.Advance(3, 15, 15);
  Check(chord.score == 2850 && chord.max_combo == 1, "four notes");
  Check(chord.history.size() == 4 && chord.history[0].judge.empty() &&
            chord.history[1].first == 0 && chord.history[1].end == 1 &&
            chord.history[1].judge == "FINE" &&
            std::abs(chord.history[1].error - 45.) < .001,
        "chord history preserves partial and resolved edges");
  Check(chord.history[0].code == 21 && chord.history[1].code == 10 &&
            chord.history[2].code == 4 && chord.history[3].code == 17,
        "partial, double FINE, WRONG01 and quadruple COOL codes");
  auto tied = Game({Group(1, {3, 0, 1})});
  tied.Advance(.95, 1, 1);
  tied.Advance(1, 2, 3);
  tied.Advance(1.04, 8, 11);
  Check(tied.last_code == 14 && std::abs(tied.last_error - 40) < .001 &&
            std::abs(tied.history.back().error - 40) < .001,
        "tied worst grade uses chart order, not order of input or lane index");
  auto four = Game({Group(1, {0, 1, 2, 3})});
  four.combo = 9;
  four.life = 255;
  four.Advance(1, 15, 15);
  Check(four.score == 2060 && four.combo_bonus == 50 && four.life_bonus == 10 &&
            four.multi_score == 2000,
        "quadruple COOL at full life pays once per group");
  auto fill = Game({Group(1, {0}), Group(2, {0})});
  fill.life = 254;
  fill.Advance(1, 1, 1);
  Check(fill.life == 255 && fill.life_bonus == 0,
        "newly full life earns no immediate bonus");
  fill.Advance(2, 1, 1);
  Check(fill.life_bonus == 10 && fill.score == 1010,
        "full life awarded on the following COOL");
  auto misses = Game({Group(1, {0}), Group(2, {0}), Group(3, {0}),
                      Group(4, {0}), Group(5, {0})});
  misses.Advance(1, 2, 2);
  misses.Advance(2.05, 2, 2);
  misses.Advance(3.08, 2, 2);
  misses.Advance(4.11, 2, 2);
  misses.Finish();
  Check(misses.counts[4] == 4 && misses.counts[5] == 1 &&
            misses.ResultCounts(true) == std::array<int, 5>{1, 1, 1, 1, 1} &&
            misses.ResultCounts(false) == std::array<int, 5>{0, 0, 0, 0, 1},
        "four WRONG bands and WORST in both result rows");
  RhythmGame hard(RhythmChart{{Group(1, {0}), Group(2, {0})}}, 2, false);
  Check(!hard.VpGrade(), "unfinished play cannot earn VP");
  hard.Advance(1.05, 1, 1);
  hard.Advance(2.08, 1, 1);
  hard.Finish();
  Check(hard.VpGrade() == -1, "below clear threshold uses not_clear");
  for (bool practice : {false, true}) {
    RhythmGame missed(RhythmChart{{Group(1, {0})}}, 2, practice, true);
    missed.Finish();
    missed.Finish();
    Check(missed.VpGrade() == (practice ? std::nullopt : std::optional{-1}),
          "no-fail full play earns base VP but practice earns none");
  }
  Check(hard.PackedAccuracy() == 4000 && hard.Grade() == "STANDARD" &&
            !hard.Cleared(),
        "HARD 40 percent is STANDARD but below the 60 percent clear line");
  RhythmGame clear(RhythmChart{{Group(1, {0}), Group(2, {0})}}, 2, false);
  clear.Advance(1, 1, 1);
  clear.Advance(2.08, 1, 1);
  clear.Finish();
  Check(clear.PackedAccuracy() == 6000 && clear.Grade() == "STANDARD" &&
            clear.Cleared(),
        "HARD exactly at 60 percent clears");
  Reject([] { Game({Group(1, {0, 1, 2, 3, 0})}); }, "unencodable group size");
  auto inputs = Game({Group(1, {0}), Group(2, {0})});
  inputs.Advance(.25, 1, 1, 1, 1);
  inputs.Advance(.3, 1, 1, 64, 65);
  inputs.Advance(.35, 0, 1, 0, 64);
  inputs.Advance(.45, 0, 1, 0, 64);
  Check(inputs.history.size() == 3 && inputs.history[1].pressed_keys == 64 &&
            inputs.history[2].released_keys == 1 && inputs.history[2].held == 1,
        "two physical keys on one lane, ignore idle ticks");
  inputs.Advance(3.5, 0, 1, 0, 64);
  Check(inputs.history.back().first == 0 && inputs.history.back().end == 2 &&
            inputs.history.back().judge == "WORST" &&
            std::isnan(inputs.history.back().error) &&
            !inputs.history.back().Edge(),
        "timeout range excludes synthetic error");
  for (int i = 0; i < 200; ++i)
    inputs.Advance(4. + i, i & 1, i & 1);
  Check(inputs.history.size() == RhythmGame::kHistoryLimit &&
            inputs.history.front().time == 76 &&
            inputs.history.back().time == 203,
        "bounded input trace");

  auto hold = Game({Group(1, {4}), Group(3, {5})});
  hold.Advance(1, 1, 1);
  hold.Advance(3, 2, 3);
  Check(hold.hold_score == 1200 && hold.hold_mask == 3, "HOLD addition");
  hold.Advance(8, 0, 0);
  hold.Advance(10, 0, 0);
  Check(hold.hold_score == 10200 && hold.hold_mask == 0,
        "five second MAX once");
  Check(hold.hold_origin == 0 && hold.HoldSince() == 3 &&
            hold.max_award == 3000 && hold.max_award_time == 8,
        "hold display state is independent of redraw cadence");
  auto release = Game({Group(1, {4, 5})});
  release.Advance(1, 3, 3);
  release.Advance(1.5, 0, 2);
  release.Advance(8, 0, 2);
  Check(release.hold_score == 600 && release.hold_mask == 0,
        "release one HOLD key");

  // 跳过 30 秒保护期。EXTREME 五次漏击后仅余 2 点生命，35.38 秒的下次漏击
  // 或延后结算的滑动 WRONG01 足以结束本局，不能提前发放 MAX。
  for (bool wrong_slide : {false, true}) {
    RhythmChart chart;
    for (int i = 0; i < 5; ++i)
      chart.groups.push_back(Group(30 + i, {1}));
    chart.groups.push_back(Group(35, {4}));
    chart.groups.push_back(Group(35.25, {wrong_slide ? 12 : 2}));
    chart.groups.push_back(Group(36, {3}));
    RhythmGame slow(chart, 3, false), fine_steps(chart, 3, false);
    for (auto* play : {&slow, &fine_steps}) {
      play->Advance(35, 1, 1);
      Check(play->life == 4 && play->hold_mask == 1,
            "HOLD before a lethal timeout");
      if (wrong_slide)
        play->Advance(35.25, 32, 33);
    }
    for (int i = 16; i <= 60; ++i)
      fine_steps.Advance(35 + i / 60., 0, 1);
    slow.Advance(41, 0, 0);
    Check(slow.failed && slow.finished && slow.next == 7 && !slow.hold_mask &&
              !slow.max_award && slow.hold_score == 230 &&
              slow.score == (wrong_slide ? 980 : 730) &&
              slow.last_code == (wrong_slide ? 4 : 8) &&
              std::abs(slow.last_hit - 35.38) < 1e-8,
          "late sample cannot pay HOLD beyond a fatal timeout");
    Check(slow.hold_score == fine_steps.hold_score &&
              slow.score == fine_steps.score &&
              slow.code_counts == fine_steps.code_counts &&
              slow.life == fine_steps.life,
          "fatal HOLD settlement must be independent of update cadence");
    RhythmGame practice(chart, 3, true);
    practice.Advance(35, 1, 1);
    practice.Advance(41, 0, 0);
    Check(!practice.failed && practice.life == 0 &&
              practice.hold_score == 4500 && practice.max_award == 1500 &&
              practice.next == 8,
          "practice HOLD can survive zero life");
  }
  auto restart = Game({Group(0, {4}), Group(1, {4, 5})});
  restart.Advance(.09, 1, 1);
  restart.Advance(1, 3, 3);
  Check(restart.hold_score == 550 && restart.hold_mask == 3 &&
            restart.hold_origin == 550 && restart.HoldSince() == 1 &&
            !restart.HoldVisual().mask,
        "retrigger settles the old segment then starts a fresh pair");
  auto extension = Game({Group(0, {4}), Group(2, {5})});
  extension.Advance(.09, 1, 1);
  extension.Advance(1, 0, 1);
  Check(extension.hold_mask == 1 && extension.HoldSince() == .09 &&
            extension.hold_score == 550,
        "SAFE starts HOLD and preserves the original segment");
  extension.Advance(2.11, 2, 3);
  Check(extension.hold_mask == 3 && extension.HoldSince() == 2.11 &&
            extension.hold_score == 1210,
        "SAD can extend a non-overlapping HOLD");
  extension.Advance(7.11, 0, 0);
  Check(extension.hold_score == 10210 && extension.max_award == 3000,
        "extended HOLD one MAX payment");

  // 普通按键和常规滑动按实际输入发声，包括空按和错键。无输入的漏键不发声。
  using Cue = RhythmCue;
  using Cues = std::vector<Cue>;
  auto buttons = Game({Group(1, {0}), Group(2, {1})});
  buttons.Advance(.5, 2, 2);
  Check(buttons.Cues() == Cues{Cue::kButton}, "empty button press");
  buttons.Advance(1, 1, 1);
  Check(buttons.Cues() == Cues{Cue::kButton}, "tap input");
  buttons.Advance(2.3, 0, 0);
  Check(buttons.Cues().empty(), "button timeout must be silent");
  auto slides = Game({Group(1, {12, 12}), Group(2, {12, 13}), Group(3, {12})});
  slides.Advance(1.06, 16, 16);
  Check(slides.Cues() == Cues{Cue::kSlide}, "single input on duplicate slide");
  slides.Advance(2.08, 48, 48);
  Check(slides.slide_score == 1600 && slides.combo == 2,
        "duplicate and opposite directions");
  slides.Advance(3, 32, 32);
  Check(slides.Cues() == Cues{Cue::kSlide}, "reverse slide input");
  slides.Advance(3.2, 0, 0);
  Check(slides.Cues().empty(), "fallback cannot repeat slide input");
  Check(slides.counts[4] == 1 && slides.slide_score == 1850, "slide fallback");
  auto reversed = Game({Group(1, {12}), Group(2, {13})});
  reversed.Advance(.89, 32, 32);
  reversed.Advance(1.14, 0, 0);
  Check(reversed.last_code == 5 && reversed.slide_score == 150,
        "outer slide WRONG02 fallback");
  reversed.Advance(1.95, 16, 16);
  reversed.Advance(2, 32, 32);
  Check(reversed.last_code == 0 && reversed.score == 650,
        "later slide input replaces pending fallback");

  std::vector<RhythmGroup> trace;
  for (int i = 0; i < 5; ++i) {
    auto& g = trace.emplace_back(Group(1 + i * .05, {15}));
    g.chain_head = i == 0;
    g.continuation = i > 0;
    g.chain_end = i == 4;
  }
  auto chain = Game(trace);
  chain.Advance(.92, 16, 16);
  Check(chain.next == 0 && chain.Cues().empty(), "early direction");
  chain.Advance(1.3, 0, 0);
  // 首点提前按住，直至慢帧跨过整条连滑才结算。事件按实际判定次序返回一次。
  Check(chain.Cues() == Cues{Cue::kChainFirst, Cue::kChainSub, Cue::kChainSub,
                             Cue::kChainSub, Cue::kChainSuccess},
        "complete chain cues across slow frame");
  chain.Advance(1.3, 0, 0);
  Check(chain.Cues().empty(), "repeat sampling must not replay cues");
  Check(chain.score == 3600 && chain.chain_bonus == 1100 && chain.combo == 1 &&
            chain.counts[0] == 1 && chain.Accuracy() == 100,
        "complete chain across slow frame");
  Check(chain.slide_award.group == 4 && chain.slide_award.points == 1040 &&
            std::abs(chain.slide_award.time - 1.2) < 1.e-7,
        "MAX SLIDE keeps the final point time and amount");
  Check(chain.code_counts[0] == 1 && chain.ResultCounts(true)[0] == 1 &&
            chain.ResultCounts(false)[0] == 1,
        "pure continuations omitted from both result rows");
  auto full_chain = Game(trace);
  full_chain.combo = 49;
  full_chain.life = 255;
  full_chain.Advance(1, 16, 16);
  full_chain.Advance(1.3, 0, 0);
  Check(full_chain.score == 3900 && full_chain.life_bonus == 50 &&
            full_chain.combo == 50 && full_chain.slide_score == 3600,
        "full life reward includes pure chain continuations");
  auto drop = Game(trace);
  drop.Advance(1, 16, 16);
  Check(drop.Cues() == Cues{Cue::kChainFirst},
        "chain head and no generic slide");
  drop.Advance(1.06, 0, 0);
  Check(drop.Cues() == Cues{Cue::kChainSub, Cue::kChainFailure},
        "release after crossing one continuation");
  drop.Advance(1.07, 0, 0);
  Check(drop.Cues().empty(), "only one failure sound per break");
  drop.Advance(1.1, 16, 16);
  Check(drop.Cues() == Cues{Cue::kChainSub}, "picked up a dropped slide");
  drop.Advance(1.3, 0, 0);
  Check(drop.Cues() == Cues{Cue::kChainSub, Cue::kChainSub},
        "broken chain end cannot emit success");
  Check(drop.chain_bonus < 1000 && drop.slide_award.points < 1000,
        "dropped chain");
  auto missed_chain = Game(trace);
  missed_chain.Advance(1.5, 0, 0);
  Check(missed_chain.Cues().empty(), "an untouched chain is silent");
  auto chord_head = Group(1, {15, 0});
  chord_head.chain_head = true;
  auto chord_chain = Game({chord_head, trace[1]});
  chord_chain.Advance(1, 16, 16);
  Check(chord_chain.Cues().empty(), "waiting for the other chord key");
  chord_chain.Advance(1.01, 0, 0);
  chord_chain.Advance(1.02, 1, 1);
  Check(chord_chain.Cues() ==
            Cues{Cue::kChainFirst, Cue::kChainFailure, Cue::kButton},
        "released direction cannot leave a looping head playing");
  auto retry = Game(trace);
  Check(retry.Cues().empty(), "fresh game cannot inherit queued cues");
  retry.Advance(1, 16, 16);
  Check(retry.Cues() == Cues{Cue::kChainFirst}, "retry starts with a new head");
  retry.Advance(1.02, 0, 0);
  Check(retry.Cues() == Cues{Cue::kChainFailure}, "release before first sub");
  retry.Advance(1.5, 0, 0);
  Check(retry.Cues().empty(), "subsequent timeouts do not repeat failure");

  std::vector<RhythmGroup> taps;
  for (int i = 0; i < 10; ++i)
    taps.emplace_back(Group(30 + i, {0}));
  auto missing = Game(taps);
  RhythmGame fail(missing.chart, 3, false);
  fail.Advance(41, 0, 0);
  missing.Advance(41, 0, 0);
  Check(fail.failed && fail.next == 6 && fail.life == 0 && !missing.failed &&
            missing.next == 10,
        "life vs no-fail");
  missing.Finish();
  Check(missing.counts[5] == 10 && missing.score == 0, "no duplicate misses");
}

// 用原始脚本中的已知时刻校验角色位置、动作、手持物及 PV600 片场与相机分支。
void VerifyPlayback(const ChartTimeline& tl) {
  const auto& name = tl.script.name;
  if (name == "pv_004_extreme.dsc") {
    auto before = tl.Place(0, 8.33332), after = tl.Place(0, 8.33333);
    Check(before && std::abs(before->x - .02) < 1e-5 &&
              std::abs(before->y - .01) < 1e-5 &&
              std::abs(before->z + .09) < 1e-5 && after && !after->x &&
              !after->y && !after->z,
          "CHARA_POS_ADJUST reset");
  } else if (name == "pv_005_extreme.dsc") {
    auto motion =
        std::find_if(tl.motions.begin(), tl.motions.end(), [](const auto& m) {
          return m.performer == 0 && std::abs(m.time - 8.43333) < 1e-7;
        });
    Check(motion != tl.motions.end() && motion->index == 1 &&
              std::abs(motion->frame - 506) < .001,
          "SET_PLAYDATA anchor");
    Check(std::abs(tl.end_time - 182.117) < 1e-6 &&
              (tl.script.commands.end() - 2)->op == 11,
          "trailing EFFECT_OFF");
  } else if (name == "pv_020_extreme.dsc") {
    auto moved = tl.Place(0, 25.63333);
    Check(moved && std::abs(moved->y - .0908) < 1e-5, "MIKU_MOVE scale");
  } else if (name == "pv_043_easy.dsc") {
    Check(tl.script.commands.size() == 2873 &&
              (tl.script.commands.end() - 2)->offset == 0xB700 &&
              std::any_of(tl.hand_items.begin(), tl.hand_items.end(),
                          [](const auto& h) {
                            return h.time == 0 && h.performer == 0 &&
                                   h.side == 0 && h.index == 1;
                          }) &&
              std::any_of(tl.faces.begin(), tl.faces.end(),
                          [](const auto& f) {
                            return f.time == 0 && f.command == 19 &&
                                   f.index == 28 && f.milliseconds == 100;
                          }),
          "hand and mouth parameters");
  } else if (name == "pv_064_extreme.dsc") {
    Check(tl.script.MusicTick(tl.branch) == 386600 &&
              std::abs(tl.motions.at(0).time + 3.866) < 1e-6,
          "MUSIC_PLAY pre-roll");
    float near_plane = .05f, fov = .7f;
    tl.ApplyLens(64.1, near_plane, fov);
    Check(std::abs(near_plane - 1.135f) < 1e-5f && fov == .7f,
          "NEAR_CLIP changed FOV");
    tl.ApplyLens(68.1, near_plane, fov);
    Check(near_plane == .05f, "NEAR_CLIP release");
  } else if (name == "pv_210_extreme.dsc") {
    Check(tl.UsesEdit(0, &tl.cameras.at(0)) &&
              !tl.UsesEdit(3.18333, &tl.cameras.at(1)),
          "mixed camera order");
  } else if (name == "pv_254_extreme.dsc") {
    Check(std::abs(tl.ActorAlpha(0, 212.375) - .495) < .002,
          "CHARA_ALPHA midpoint");
  } else if (name == "pv_600_extreme.dsc") {
    int field = -1, camera = -1;
    for (auto f : tl.fields)
      if (f.time <= 164.83333)
        field = f.index;
    for (auto c : tl.cameras)
      if (c.time <= 164.83333)
        camera = c.index;
    Check(field == (tl.branch == 1 ? 72 : 82) && camera == tl.branch,
          "PV600 branches");
  }
}

// 同刻事件批量推进后，逐一核对本刻及前 10 微秒对应的最后一条有效 DSC 指令。
void VerifyCursor(const DscScript& script, int branch) {
  int origin = script.MusicTick(branch), last = -1;
  const auto& commands = script.commands;
  for (std::size_t i = 0; i < commands.size();) {
    auto tick = commands[i].tick;
    int previous = last;
    do {
      if (commands[i].Enabled(branch))
        last = static_cast<int>(i);
      ++i;
    } while (i < commands.size() && commands[i].tick == tick);
    if (tick)
      Check(script.LastAt((double(*tick) - origin) / 100000, branch) == last &&
                script.LastAt((double(*tick) - origin - 1) / 100000, branch) ==
                    previous,
            "DSC cursor at command or preceding tick");
  }
}

// clock/music.csv 使用脚本秒。播放器以 MUSIC_PLAY 为零，保留倒计时内提前生成的目标。
void VerifyClock081(const DscScript& script, int branch,
                    const RhythmChart& chart) {
  auto target = std::find_if(
      script.commands.begin(), script.commands.end(),
      [branch](const DscCommand& c) { return c.op == 6 && c.Enabled(branch); });
  const int music = script.MusicTick(branch);
  Check(target != script.commands.end() && target->tick == 194181 &&
            music == 256700,
        "PV081 raw clock");
  auto& first = chart.groups.at(0);
  Check(std::llround(first.spawn * 1e5) == -62519 &&
            std::llround(first.hit * 1e5) == 155581 &&
            std::llround(first.hit * 1e5) + music == 412281 &&
            std::llround((first.hit - first.spawn) * 1e9) == 2181000000LL,
        "PV081 audio clock and flight");
  RhythmGame play(chart, 3, true);
  play.Advance(first.spawn, 0, 0);
  play.Advance(0, 0, 0);
  Check(play.next == 0, "PV081 countdown consumed the first target");
  play.Advance(first.hit, first.Mask(), first.Mask());
  int points = play.score;
  // 暂停恢复时可能在相同时间再次采样全松开状态。下一组应继续等待命中。
  play.Advance(first.hit, 0, 0);
  play.Advance(first.hit + 1. / 60, 0, 0);
  Check(points > 0 && play.next == 1 && play.counts[0] == 1 &&
            play.score == points,
        "PV081 repeated sample settled the first target twice");
}

// score/pv043.csv 仅比较基础分和普通连击。第 336 组采用表中给定的 WRONG01 判定，
// 不从已知判定反推具体的手柄输入。
void VerifyWrong043(const RhythmChart& chart) {
  const auto& chord = chart.groups.at(335);
  Check(chart.groups.size() == 620 && chart.targets == 632 &&
            chord.Mask() == 15 && chord.notes.size() == 4 &&
            chord.notes[0].kind == 0 && chord.notes[1].kind == 3 &&
            chord.notes[2].kind == 2 && chord.notes[3].kind == 1,
        "PV043 group 336 identity");
  RhythmGame ideal(chart, 2, false), wrong(chart, 2, false);
  auto subtotal = [](const RhythmGame& g) {
    return g.score - g.life_bonus - g.hold_score - g.chain_bonus -
           g.bonus_score;
  };
  for (std::size_t i = 0; i < chart.groups.size(); ++i) {
    const auto& g = chart.groups[i];
    for (auto* play : {&ideal, &wrong}) {
      if (i == 335 && play == &wrong)
        RhythmScoreProbe::Wrong01(*play);
      else
        play->Advance(g.hit, g.Mask(), g.Mask());
      play->Advance(g.hit, 0, 0);
      Check(play->next == i + 1, "PV043 target group order");
    }
    int delta = subtotal(ideal) - subtotal(wrong);
    switch (i + 1) {
      case 335:
        Check(delta == 0 && subtotal(ideal) == 246500,
              "PV043 subtotal before chord");
        break;
      case 336:
        Check(delta == 2000 && wrong.combo == 0 && wrong.counts[4] == 1 &&
                  ideal.combo_bonus - wrong.combo_bonus == 250,
              "PV043 WRONG01 four-button award");
        break;
      case 337:
        Check(delta == 2250 && wrong.combo == 1, "PV043 post-miss combo");
        break;
      case 384:
        Check(delta == 9200 && wrong.combo == 48, "PV043 remaining combo loss");
        break;
      case 385:
        Check(delta == 9250 && wrong.combo == 49, "PV043 final combo loss");
        break;
      case 386:
        Check(delta == 9250 && wrong.combo == 50, "PV043 combo cap restored");
        break;
    }
  }
  int lost_combo = ideal.combo_bonus - wrong.combo_bonus;
  int lost_total = subtotal(ideal) - subtotal(wrong);
  Check(subtotal(ideal) == 463750 && subtotal(wrong) == 454500 &&
            lost_total == 9250 && lost_combo == 7500 &&
            lost_total - lost_combo == 1750,
        "PV043 base plus combo difference");
}

// 汇总理想输入回放的结算不变量，并对照部分实谱记录的累计值。
void VerifyReplay(const RhythmGame& replay, std::string_view name) {
  int counted = 0, tail = 0, extra = 0;
  int theoretical = 0, section = 0, full_section = 0, actual_bonus = 0;
  std::array<int, 21> histogram{};
  constexpr int cool_codes[]{0, 9, 13, 17};
  for (auto& group : replay.chart.groups) {
    theoretical += 500 * static_cast<int>(group.notes.size());
    if (!group.bonus)
      section = full_section = 0;
    if (group.continuation)
      extra += 10 * std::min(50, ++tail) + (group.chain_end ? 1000 : 0);
    else {
      ++histogram[cool_codes[group.notes.size() - 1]];
      ++counted;
      theoretical += std::min(5, counted / 10) * 50;
      if (group.bonus) {
        actual_bonus += std::min(50, ++full_section) * 10;
        if (!(group.flags & 1))
          theoretical += std::min(50, ++section) * 10;
      }
      tail = 0;
    }
  }
  if (!counted)
    return;
  Check(replay.next == replay.chart.groups.size() && !replay.failed &&
            replay.Grade() == "PERFECT" && replay.counts[0] == counted &&
            replay.combo == counted && replay.max_combo == counted &&
            replay.hold_score == 0 && replay.chain_bonus == extra &&
            replay.reference_score == theoretical &&
            replay.border_points == theoretical &&
            replay.bonus_score == actual_bonus &&
            replay.score == replay.chart.targets * 500 + replay.combo_bonus +
                                actual_bonus + replay.life_bonus + extra,
        "ideal replay");
  Check(replay.Cleared() && replay.code_counts == histogram &&
            replay.ResultCounts(true) ==
                std::array<int, 5>{counted, 0, 0, 0, 0} &&
            replay.ResultCounts(false) == replay.ResultCounts(true),
        "ideal judgement code histogram");
  if (name == "pv_832_easy.dsc") {
    Check(replay.max_combo == 199 && replay.score == 159240 &&
              replay.life_bonus == 990 && replay.bonus_score == 16250,
          "PV832 EASY");
    // gameplay/README.md 的首组命中时刻为 2.81194 秒，采样晚 45 毫秒。
    RhythmGame fine(replay.chart, 0, false), extra_key(replay.chart, 0, false);
    fine.Advance(2.85694, 2, 2);
    extra_key.Advance(2.85694, 3, 3);
    Check(fine.last_code == 1 && fine.score == 300 && fine.combo == 1 &&
              std::abs(fine.last_error - 45) < .001 &&
              extra_key.last_code == 5 && extra_key.score == 150 &&
              extra_key.combo == 0,
          "PV832 FINE vs WRONG02");
  } else if (name == "pv_043_hard.dsc") {
    Check(replay.max_combo == 620 && replay.combo_bonus == 147750 &&
              replay.score - replay.life_bonus - replay.bonus_score -
                      replay.hold_score ==
                  463750,
          "PV043 HARD");
  } else if (name == "pv_832_extreme.dsc") {
    Check(replay.counts[0] == 459 && replay.chain_bonus >= 33000 &&
              replay.Accuracy() >= 100,
          "PV832 EXTREME");
    // 首段右连滑为第 5–9 组。第一个续点后松开，其余三个续点在同一慢帧内超时。
    RhythmGame drop(replay.chart, 3, false);
    for (auto t : {2.57757, 2.81194, 3.04632, 3.28069}) {
      drop.Advance(t, 1, 1);
      drop.Advance(t, 0, 0);
    }
    drop.Advance(3.51507, 32, 32);
    drop.Advance(3.60, 0, 0);
    drop.Advance(3.94, 0, 0);
    Check(drop.next == 9 && drop.combo == 5 && drop.life == 137 &&
              drop.score == 3010 && drop.chain_bonus == 10 &&
              drop.slide_score == 1010 && drop.counts[5] == 0 &&
              drop.history.back().code == 21,
          "PV832 missed tails preserve ordinary combo and stats");
    drop.Advance(4.45257, 2, 2);
    Check(drop.next == 10 && drop.combo == 6 && drop.score == 3510,
          "PV832 first ordinary key after a broken chain");
  } else if (name == "pv_413_hard.dsc") {
    RhythmGame safety(replay.chart, 2, true);
    Check(safety.border_basis == 330000 && safety.ClearLine() == 60 &&
              safety.BorderProgress() == 0,
          "HARD border basis");
    auto first = safety.chart.groups.front();
    safety.Advance(first.hit, first.Mask(), first.Mask());
    Check(safety.border_points == 500 &&
              safety.CurrentClearLine() == 0.09090909361839294f,
          "PV413 HARD first dynamic clear line");
    safety = RhythmGame(replay.chart, 2, true);
    safety.Advance(3.977766, 0, 0);
    Check(safety.life == 76 && safety.SafetyAt(3.977766),
          "HARD protected life");
    safety.Advance(22.778475, 0, 0);
    Check(safety.life == 76 && safety.SafetyAt(29.999) && !safety.SafetyAt(30),
          "HARD safety window");
    safety.Advance(64.596031, 0, 0);
    Check(safety.life == 0 && !safety.failed && safety.BorderProgress() > 0 &&
              safety.BorderProgress() < 1,
          "HARD insured playback");
    safety.Finish();
    Check(safety.BorderProgress() == 1 &&
              std::size_t(safety.counts[5]) == safety.chart.groups.size(),
          "HARD all groups accounted for");
  }
}

using Counts = std::array<int, 14>;

// 返回顺序与 charts.csv 的第 8–21 列一致，区分按键个数与同一时刻的组数。
Counts Count(const RhythmChart& chart) {
  Counts values{chart.targets, static_cast<int>(chart.groups.size())};
  double last = -std::numeric_limits<double>::infinity();
  int chains = 0;
  for (const auto& g : chart.groups) {
    Check(g.hit > g.spawn && g.hit >= last && std::isfinite(g.hit),
          "invalid target timing");
    last = g.hit;
    ++values.at(1 + g.notes.size());
    ++values[g.from_bar ? 7 : 6];
    if (g.flags)
      ++values[9];
    int linked = 0;
    for (auto& n : g.notes) {
      if (n.Hold())
        ++values[10];
      if (n.Chain())
        ++linked;
    }
    if (g.chain_head) {
      ++values[11];
      ++chains;
    }
    if (g.continuation)
      ++values[12];
    if (g.chain_end)
      --chains;
    if (linked && std::size_t(linked) < g.notes.size())
      ++values[13];
    Check(chains >= 0 && chains <= 1, "unbalanced chain");
  }
  Check(chains == 0, "missing chain end");
  return values;
}

using Row = std::vector<std::string>;
using Csv = std::multimap<std::string, Row>;

// 按原始行序读取未加引号的前 fields 列。target_args 中的带引号元组不在比对范围内。
// 实机采样依赖原始顺序，不能按字符串形式的采样编号排序。
void VisitCsv(const fs::path& file, int fields, const auto& visit) {
  std::ifstream input(file);
  std::string line;
  if (!std::getline(input, line))
    throw std::runtime_error("Cannot read " + file.string());
  while (std::getline(input, line)) {
    if (line.empty())
      continue;
    std::istringstream stream(line);
    Row row(fields);
    for (auto& value : row)
      if (!std::getline(stream, value, ','))
        throw std::runtime_error("short CSV row");
    visit(std::move(row));
  }
}

// 重复键表示同一测试序列的后续事件，等价键保持插入顺序。
Csv ReadCsv(const fs::path& file, int fields) {
  Csv rows;
  VisitCsv(file, fields, [&](Row row) {
    auto key = row[0];
    rows.emplace(std::move(key), std::move(row));
  });
  return rows;
}

// 普通滑动合并内外各两档。反向输入在超时前仍可纠正，连滑起点只在最内窗开始判定。
void VerifySlideEdge(double remaining, int ordinary_code) {
  const bool inside = ordinary_code < 4;
  for (int direction : {16, 32}) {
    auto slide = Group(0, {direction == 16 ? 12 : 13});
    auto correct = Game({slide});
    correct.Advance(-remaining, direction, direction);
    int expected = inside ? ordinary_code / 2 : ordinary_code;
    Check(correct.last_code == expected, "slide merged timing bands");

    auto opposite = Game({slide});
    int reverse = 48 ^ direction;
    opposite.Advance(-remaining, reverse, reverse);
    if (inside) {
      Check(opposite.last_code == 21 && opposite.score == 0,
            "wrong slide must await correction");
      opposite.Advance(.14, 0, 0);
    }
    Check(opposite.last_code == (inside ? expected + 4 : expected),
          "slide fallback band");

    auto head = Group(0, {direction == 16 ? 15 : 16});
    head.chain_head = true;
    auto chain = Game({head});
    chain.Advance(-remaining, direction, direction);
    if (inside && remaining > .030f) {
      Check(chain.next == 0, "chain triggered before its inner window");
      chain.Advance(0, 0, direction);
    }
    Check(chain.last_code == (inside ? 0 : ordinary_code),
          "chain inner window and timeout");
  }
}

// hold_example 单列累计分，不含起手和追加两组的基础分。用真实按键驱动而不直接改写得分字段。
// 双键在第 5 秒前已量化至最后一档，跨入第 5 秒时只能再发一次 MAX 奖励。
int VerifyHoldExamples(const Csv& rows) {
  auto [first, end] = rows.equal_range("hold_example");
  Check(std::distance(first, end) == 3, "missing HOLD score examples");
  auto play = Game({Group(1, {4}), Group(3, {5})});
  play.Advance(1., 1, 1);
  int subtotal = 0;
  auto verify = [&] {
    const auto& row = (first++)->second;
    auto field = [&](int n) { return std::stoi(row[n]); };
    const int delta = play.hold_score - subtotal;
    Check(delta == field(13) && delta == field(19) &&
              play.hold_score == field(20) &&
              play.ResultRows().multi_hold == field(27) &&
              play.hold_score == field(28) && play.slide_score == field(29),
          "HOLD example subtotal or combined result");
    subtotal = play.hold_score;
  };
  play.Advance(3., 2, 3);
  verify();
  play.Advance(7.999, 0, 3);
  verify();
  play.Advance(8., 0, 3);
  verify();
  play.Advance(8.1, 0, 0);
  Check(play.hold_score == subtotal && play.score == 1000 + subtotal &&
            play.max_award == 3000,
        "HOLD example final award");
  return 3;
}

// 按原表逐行重建可复现的普通、同押、连滑和 CHANCE 序列。
// 未知模式的 override 和内部发布快照开关不进入常规演奏逻辑。
int VerifyScoreExamples(const fs::path& file) {
  auto rows = ReadCsv(file, 31);
  int total = 0;
  constexpr double offsets[]{0, .05, .08, .11};
  for (auto name : {"cool50", "double", "chain", "chance", "mixed"}) {
    auto [first, end] = rows.equal_range(name);
    Check(first != end, "missing score/examples.csv case");
    std::vector<RhythmGroup> groups;
    for (auto i = first; i != end; ++i) {
      const auto& row = i->second;
      auto g = Group(1. + groups.size(), {0});
      if (row[7] == "True") {
        g = row[9] == "True" ? Group(g.hit, {15}) : Group(g.hit, {15, 0});
        g.chain_head = row[8] == "True";
        g.continuation = !g.chain_head;
        g.chain_end = row[10] == "True";
      } else if (row[3] == "2")
        g = Group(g.hit, {0, 1});
      g.bonus = row[5] == "True";
      groups.push_back(std::move(g));
    }
    auto play = Game(std::move(groups));
    play.combo = std::stoi(first->second[2]);
    for (auto i = first; i != end; ++i) {
      const auto& row = i->second;
      auto field = [&](int n) { return std::stoi(row[n]); };
      const int code = field(1);
      const auto& g = play.chart.groups.at(play.next);
      const int old_score = play.score, old_bonus = play.chain_bonus,
                old_combo = play.combo_bonus;
      const int old_chance = play.bonus_score, old_life_bonus = play.life_bonus;
      play.life = field(4);
      play.hold_score += field(13);
      play.score += field(13);
      // 已知输入的目标时间相隔一秒，漏点也只跨过本组。
      if (code == 8)
        play.Advance(g.hit + .14, 0, 0);
      else {
        int keys = code == 5 ? 4 : g.Mask();
        play.Advance(g.hit + offsets[code >= 9 ? 0 : code % 4],
                     g.PureContinuation() ? 0 : keys, keys);
      }
      auto [chain, chance] = RhythmScoreProbe::BonusCounters(play);
      Check(play.score - old_score == field(19) && play.score == field(20) &&
                play.life_bonus - old_life_bonus == field(15) &&
                play.combo_bonus - old_combo == field(16) &&
                play.chain_bonus - old_bonus == field(17) &&
                play.bonus_score - old_chance == field(18) &&
                play.combo == field(21) && play.max_combo == field(22) &&
                chain == field(23) && chance == field(24) &&
                play.multi_score + play.hold_score == field(27) &&
                play.hold_score == field(28) && play.slide_score == field(29),
            std::string("score/examples.csv mismatch: ") + name);
      ++total;
    }
  }
  Check(total == 63, "incomplete score examples");
  return total + VerifyHoldExamples(rows);
}

// 可选逆向资料包含精确单精度位型、21 档原始码和独立于谱面回放的结算样例。
void VerifyJudgeTables(const fs::path& data) {
  auto root = data / "..";
  auto edges = ReadCsv(root / "judge" / "boundaries.csv", 6);
  auto points = ReadCsv(root / "score" / "points.csv", 5);
  auto constants = ReadCsv(data / "constants.csv", 25);
  auto results = ReadCsv(data / "results.csv", 11);
  int examples = VerifyScoreExamples(root / "score" / "examples.csv");
  int tested_codes = 0, tested_results = 0;
  for (const auto& [_, row] : edges) {
    auto bits = static_cast<std::uint32_t>(std::stoul(row[2], nullptr, 16));
    double remaining = std::bit_cast<float>(bits);
    VerifySlideEdge(remaining, std::stoi(row[4]));
    for (int input : {1, 2}) {
      auto tap = Game({Group(0, {0})});
      tap.Advance(-remaining, input, input);
      Check(tap.last_code == std::stoi(row[3 + input]),
            "judge/boundaries.csv timing mismatch");
    }
  }
  for (const auto& [level, stats] : constants) {
    int d = std::stoi(level);
    if (d >= 4)
      continue;  // EX EXTREME shares the EXTREME row.
    for (const auto& [id, row] : points) {
      int code = std::stoi(id);
      int n = code < 9 ? 1 : 2 + (code - 9) / 4;
      int band = code < 9 ? code % 4 : (code - 9) % 4;
      constexpr double errors[]{0, .05, .08, .11};
      auto g = Group(0, {0, 1, 2, 3});
      g.notes.resize(n);
      RhythmGame play(RhythmChart{{g}}, d, false);
      int keys = code >= 4 && code < 8 ? 2 : g.Mask();
      play.Advance(code == 8 ? .14 : errors[band], keys, keys);
      Check(play.last_code == code && play.code_counts.at(code) == 1 &&
                play.score == std::stoi(row[1]) &&
                play.combo == std::stoi(row[2]) &&
                play.life == 127 + std::stoi(stats.at(4 + code)),
            "score or life table mismatch");
      int bucket = std::stoi(row[3]);
      Check(play.ResultCounts(true).at(bucket) == 1 &&
                play.ResultCounts(false).at(bucket) == std::stoi(row[4]),
            "result statistics mismatch");
      ++tested_codes;
    }
  }
  constexpr std::string_view grades[]{"MISSxTAKE", "MISSxTAKE", "STANDARD",
                                      "GREAT",     "EXCELLENT", "PERFECT"};
  for (const auto& [level, row] : results) {
    int d = std::stoi(level);
    // 四档常规难度没有特殊评级覆盖。单独输入参考百分比，避免用待测计分反证评级。
    if (d >= 4 || row[5] == "0" || row[8] == "1")
      continue;
    auto notes = std::vector<RhythmGroup>(std::stoi(row[4]), Group(0, {0}));
    RhythmGame play(RhythmChart{std::move(notes)}, d, false, row[7] == "1");
    play.counts[0] = std::stoi(row[3]);
    play.life = std::stoi(row[6]);
    play.failed = row[5] == "0";
    play.reference_score = 100000;
    play.score = static_cast<int>(std::lround(std::stod(row[1]) * 1000));
    int grade = std::stoi(row[9]);
    Check(grade >= 0 && grade <= 5 &&
              RhythmScoreProbe::GradeAt(play, std::stoi(row[2])) ==
                  grades[grade] &&
              play.PackedAccuracy() == std::stoi(row[10]),
          "results.csv grade or packed percentage mismatch");
    ++tested_results;
  }
  Check(edges.size() == 24 && tested_codes == 84 && tested_results == 44,
        "incomplete judgement fixtures");
  std::cout << edges.size() << " timing edges (buttons, slides and chains), "
            << examples << " score events, " << tested_codes
            << " judgement and life cases, " << tested_results
            << " ordinary result cases\n";
}

// 逐列核对独立解析结果，返回 samples.csv 中实际匹配的组数。
int VerifyReference(const DscScript& script, const RhythmChart& chart,
                    const Counts& counts, const Csv& stats,
                    const Csv& samples) {
  auto ref = stats.find(script.name);
  Check(ref != stats.end(), "missing charts.csv row");
  for (std::size_t i = 0; i < counts.size(); ++i)
    Check(counts[i] == std::stoi(ref->second.at(7 + i)), "charts.csv mismatch");
  int checked = 0;
  auto [first, end] = samples.equal_range(script.name);
  for (; first != end; ++first) {
    const auto& row = first->second;
    const auto& g = chart.groups.at(checked++);
    std::string kinds;
    for (auto& n : g.notes) {
      if (!kinds.empty())
        kinds += ' ';
      kinds += std::to_string(n.kind);
    }
    int origin = script.MusicTick(1);
    // 旧 samples.csv 将 BAR_TIME_SET 标为近似值 28~。用同一行的原始 BPM 和
    // 拍数重新计算 10456FC0 的精确纳秒值，固定飞行时间仍按表中整数逐项比对。
    auto flight = std::stoll(row[10]);
    auto hit = std::stoll(row[11]);
    if (row[7] == "28~") {
      const auto beat =
          static_cast<std::int64_t>(60.f / std::stoi(row[8]) * 1e9f);
      const auto exact = beat * (1 + std::stoi(row[9]));
      hit += exact - flight;
      flight = exact;
    }
    Check(std::stoi(row[1]) == checked &&
              std::llround(g.spawn * 1e5) + origin == std::stoi(row[3]) &&
              row[4] == kinds && std::stoi(row[5]) == g.flags &&
              row[6] == (g.chain_head     ? "head"
                         : g.continuation ? "continuation"
                                          : "") &&
              row[7] == (g.from_bar ? "28~" : "58") &&
              std::llround((g.hit - g.spawn) * 1e9) == flight &&
              std::llround(g.hit * 1e9) + origin * 10000LL == hit,
          "samples.csv mismatch");
  }
  Check(!checked || std::size_t(checked) == chart.groups.size(),
        "incomplete sample");
  return checked;
}

// 比校验组数更严格。自动切场若保留本局进度，分支不能改变音轨时钟、飞行轨迹或奖励属性。
bool SameChartGroup(const RhythmGroup& a, const RhythmGroup& b) {
  auto timing = [](const RhythmGroup& g) {
    return std::tie(g.spawn, g.hit, g.chain_head, g.continuation, g.chain_end,
                    g.bonus, g.flags, g.from_bar);
  };
  auto target = [](const RhythmNote& n) {
    return std::tie(n.kind, n.lane, n.x, n.y, n.angle, n.distance, n.amplitude,
                    n.frequency);
  };
  return timing(a) == timing(b) &&
         std::equal(a.notes.begin(), a.notes.end(), b.notes.begin(),
                    b.notes.end(), [&](const auto& x, const auto& y) {
                      return target(x) == target(y);
                    });
}

// 用原始指令中的首次 PV_BRANCH_MODE 和独立提取的 branch_stats.csv 检查触发时刻。
// 每张谱面单独验证条件，不猜测原版内部功能开关，也不依赖发声或播放某条 MV 路线。
double VerifyBranch(const DscScript& script, const RhythmGame& ideal,
                    const Csv& expected) {
  const auto& chart = ideal.chart;
  const auto gate = std::find_if(script.commands.begin(), script.commands.end(),
                                 [&](const DscCommand& c) {
                                   return c.op == 65 && script.Args(c)[0] != 0;
                                 });
  const bool branched = gate != script.commands.end();
  Check(branched == script.has_alternates &&
            branched == ideal.BranchSuccess() &&
            branched == ideal.BranchGroup().has_value(),
        "branch gate and judgement signal disagree");
  auto groups = std::count_if(
      chart.groups.begin(), chart.groups.end(), [](const auto& group) {
        return std::any_of(
            group.notes.begin(), group.notes.end(),
            [](const auto& n) { return n.kind >= 18 && n.kind <= 24; });
      });
  Check(groups == int(branched), "unexpected number of special target groups");
  if (!branched)
    return std::numeric_limits<double>::infinity();
  const auto* hit = ideal.FirstBranchHit();
  const auto& group = chart.groups.at(*ideal.BranchGroup());
  Check(hit && hit->group == *ideal.BranchGroup() && hit->time == group.hit &&
            hit->code == 0,
        "ideal replay special group timestamp");
  const auto arrival = ideal.BranchSuccessTime(),
             first_gate = script.AudioTime(*gate, 1);
  Check(arrival <= first_gate, "success group follows its branch gate");
  if (!expected.empty()) {
    const auto it = expected.find(script.name);
    Check(it != expected.end(), "branch_stats.csv missing script");
    const auto& row = it->second;
    const double start = script.MusicTick(1) * .00001;
    std::string types;
    for (const auto& n : group.notes) {
      if (!types.empty())
        types += '|';
      types += std::to_string(n.kind);
    }
    Check(types == row[1] &&
              std::abs(start + group.spawn - std::stod(row[2])) < .000006 &&
              std::abs(start + arrival - std::stod(row[3])) < .000006 &&
              std::abs(start + first_gate - std::stod(row[4])) < .000006,
          "branch_stats.csv target or timing");
  }
  return first_gate - arrival;
}

// 采集器和游戏并不同步。比较完整生命变化序列，按原始采样时钟单独报告每点差异。
// 不移动判定窗去拟合卡帧或采集延迟，允许看到的差异最多为一次 HARD 漏击。
void VerifyCapturedLife(const RhythmChart& chart, const fs::path& file) {
  RhythmGame play(chart, 2, true);
  std::vector<int> captured, simulated;
  int samples = 0, different = 0;
  VisitCsv(file, 22, [&](const Row& row) {
    if (row[21] != "1" || row[4] != "2")
      return;
    const int life = std::stoi(row[8]);
    const double time = std::stod(row[6]) - std::stod(row[7]);
    play.Advance(time, 0, 0);
    if (captured.empty() || captured.back() != life)
      captured.push_back(life);
    if (simulated.empty() || simulated.back() != play.life)
      simulated.push_back(play.life);
    ++samples;
    if (play.life != life)
      ++different;
    Check(std::abs(play.life - life) <= 20 &&
              play.score == std::stoi(row[10]) &&
              play.combo == std::stoi(row[12]) &&
              play.PackedAccuracy() == std::stod(row[14]) * 100 &&
              play.ClearLine() == std::stod(row[15]),
          "PV413 life or score divergence at sample " + row[0]);
  });
  Check(captured == std::vector<int>({127, 107, 87, 76, 56, 36, 16, 0}) &&
            simulated == captured,
        "PV413 HARD protection or life sequence");
  std::cout << "PV413 HARD: life sequence matched, " << samples - different
            << "/" << samples << " exact life samples, " << different
            << " transition differences\n";
}

struct ReplayCoverage {
  std::size_t runs{}, misses{}, wrong{}, reversed{}, holds{};
};

// 以实谱间隔和区间边界驱动固定误差输入，预期档位独立于被测判定代码。
void VerifyMistakes(const RhythmChart& chart, int level,
                    ReplayCoverage& coverage) {
  if (chart.groups.empty())
    return;
  ++coverage.runs;
  RhythmGame silent(chart, level, true);
  silent.Advance(chart.groups.back().hit + 1, 0, 0);
  silent.Finish();
  Check(silent.next == chart.groups.size() &&
            silent.counts[5] == silent.JudgementCount() &&
            silent.code_counts[8] == silent.JudgementCount() &&
            silent.max_combo == 0 && silent.score == 0 &&
            silent.Accuracy() == 0 && !silent.Cleared() && !silent.failed &&
            !silent.BranchSuccess() && silent.BorderProgress() == 1,
        "no-input replay did not settle exactly once per group");

  // 按 gameplay/deep/life 的普通槽 0 配置复算，练习模式零血继续但不回血。
  constexpr int safety[]{60, 40, 30, 30};
  constexpr int health[][9]{{3, 2, 1, -10, 0, -1, -3, -15, -20},
                            {2, 1, 0, -10, 0, -1, -3, -15, -20},
                            {2, 1, 0, -10, -3, -6, -9, -15, -20},
                            {2, 1, 0, -15, -6, -8, -10, -20, -25}};
  constexpr int points[]{500, 300, 100, 50, 250, 150, 50, 30, 0};
  constexpr double delays[]{0, .05, .08, .11};
  constexpr float hold_rate[]{400.f, 200.f, 50.f, 20.f};
  RhythmGame play(chart, level, true);
  int base = 0, life = 127, life_bonus = 0, hold = 0, combo = 0, max_combo = 0;
  int combo_bonus = 0, chance = 0, chance_bonus = 0, tail = 0, chain_bonus = 0;
  std::array<int, 21> histogram{};
  for (std::size_t i = 0; i < chart.groups.size(); ++i) {
    const auto& g = chart.groups[i];
    const int mask = g.Mask(), size = static_cast<int>(g.notes.size());
    const bool slide = (mask & 48) != 0, chain = g.chain_head || g.continuation;
    // 为晚按、短 HOLD 和延后结算的反向滑动预留采样间隔。
    bool room =
        i + 1 == chart.groups.size() || chart.groups[i + 1].hit - g.hit > .24;
    int code = 0;
    double t = g.hit;
    if (!chain && room && i % 13 == 0) {
      ++coverage.misses;
      code = 8;
      play.Advance(t + .14, 0, 0);
    } else if (!chain && room && slide && mask != 48 && i % 3 == 0) {
      ++coverage.reversed;
      code = 4 + int(i % 2);
      play.Advance(t + (code == 4 ? 0 : .09), mask ^ 48, mask ^ 48);
      play.Advance(t + .14, 0, 0);
    } else {
      if (!chain && room) {
        t += delays[i % 4];
        code = slide ? int(i % 4) / 2 : int(i % 4);
      }
      int input = g.continuation ? 0 : mask;
      if (!slide && mask != 15 && i % 7 == 0) {
        ++coverage.wrong;
        input = 15;
        code += 4;
      }
      play.Advance(t, input, mask | input);
      if (!chain || g.chain_end) {
        int keys = room && code < 4 ? std::popcount(unsigned(g.Mask(true))) : 0;
        // 100 ms 不足首段门槛。空档够长时改为 200 ms，检验回补 12 单位。
        const bool paid = keys &&
                          (i + 1 == chart.groups.size() ||
                           chart.groups[i + 1].hit - t > .24) &&
                          i % 2 == 0;
        if (keys) {
          ++coverage.holds;
          hold += paid ? 120 * keys : 0;
        }
        play.Advance(t + (paid ? .2 : keys ? .1 : 0), 0, 0);
      }
    }
    Check(play.next == i + 1, "mixed replay group order");
    base += points[code] * (code < 4 ? size : 1);
    if (!g.bonus && code == 0 && life == 255)
      life_bonus += 10;
    if (!g.bonus)
      chance = 0;
    if (g.continuation) {
      chain_bonus += 10 * std::min(50, ++tail) + (g.chain_end ? 1000 : 0);
    } else {
      tail = 0;
      ++histogram[code < 4 && size > 1 ? (4 * size + 1 + code) : code];
      combo = code < 2 ? combo + 1 : 0;
      max_combo = std::max(max_combo, combo);
      combo_bonus += 50 * std::min(5, combo / 10);
      if (g.bonus) {
        chance = code < 2 ? std::min(50, chance + 1) : 0;
        chance_bonus += 10 * chance;
      } else {
        double when = code == 8 || (slide && code >= 4) ? g.hit + .130 : t;
        const bool safe =
            static_cast<float>(when + chart.music_start) < safety[level];
        const int change = life == 0 ? 0 : health[level][code];
        life = std::clamp(life + change, safe ? 76 : 0, 255);
      }
    }
    Check(play.life == life && play.combo == combo &&
              play.max_combo == max_combo &&
              play.score == base + combo_bonus + life_bonus + hold +
                                chance_bonus + chain_bonus,
          "mixed replay cumulative score, combo or life mismatch");
  }
  play.Finish();
  const int ordinary = base + combo_bonus + life_bonus + chance_bonus;
  const float core = ordinary == play.reference_score
                         ? 100.f
                         : ordinary * 100.f / play.reference_score;
  const float percent =
      core + std::min(5.f, hold * hold_rate[level] / play.reference_score);
  Check(!play.failed && play.BorderProgress() == 1 &&
            play.code_counts == histogram && play.hold_score == hold &&
            play.chain_bonus == chain_bonus &&
            play.combo_bonus == combo_bonus &&
            play.bonus_score == chance_bonus && play.life_bonus == life_bonus &&
            play.Accuracy() == percent,
        "mixed replay result mismatch");
}

// 用原版表中的位型驱动实际判定，避免先转整数毫秒丢掉端点相邻的 float。
void VerifyDeepWindows(const fs::path& deep) {
  const auto windows = ReadCsv(deep / "windows.csv", 10);
  const auto edges = ReadCsv(deep / "edges.csv", 7);
  Check(windows.size() == 8 && edges.size() == 24, "missing window vectors");
  for (const auto& [grade, row] : windows) {
    const auto bits =
        static_cast<std::uint32_t>(std::stoul(row[5], nullptr, 16));
    const float remaining = std::bit_cast<float>(bits);
    auto tap = Game({Group(0, {0})});
    tap.Advance(-remaining, 1, 1);
    Check(tap.last_judge == grade && remaining == std::stof(row[6]),
          "windows.csv endpoint mismatch");
  }
  for (const auto& [grade, row] : edges) {
    const auto bits =
        static_cast<std::uint32_t>(std::stoul(row[3], nullptr, 16));
    const float remaining = std::bit_cast<float>(bits);
    for (int button : {1, 2}) {
      auto tap = Game({Group(0, {0})});
      tap.Advance(-remaining, button, button);
      Check(tap.last_code == std::stoi(row[4 + button]),
            "edges.csv " + grade + " boundary mismatch");
    }
  }
}

// 由 tests.csv 的既有快照直接验证 246130 算术。暂停菜单是否产生快照属于玩家层。
void VerifyDeepRates(const fs::path& deep) {
  const auto rates = ReadCsv(deep / "tests.csv", 14);
  const auto rounding = ReadCsv(deep / "rounding.csv", 8);
  Check(rates.size() == 19 && rounding.size() == 12, "missing rate vectors");
  int checked = 0;
  for (const auto& [name, row] : rates) {
    const int difficulty = std::stoi(row[5]);
    if (difficulty > 3)
      continue;  // 系数表第 4 行是额外槽，非 EX EXTREME 的普通基础难度。
    RhythmGame play({}, difficulty, false);
    play.reference_score = std::stoi(row[1]);
    play.score = std::stoi(row[8]);
    play.hold_score = std::stoi(row[3]);
    play.chain_bonus = std::stoi(row[4]);
    Check(play.Accuracy() == std::stof(row[12]) &&
              play.PackedAccuracy() == std::stoi(row[13]),
          "tests.csv rate mismatch at " + name);
    ++checked;
  }
  Check(checked == 18, "missing normal difficulty rate vectors");
  for (const auto& [name, row] : rounding) {
    RhythmGame play({}, RhythmChart::DifficultyOf(name), false);
    play.reference_score = std::stoi(row[1]);
    play.score = std::stoi(row[2]);
    Check(play.Accuracy() == std::stof(row[3]) &&
              play.PackedAccuracy() == std::stoi(row[6]),
          "rounding.csv mismatch at " + name);
  }
  int slots = 0;
  VisitCsv(deep / "life/config.csv", 6, [&](const Row& row) {
    if (row[1] != "0")
      return;
    RhythmGame play({}, std::stoi(row[0]), false);
    Check(play.ClearLine() == std::stoi(row[2]) &&
              play.SafetyDuration() == std::stoi(row[3]),
          "ordinary slot configuration mismatch");
    ++slots;
  });
  Check(slots == 4, "missing ordinary slot configuration");
}

// 只取表中指定的连续 HOLD 组。组间不松开旧键，当前组仍按实际按键掩码重按。
void VerifyDeepHolds(const fs::path& rom, const fs::path& deep) {
  const auto examples = ReadCsv(deep / "hold/examples.csv", 15);
  Check(examples.size() == 8, "missing real HOLD sequences");
  for (auto it = examples.begin(); it != examples.end();) {
    const auto& file = it->first;
    const auto end = examples.upper_bound(file);
    const auto script = DscScript::Load(rom / "script" / file);
    const auto all = RhythmChart::Read(script);
    RhythmChart segment;
    for (auto group = it; group != end; ++group)
      segment.groups.push_back(all.groups.at(std::stoi(group->second[1]) - 1));
    RhythmGame play(std::move(segment), RhythmChart::DifficultyOf(file), false);
    for (; it != end; ++it) {
      const auto& row = it->second;
      const auto& group = play.chart.groups.at(play.next);
      const int before = play.hold_score;
      const int buttons = group.Mask();
      play.Advance(group.hit, buttons, buttons | play.hold_mask);
      // 原表面键位 6–9 对应本机四条逻辑轨道。
      Check(
          play.hold_mask == (std::stoi(row[14], nullptr, 16) >> 6) &&
              play.hold_score - before == std::stoi(row[11]) &&
              play.hold_score == std::stoi(row[12]) &&
              (play.hold_mask ? play.HoldVisual().added == (row[13] == "extend")
                              : play.HoldVisual().end == group.hit),
          "HOLD mismatch in " + file + " group " + row[1] +
              " mask=" + std::to_string(play.hold_mask) +
              " points=" + std::to_string(play.hold_score));
    }
  }
}

// 在全 COOL 回放上核对两套预扫。模拟分列明确排除了滑动额外分与 HOLD。
void VerifyDeepChart(const RhythmGame& play, const Row& row) {
  const auto field = [&](int i) { return std::stoi(row.at(i)); };
  Check(play.chart.groups.size() == static_cast<std::size_t>(field(4)) &&
            play.JudgementCount() == field(7) &&
            play.chart.targets * 500 == field(13) &&
            play.combo_bonus == field(14),
        "reference.csv chart counts or combo mismatch");
  Check(play.reference_score == field(18) && play.border_basis == field(18) &&
            play.border_points == field(18) && play.bonus_score == field(16) &&
            play.life_bonus == field(17) &&
            play.score - play.chain_bonus == field(20),
        "reference.csv R, R2 or life mismatch");
  Check(play.Accuracy() == std::stof(row[21]) &&
            play.PackedAccuracy() == field(22),
        "reference.csv raw or packed rate mismatch");
}

// 每条路线分别解码、逐组比较并执行理想、无输入、混合失误三类回放。
void Integration(fs::path rom, const fs::path& reference) {
  if (!fs::is_directory(rom / "script"))
    rom /= "rom";
  Csv stats, samples, branches, deep_charts;
  fs::path meter;
  if (!reference.empty()) {
    stats = ReadCsv(reference / "charts.csv", 21);
    samples = ReadCsv(reference / "samples.csv", 12);
    const auto deep = reference.parent_path() / "deep";
    if (fs::exists(deep / "reference.csv")) {
      VerifyDeepWindows(deep);
      VerifyDeepRates(deep);
      VerifyDeepHolds(rom, deep);
      deep_charts = ReadCsv(deep / "reference.csv", 23);
    }
    const auto root = reference.parent_path().parent_path();
    const auto branch_data = root / "dsc/data/branch_stats.csv";
    if (fs::exists(branch_data))
      branches = ReadCsv(branch_data, 5);
    meter = root / "runtime_capture/layout/hud/play01_meter.csv";
    if (fs::exists(reference / ".." / "judge" / "boundaries.csv"))
      VerifyJudgeTables(reference);
  }
  ReplayCoverage coverage;
  std::size_t alternate_scripts = 0;
  double min_gate_lead = std::numeric_limits<double>::infinity();
  std::size_t files = 0, events = 0, targets = 0, groups = 0, replays = 0,
              sampled = 0;
  for (const auto& entry : fs::directory_iterator(rom / "script")) {
    if (entry.path().extension() != ".dsc")
      continue;
    try {
      auto script = DscScript::Load(entry.path());
      ++files;
      events += script.commands.size();
      int level = RhythmChart::DifficultyOf(script.name);
      Counts first{};
      RhythmChart normal;
      for (int branch : {1, 2}) {
        VerifyCursor(script, branch);
        VerifyPlayback(ChartTimeline::Project(script, branch));
        auto chart = RhythmChart::Read(script, branch);
        auto counts = Count(chart);
        if (script.name == "pv_081_extreme.dsc")
          VerifyClock081(script, branch, chart);
        if (script.name == "pv_043_hard.dsc")
          VerifyWrong043(chart);
        if (branch == 1) {
          first = counts;
          targets += chart.targets;
          groups += chart.groups.size();
          if (!reference.empty())
            sampled += VerifyReference(script, chart, counts, stats, samples);
          if (script.name == "pv_413_hard.dsc" && !meter.empty() &&
              fs::exists(meter))
            VerifyCapturedLife(chart, meter);
        } else {
          Check(counts == first, "branch target counts differ");
          Check(std::equal(normal.groups.begin(), normal.groups.end(),
                           chart.groups.begin(), chart.groups.end(),
                           SameChartGroup),
                "branch timing, layout or scoring differ");
        }
        if (!chart.groups.empty())
          ++replays;
        VerifyMistakes(chart, level, coverage);
        auto ideal = RhythmGame::Replay(std::move(chart), level);
        VerifyReplay(ideal, script.name);
        if (branch == 1 && !deep_charts.empty()) {
          auto record = deep_charts.find(script.name);
          Check(record != deep_charts.end(), "missing reference.csv record");
          VerifyDeepChart(ideal, record->second);
        }
        const double gap = VerifyBranch(script, ideal, branches);
        if (branch == 1) {
          alternate_scripts += std::isfinite(gap);
          min_gate_lead = std::min(min_gate_lead, gap);
          normal = std::move(ideal.chart);
        }
      }
    } catch (const std::exception& error) {
      throw std::runtime_error(entry.path().filename().string() + ": " +
                               error.what());
    }
  }
  Check(files > 0, "no DSC files");
  if (!deep_charts.empty()) {
    Check(files == deep_charts.size(), "incomplete deep chart coverage");
    std::cout
        << "deep: " << files << " rates, 8 windows, 24 edges, "
        << "18 formulas, 12 rounding cases, 4 safety slots, 8 HOLD groups\n";
  }
  std::cout << alternate_scripts << " alternate scripts, " << groups
            << " identical groups on both routes";
  if (std::isfinite(min_gate_lead))
    std::cout << ", earliest gate " << min_gate_lead << " s after target";
  std::cout << '\n';
  if (!reference.empty())
    Check(files == stats.size() && sampled == samples.size(),
          "missing reference rows");
  std::cout << files << " DSC files, " << events << " commands, " << targets
            << " targets, " << groups << " groups, " << replays
            << " ideal replays across both branches";
  if (!reference.empty())
    std::cout << ", " << sampled << " independent timing samples";
  std::cout << '\n';
  std::cout << coverage.runs << " silent and " << coverage.runs
            << " mixed replays, " << coverage.misses << " late misses, "
            << coverage.wrong << " wrong buttons, " << coverage.reversed
            << " reverse slides, " << coverage.holds << " short HOLDs\n";
}

// 首组延后到 8 秒。跨过保护结束时刻的一次大步，必须按各组的超时判定秒数处理。
void SafetyWindow() {
  RhythmChart chart;
  for (double t : {8., 9., 10., 11., 12., 13., 14., 39.85, 39.9, 41., 42., 43.})
    chart.groups.push_back(Group(t, {0}));
  RhythmGame normal(chart, 1, false);
  Check(normal.SafetyAt(39.999) && !normal.SafetyAt(40), "NORMAL safety edge");
  normal.Advance(40., 0, 0);
  Check(normal.next == 8 && normal.life == 76 && !normal.failed,
        "NORMAL protection must cover misses before the boundary");
  normal.Advance(40.1, 0, 0);
  Check(normal.next == 9 && normal.life == 56,
        "NORMAL protection must use timeout, not target time");
  normal.Finish();
  Check(normal.failed && normal.life == 0, "NORMAL protection expires");
  RhythmGame hard(chart, 2, false);
  hard.Advance(20, 0, 0);
  Check(hard.SafetyAt(1) && !hard.failed && hard.next == 7 && hard.life == 76,
        "HARD regular mode uses its own safety window");
  hard.Finish();
  Check(hard.failed && hard.life == 0 && hard.next == 11,
        "HARD regular misses after protection must cause failure");
  RhythmGame insured(chart, 2, false, true);
  insured.Advance(20, 0, 0);
  Check(insured.SafetyAt(29.999) && !insured.SafetyAt(30) && insured.life == 76,
        "HARD insurance protection window");
  insured.Finish();
  Check(insured.life == 0 && !insured.failed && insured.finished,
        "insured run must finish despite zero life");
  RhythmGame depleted(RhythmChart{{Group(40, {0})}}, 2, false, true);
  depleted.life = 0;
  depleted.Advance(40, 1, 1);
  depleted.Finish();
  Check(depleted.life == 0 && depleted.last_code == 0 && !depleted.failed &&
            !depleted.Cleared() && depleted.Grade() == "MISSxTAKE",
        "a COOL cannot revive or clear a depleted insured run");
  auto sub = Group(2, {15});
  sub.continuation = true;
  RhythmGame protected_sub(RhythmChart{{sub}}, 2, false, true);
  protected_sub.life = 0;
  protected_sub.Finish();
  Check(protected_sub.life == 76, "pure continuation retains the safety floor");
  sub.bonus = true;
  RhythmGame chance(RhythmChart{{sub}}, 2, false, true);
  chance.life = 0;
  chance.Finish();
  Check(chance.life == 0, "CHANCE must bypass the safety floor");
}

}  // namespace

// 无参数只跑合成回归。可选参数依次为 ROM 根目录和 gameplay/data 参考目录。
int main(int argc, char** argv) {
  try {
    ScriptTests();
    PreparedTargetTests();
    ClearLineTests();
    BranchTests();
    ResultRowTests();
    RateTests();
    HoldThresholdTests();
    BonusTests();
    ScoringTests();
    SafetyWindow();
    if (argc > 1)
      Integration(argv[1], argc > 2 ? argv[2] : "");
    std::cout << "Rhythm and DSC: " << checks << " checks passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
