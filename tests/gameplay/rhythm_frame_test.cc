#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "gameplay/rhythm.h"

namespace {
using namespace anydiva;
namespace fs = std::filesystem;

void Require(bool condition, const std::string& reason) {
  if (!condition)
    throw std::runtime_error(reason);
}

// 单独构造来源，避免把离线 Advance 自动推导边沿的行为带到实机测试。
RhythmInputFrame Press(int mask, int held) {
  RhythmInputFrame input{mask, held, mask, held};
  for (int i = 0; i < 4; ++i) {
    input.fresh[i] = mask & (1 << i);
    input.down[i] = held & (1 << i);
  }
  return input;
}

// 同时检查队尾限幅、派发时冻结校准、零时长，以及队首结算后不能转交同一按键。
void Queue() {
  RhythmChart chart;
  chart.groups = {{0., 1., {{0, 0}}}, {.1, 1.1, {{0, 0}}}};
  RhythmGame g(std::move(chart), 0, true);
  g.AdvanceFrame(-.1, 0, {});
  Require(!g.Active(0) && g.ActiveEnd() == 0, "before spawn");
  g.AdvanceFrame(0., .1f, {});
  const float first = g.FlightSeconds(0);
  Require(first == 1.016f && !g.Active(1), "default offset");
  g.AdvanceFrame(.1, first - .1f, {}, 300);
  Require(g.Active(1) && g.FlightSeconds(1) == first - .1f &&
              g.FlightSeconds(0) == first,
          "reserved arrival");
  g.AdvanceFrame(first, .01f, Press(1, 1));
  Require(g.next == 1 && !g.Active(0) && g.counts[0] == 1, "head only");
  g.AdvanceFrame(first + .01, .01f, Press(0, 1));
  Require(g.next == 1, "held without new edge");
  g.AdvanceFrame(first + .02, .01f, Press(1, 1));
  Require(g.next == 2 && g.counts[0] == 2, "second edge");
  RhythmChart late;
  late.groups = {{0., .15, {{0, 0}}}, {.05, .2, {{1, 1}}}};
  RhythmGame stalled(std::move(late), 1, true);
  stalled.AdvanceFrame(2., .2f, {});
  Require(stalled.FlightSeconds(0) == 0.f && stalled.next == 0,
          "late dispatch");
  stalled.AdvanceFrame(2.2, .2f, Press(2, 2));
  Require(stalled.next == 1 && stalled.counts[5] == 1,
          "timeout consumes frame");
  stalled.AdvanceFrame(2.4, 0, {});
  Require(stalled.next == 2 && stalled.counts[5] == 2, "second timeout");
}

// 起点前的组即使尚未到达也要跳过。同刻出现的组仍能正常派发。
void PracticeStart() {
  RhythmChart chart;
  chart.music_start = 2.5;
  chart.groups.assign(80, RhythmGroup{-1., -.4, {{0, 0}}});
  chart.groups.push_back({-.50001, -.25, {{18, 0}}});
  chart.groups.push_back({-.5, 0., {{1, 1}}});
  chart.groups.push_back({0., .5, {{2, 2}}});
  RhythmGame from_zero(chart, 1, true);
  RhythmGame regular(chart, 1, false, true, 2.);
  Require(!from_zero.next && !regular.next && !regular.PracticeStart() &&
              regular.BranchGroup() == 80,
          "default or insured round lost pre-roll");

  RhythmGame game(std::move(chart), 1, true, false, 2.);
  Require(game.next == 81 && game.PracticeStart() == 2. &&
              game.JudgementCount() == 2 && !game.BranchGroup() &&
              game.chart.groups.size() == 83 && game.history.empty(),
          "practice start moved or counted earlier groups");
  game.AdvanceFrame(-.5, .5f, {}, 16);
  Require(game.ActiveSlots() == 1 && !game.DroppedTargets() &&
              game.history.empty() && game.Active(81) && !game.Active(82),
          "pre-music practice redispatched old targets");
  game.AdvanceFrame(0., .5f, Press(2, 2), 16);
  Require(game.next == 82 && game.Active(82) && !game.DroppedTargets() &&
              game.counts[0] == 1 && game.counts[5] == 0 &&
              game.history.front().first == 81,
          "practice boundary or next note skipped");
  game.AdvanceFrame(.5, .01f, Press(4, 4), 16);
  game.Finish();
  Require(game.counts[0] == 2 && game.Accuracy() == 100. && !game.VpGrade(),
          "practice result includes skipped notes");

  RhythmGame after(std::move(game.chart), 1, true, false, 3.);
  after.AdvanceFrame(3., .01f, {});
  after.Finish();
  Require(!after.JudgementCount() && !after.counts[5] && !after.score,
          "empty practice tail generated misses");

  RhythmChart chain;
  chain.groups = {{1., 2., {{15, 4}}, true},
                  {2., 3., {{15, 4}}, false, true},
                  {2.1, 3.1, {{15, 4}}, false, true, true},
                  {3., 4., {{16, 5}}, true},
                  {3.1, 4.1, {{16, 5}}, false, true, true}};
  RhythmGame mid(chain, 1, true, false, 2.);
  RhythmGame head(chain, 1, true, false, 3.);
  mid.AdvanceFrame(2.1, .01f, {});
  Require(mid.next == 3 && !mid.ActiveSlots() && mid.reference_score == 1000 &&
              head.next == 3 && head.reference_score == mid.reference_score,
          "orphan slide points counted or next head dropped");
  chain.groups[1].notes.push_back({0, 0});
  RhythmGame mixed(std::move(chain), 1, true, false, 2.);
  Require(mixed.next == 1, "practice discarded a mixed group");
}

// chart-seek.csv 的脚本时钟与原始组号。测试仅依赖本机已有 DSC。
void PracticeScripts(const fs::path& root) {
  const auto check = [&](const char* file, double start, std::size_t prior,
                         int next_tick) {
    auto chart = RhythmChart::Read(DscScript::Load(root / "script" / file));
    RhythmGame game(std::move(chart), 0, true, false, start);
    const auto& groups = game.chart.groups;
    Require(game.next == prior && game.next < groups.size() &&
                std::lround((groups[game.next].spawn + game.chart.music_start) *
                            1e5) == next_tick,
            std::string("practice TIME boundary: ") + file);
  };
  check("pv_001_easy.dsc", 13., 2, 1303224);
  check("pv_001_easy.dsc", 12.00366, 0, 1200366);
  check("pv_043_hard.dsc", 3., 5, 355441);
  check("pv_081_extreme.dsc", 2., 1, 224793);
  check("pv_832_easy.dsc", 2., 3, 298294);
  check("pv_832_easy.dsc", 1.10794, 0, 110794);
  // 本机链滑截面。18 秒的下一组是续点，直到第 47 组才出现新目标。
  check("pv_001_extreme_1.dsc", 18., 46, 1886081);
}

// 26E925 与 105216DE 分别限制活动成员和推进原始组序号。构造一个只剩
// 一槽的双押，再跨两个溢出组，验证 HUD、收尾和离线回放不会误用同一序号。
void SlotBoundary() {
  RhythmChart chart;
  chart.groups.assign(63, RhythmGroup{0., .5, {{0, 0}}});
  chart.groups.push_back({0., .5, {{0, 0}, {1, 1}}});
  chart.groups.push_back({0., .5, {{1, 1}}});
  chart.groups.push_back({0., .5, {{2, 2}}});
  chart.groups.push_back({.51, 1., {{3, 3}}});
  RhythmGame game(chart, 0, true);
  game.AdvanceFrame(0., .5f, {}, 16);
  Require(game.ActiveSlots() == 64 && game.DroppedTargets() == 3 &&
              game.Group(63).Mask() == 1 && game.chart.groups[63].Mask() == 3 &&
              game.ActiveEnd() == 64 && !game.Active(64),
          "member limit");
  auto sparse = game;
  sparse.Advance(.25, 0, 0);
  Require(!sparse.ActiveSlots() && sparse.Group(63).Mask() == 3,
          "offline reset");
  sparse.AdvanceFrame(.5, 0.f, Press(1, 1), 16);
  Require(sparse.next == 1 && sparse.ActiveSlots() == 63, "live redispatch");
  game.AdvanceFrame(.5, 0.f, Press(1, 1), 16);
  game.AdvanceFrame(.51, 0.f, Press(1, 1), 16);
  Require(game.Active(66) && !game.Active(64) && !game.Active(65) &&
              game.ActiveSlots() == 63 && game.ActiveEnd() == 67 &&
              game.DroppedTargets() == 3,
          "overflow retry");
  for (int i = 2; i < 64; ++i)
    game.AdvanceFrame(.51, i == 63 ? .49f : 0.f, Press(1, 1), 16);
  Require(game.next == 66 && game.ActiveSlots() == 1 &&
              game.JudgedGroup() == 63 && game.history.back().end == 64 &&
              game.counts[0] == 64 && !game.multi_score,
          "partial group");
  auto ended = game;
  ended.Finish();
  Require(ended.counts[5] == 1 && !ended.ActiveSlots(), "overflow timeout");
  game.AdvanceFrame(1., 0.f, Press(8, 8), 16);
  game.Finish();
  Require(game.next == chart.groups.size() && !game.ActiveSlots() &&
              game.counts[0] == 65 && !game.counts[5],
          "resumed dispatch");
  // 迟启动一次派发整曲，未分配的尾部组也不能在 Finish 被重新判为漏击。
  RhythmGame late(chart, 0, true);
  late.AdvanceFrame(10., .2f, {}, 16);
  Require(late.ActiveSlots() == 64 && late.DroppedTargets() == 4,
          "late startup");
  late.Finish();
  Require(late.next == chart.groups.size() && !late.ActiveSlots() &&
              late.counts[5] == 64 && late.JudgedGroup() == 63,
          "skipped tail must stay unjudged");
  const auto replay = RhythmGame::Replay(chart, 0);
  Require(replay.counts[0] == 67 && !replay.DroppedTargets(),
          "offline replay must not use live slots");
}

// 读取 deep/captures/targets.csv 对应的原始 DSC。表中使用脚本秒，判定
// 使用 MUSIC_PLAY 相对秒。+16 ms 抵消默认校准，便于按中心点施加输入。
RhythmChart Original(const fs::path& root, const char* file, std::size_t index,
                     double arrival) {
  auto chart = RhythmChart::Read(DscScript::Load(root / "script" / file));
  Require(std::abs(chart.groups.at(index).hit + chart.music_start - arrival) <
              .000001,
          std::string(file) + " arrival");
  return chart;
}

// 同向双滑按当前来源槽数补齐。右滑的自然端排在第二个，次端需等下一轮。
void SameDirection(const fs::path& root) {
  const auto chart = Original(root, "pv_428_extreme_1.dsc", 0, 2.751770);
  const double a = chart.groups[0].hit, b = chart.groups[1].hit;
  constexpr float step = 1.f / 60;
  for (bool stagger : {false, true}) {
    RhythmGame game(chart, 3, true);
    auto left = Press(16, 16);
    left.slide_down[0] = stagger ? 1 : 3;
    game.AdvanceFrame(a, stagger ? step : float(b - a), left, 16);
    if (stagger) {
      Require(game.MemberHit(0, 0) && !game.MemberHit(0, 1) && !game.next,
              "same direction first source");
      left = Press(0, 16);
      left.slide_down[0] = 3;
      game.AdvanceFrame(a + step, float(b - a) - step, left, 16);
    }
    Require(game.next == 1 && game.last_code == 9 && game.multi_score == 1000,
            "same direction left pair");
    auto right = Press(32, 32);
    right.slide_down[1] = 3;
    game.AdvanceFrame(b, step, right, 16);
    Require(game.next == 1 && !game.MemberHit(1, 0) && game.MemberHit(1, 1),
            "same direction member order");
    right = Press(0, 32);
    right.slide_down[1] = 3;
    game.AdvanceFrame(b + step, step, right, 16);
    Require(game.next == 2 && game.last_code == 9 && game.multi_score == 2000,
            "same direction retained sources");
  }
}

// 滑动两内档均为 COOL，不能照搬普通按键的 30 ms 分界。
void OppositeDirections(const fs::path& root) {
  const auto chart = Original(root, "pv_402_extreme_1.dsc", 0, 1.605660);
  for (float delay : {0.f, .060f, .080f}) {
    RhythmGame game(chart, 3, true);
    for (std::size_t i = 0; i < 2; ++i) {
      const auto& group = chart.groups[i];
      const double gap = chart.groups[i + 1].hit - group.hit;
      const int first = 1 << group.notes[0].lane;
      const int second = 1 << group.notes[1].lane;
      Require((first | second) == 48, "opposite directions");
      if (delay > 0) {
        game.AdvanceFrame(group.hit, delay, Press(first, first), 16);
        Require(game.next == i && game.MemberHit(i, 0) && !game.MemberHit(i, 1),
                "opposite stagger");
      }
      game.AdvanceFrame(group.hit + delay, float(gap) - delay,
                        Press(delay ? second : 48, 48), 16);
      Require(game.next == i + 1 && game.last_code == (delay > .07f ? 10 : 9) &&
                  game.multi_score == int(i + 1) * (delay > .07f ? 600 : 1000),
              "opposite pair score");
    }
  }
}

// 移动量在判定后按有效轮数分配。第五点判定后松手时，60 Hz 下后续
// 点已蓄满，30 Hz 下尾点还缺距离。两者都不允许松手清除已分配的量。
void ChainRelease(const fs::path& root) {
  const auto chart = Original(root, "pv_268_extreme.dsc", 0, 1.667530);
  Require(chart.groups.front().chain_head && chart.groups[10].chain_end &&
              chart.groups[10].continuation,
          "chain span");
  for (int hz : {30, 60}) {
    for (bool release : {false, true}) {
      RhythmGame game(chart, 3, true);
      for (int i = 0; i <= hz && game.next < 11; ++i) {
        const auto input =
            Press(i == 0 ? 16 : 0, release && game.next >= 5 ? 0 : 16);
        game.AdvanceFrame(chart.groups[0].hit + double(i) / hz, 1.f / hz, input,
                          16);
      }
      const bool missed_tail = release && hz == 30;
      const int bonus = missed_tail ? 450 : 1550;
      const int basis = (missed_tail ? 10 : 11) * 500;
      Require(game.next == 11 && game.counts[0] == 1 && !game.counts[5] &&
                  game.chain_bonus == bonus &&
                  game.slide_score == basis + bonus,
              "chain distance " + std::to_string(hz) + " Hz release " +
                  std::to_string(release) + " bonus " +
                  std::to_string(game.chain_bonus));
    }
  }
}

// 单独重放最后一次 HOLD。4.80408 秒是自然计时，PV_END 命令触发的
// 最终补时与提前放键分别验证，避免把到达时刻当作结束信号。
void FinalHold(const fs::path& root) {
  const auto script = DscScript::Load(root / "script/pv_428_hard.dsc");
  auto chart = RhythmChart::Read(script);
  Require(chart.groups.size() == 515 && chart.groups.back().notes[0].Hold(),
          "last hold group");
  const auto last = chart.groups.back();
  const auto end =
      std::find_if(script.commands.begin(), script.commands.end(),
                   [](const auto& c) { return c.op == 32 && c.tick; });
  Require(end != script.commands.end(), "missing PV_END");
  const double time = *end->tick / 100000. - chart.music_start;
  Require(std::abs(time - last.hit - 4.80408) < .000001, "final hold span");
  chart.groups = {last};
  RhythmGame game(std::move(chart), 2, true);
  game.AdvanceFrame(last.hit, 0, Press(1, 1), 16);
  for (int i = 1; i <= 288; ++i)
    game.AdvanceFrame(last.hit + i / 60., 1.f / 60, Press(0, 1), 16);
  auto normal = game;
  auto released = game;
  const float tail = float(time - last.hit - 4.8);
  auto held = Press(0, 1);
  normal.AdvanceFrame(time, tail, held, 16);
  Require(normal.hold_score == 2880 && normal.hold_mask == 1,
          "uncompensated final hold");
  held.pv_end = true;
  game.AdvanceFrame(time, tail, held, 16);
  Require(game.hold_score == 4500 && !game.hold_mask, "compensated final hold");
  auto release = Press(0, 0);
  release.pv_end = true;
  released.AdvanceFrame(time, tail, release, 16);
  Require(released.hold_score == 2880 && !released.hold_mask,
          "release cancels compensation");
}

// 名义队列使用派发秒，回放每毫秒采样。判定窗口包含边界，检查派发后
// 和远离边界的队列快照，不把静态模型的 timeout 秒当作精确轮次。
void NoInput(const fs::path& root) {
  RhythmGame game(Original(root, "pv_413_hard.dsc", 0, 1.849000), 2, true);
  std::size_t peak = 0;
  for (int ms = 0; ms <= 5000; ++ms) {
    game.AdvanceFrame(ms / 1000. - game.chart.music_start, .001f, {}, 16);
    peak = std::max(peak, game.ActiveEnd() - game.next);
    if (ms == 3330)
      Require(game.next == 6 && game.ActiveEnd() == 13, "queue groups 7-13");
  }
  Require(peak == 7 && game.next == 13 && game.ActiveEnd() == 14 &&
              game.counts[5] == 13 && !game.DroppedTargets(),
          "queue at five seconds");
}

// HUD 采集器每 100 或 250 ms 读取一次。sample 只在各自文件内有意义，
// 跨流合并必须使用脚本时钟，不能把采样步长当成逻辑步长。
struct LifeSample {
  int sample;
  double time;
  int life;
};

// 只读固定数值列。stream01 在难度前另有两列 AET 信息，没有生命条开关列。
std::vector<LifeSample> ReadLife(const fs::path& file, bool stream) {
  std::ifstream csv(file);
  std::string line;
  Require(bool(std::getline(csv, line)), "missing " + file.string());
  std::vector<LifeSample> result;
  while (std::getline(csv, line)) {
    std::istringstream row(line);
    std::array<std::string, 22> col;
    for (int i = 0; i < (stream ? 11 : 22); ++i)
      Require(bool(std::getline(row, col[i], ',')), "invalid HUD row");
    const int shift = stream ? 2 : 0;
    if (col[4 + shift] != "2" || (!stream && col[21] != "1"))
      continue;
    result.push_back({std::stoi(col[0]),
                      std::stod(col[6 + shift]) - std::stod(col[7 + shift]),
                      std::stoi(col[8 + shift])});
  }
  return result;
}

// 以被检查的采样点为最后一轮，假设此前稳定运行于 60 Hz。仅用于对照
// 两组校准的边界和构造卡顿前状态，不能从采集文件恢复每次真实逻辑更新。
RhythmGame SteadyUntil(const RhythmChart& chart, double time, int offset_ms) {
  RhythmGame game(chart, 2, true);
  for (int i = int(std::ceil(time * 60)); i >= 0; --i)
    game.AdvanceFrame(time - i / 60., 1.f / 60, {}, offset_ms);
  return game;
}

// 对比同一局的两种时间口径。保留 6 个原始差异作为基线，不靠移动时钟
// 对齐采集器。另给出一条能产生这些生命变化的队首更新序列。
void ObservedLife(const fs::path& root, const fs::path& hud) {
  const auto chart = Original(root, "pv_413_hard.dsc", 0, 1.849000);
  const auto meter = ReadLife(hud / "play01_meter.csv", false);
  Require(meter.size() == 1693, "incomplete HUD reference");
  RhythmGame sparse(chart, 2, true);
  std::vector<int> differences;
  std::vector<LifeSample> opening;
  for (const auto& row : meter) {
    sparse.Advance(row.time, 0, 0);
    if (sparse.life != row.life)
      differences.push_back(row.sample);
    if (row.sample >= 1541 && row.sample <= 1553)
      opening.push_back(row);
    if (row.sample == 1837 || row.sample == 1843) {
      const auto& group = chart.groups.at(row.sample == 1837 ? 53 : 54);
      const double late = row.time - group.hit - .130;
      Require(late > 0 && late < .016 &&
                  SteadyUntil(chart, row.time, 0).life == row.life &&
                  SteadyUntil(chart, row.time, 16).life == sparse.life,
              "default timing boundary at " + std::to_string(row.sample));
    }
  }
  Require(differences == std::vector<int>{1549, 1550, 1551, 1552, 1837, 1843},
          "unexpected nominal life differences");
  // stream01 额外捕获 2.448412 秒的 87 点，缩窄第二次扣血的时间范围。
  for (const auto& row : ReadLife(hud / "stream01_hud.csv", true))
    if (row.sample == 1084 || row.sample == 1085)
      opening.push_back(row);
  Require(opening.size() == 15, "missing opening HUD snapshots");
  std::sort(
      opening.begin(), opening.end(),
      [](const LifeSample& a, const LifeSample& b) { return a.time < b.time; });
  double previous = opening.front().time;
  auto frame = SteadyUntil(chart, previous, 0);
  int updates = 0;
  for (const auto& row : opening) {
    // 重复观察到同一个脚本时刻时不额外判一轮，时钟前进时只判队首。
    if (row.time > previous) {
      frame.AdvanceFrame(row.time, float(row.time - previous), {});
      previous = row.time;
      ++updates;
    }
    Require(frame.life == row.life,
            "opening life at " + std::to_string(row.time));
  }
  Require(updates == 5 && frame.next == 3 && frame.life == 76,
          "unexpected opening queue progression");
  std::cout << "PV413 HARD nominal 1687/1693, opening 15/15 observed "
               "samples, 2 calibration boundaries passed\n";
}

// 校准只冻结统计快照。后续正常命中、生命和界面实时得分不应一起停止。
void TimingAndScore() {
  RhythmChart chart;
  chart.music_start = 4.;
  chart.groups = {{0., .5, {{0, 0}}}, {0., 1., {{1, 1}}}};
  RhythmGame g(chart, 2, false);
  Require(g.SafetyAt(25.999) && !g.SafetyAt(26.), "script safety clock");
  g.AdvanceFrame(0., .5f, {}, 16);
  g.AdvanceFrame(.5, .5f, Press(1, 1), 16);
  g.FreezeScore();
  const int accuracy = g.PackedAccuracy();
  g.AdvanceFrame(1., .01f, Press(2, 2), -40);
  g.FreezeScore();
  Require(g.ResultScore().total == 500 && g.score == 1000 &&
              g.PackedAccuracy() == accuracy && g.counts[0] == 2,
          "frozen snapshot");
  const auto fresh = RhythmGame::Replay(chart, 2);
  Require(fresh.ResultScore().total == 1000, "retry unlocked");
}

// 续点不能绕过外层超时。故意保留方向跨过长帧，确认不误发链尾奖励。
void ChainTimeout() {
  RhythmChart chart;
  chart.groups = {{0., .5, {{15, 4}}, true},
                  {0., .75, {{15, 4}}, false, true, true}};
  RhythmGame game(std::move(chart), 2, false);
  game.AdvanceFrame(0., .5f, {}, 16);
  game.AdvanceFrame(.5, .4f, Press(16, 16), 16);
  game.AdvanceFrame(.9, .01f, Press(0, 16), 16);
  Require(game.next == 2 && game.chain_bonus == 0 && game.score == 500,
          "late chain");
}

// 按原始微秒脚本时间重放 deep/offset/simulation.csv，检查每个采样点，
// 不利用输入结果反推校准或只检查最终分数。
void Reference(const fs::path& root, const fs::path& data) {
  const auto chart =
      RhythmChart::Read(DscScript::Load(root / "script/pv_832_easy.dsc"));
  std::ifstream csv(data / "simulation.csv");
  std::string line;
  std::getline(csv, line);
  int rows = 0;
  while (std::getline(csv, line)) {
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    int hz, offset, effective, frame, count;
    double observed, earliest, latest, nearest, remaining;
    Require(bool(row >> hz >> offset >> effective >> frame >> observed >>
                 earliest >> latest >> count >> nearest >> remaining),
            "simulation row");
    RhythmGame game(chart, 0, true);
    int hits = 0;
    double start = 0, last = 0, best = 1., closest = 0;
    for (int i = frame; i < 4 * hz; ++i) {
      const double time = double(i * 1000000LL / hz) / 1.e6;
      game.AdvanceFrame(time, i == frame ? 0.f : 1.f / hz, {}, offset);
      if (!game.Active(0))
        break;
      const float r = game.Remaining(0, time);
      if (std::abs(r) <= .03f) {
        if (!hits++)
          start = i * 1000. / hz;
        last = i * 1000. / hz;
      }
      if (std::abs(r) < std::abs(best)) {
        best = r;
        closest = i * 1000. / hz;
      }
    }
    Require(count == hits && std::abs(earliest - start) < .001 &&
                std::abs(latest - last) < .001 &&
                std::abs(closest - nearest) < .001 &&
                std::abs(best * 1000. - remaining) < .00001,
            "offset sample " + line);
    ++rows;
  }
  Require(rows > 0, "missing calibration samples");
  std::cout << rows << " offset simulations passed\n";
}

// full/walk.csv 的两种 HARD 模型只统计基础和连击。EASY 同时覆盖原谱
// 与关闭奖励区的对照。只按输入方向重放，不把期望码注入判定器。
void Walk(const fs::path& root, const fs::path& file) {
  std::ifstream csv(file);
  std::string line;
  std::getline(csv, line);
  std::optional<RhythmGame> game;
  std::string model;
  int tick = 0, checks = 0;
  while (std::getline(csv, line)) {
    std::istringstream row(line);
    std::array<std::string, 13> col;
    for (auto& item : col)
      Require(bool(std::getline(row, item, ',')), "invalid walk row");
    const bool hard = col[0].starts_with("hard");
    if (col[0] != model) {
      model = col[0];
      const auto path =
          root / "script" / (hard ? "pv_043_hard.dsc" : "pv_832_easy.dsc");
      auto chart = RhythmChart::Read(DscScript::Load(path));
      if (model == "easy_no_section")
        for (auto& group : chart.groups)
          group.bonus = false;
      tick = int(std::floor(chart.groups.front().spawn * 60.)) - 1;
      game.emplace(std::move(chart), hard ? 2 : 0, false);
    }
    auto& g = *game;
    const auto index = g.next;
    bool sent = false;
    const auto& group = g.chart.groups.at(index);
    // walk 的示例把 12/13 写作 W/D。按 full/INPUT.md 的通道表独立投影为左/右滑，
    // 保留表中实际的漏键组合，不把错误示例键写进产品映射。
    int mask = std::stoi(col[4], nullptr, 0) >> 6;
    if (col[2] == "12" || col[2] == "13")
      mask = col[2] == "12" ? 16 : 32;
    while (g.next == index && tick / 60. < group.hit + .5) {
      const double now = tick++ / 60.;
      const bool press = !sent && now >= group.hit + .016 - .5 / 60.;
      const int edge = press ? mask : 0;
      g.AdvanceFrame(now, 1.f / 60.f, Press(edge, edge));
      sent |= press;
    }
    const int points =
        g.score - (hard ? g.life_bonus + g.hold_score + g.chain_bonus : 0);
    Require(g.next == std::stoul(col[1]) && g.last_code == std::stoi(col[5]) &&
                g.combo == std::stoi(col[6]) && points == std::stoi(col[12]),
            model + " group " + col[1] + " code " +
                std::to_string(g.last_code) + " points " +
                std::to_string(points));
    ++checks;
  }
  Require(checks == 1638, "missing full walk samples");
  std::cout << checks << " group comparisons against walk.csv passed\n";
}

// 全库用 60 Hz 推进倒计时，按离线预扫的到达时刻送边沿。
// 纯连滑续点只持键，检验实时路径不依赖为每个续点伪造按键。
void Integration(const fs::path& root) {
  std::size_t charts = 0, groups = 0, ticks = 0, peak = 0, slots = 0;
  for (const auto& entry : fs::directory_iterator(root / "script")) {
    if (entry.path().extension() != ".dsc")
      continue;
    const auto script = DscScript::Load(entry.path());
    for (int branch : {1, 2}) {
      auto chart = RhythmChart::Read(script, branch);
      if (chart.groups.empty())
        continue;
      RhythmGame g(std::move(chart), RhythmChart::DifficultyOf(script.name),
                   true);
      const auto& notes = g.chart.groups;
      int held = 0, judged = 0;
      const int end = int(std::ceil(notes.back().hit * 60.)) + 120;
      for (int frame = int(std::floor(notes.front().spawn * 60.)) - 1;
           frame <= end && g.next < notes.size(); ++frame) {
        const auto before = g.next;
        const auto& group = notes[before];
        const double time = frame / 60.;
        const bool due = time >= group.hit + .016 - .5 / 60.;
        const int press = due && !group.PureContinuation() ? group.Mask() : 0;
        if (press)
          held = press;
        auto input = Press(press, held);
        // 同向双滑必须实际维持两个不同来源。次端在前时，下一轮只保持，不伪造新按。
        if (group.notes.size() == 2 && group.notes[0].Slide() &&
            group.notes[0].lane == group.notes[1].lane && due) {
          input.slide_down[group.notes[0].lane - 4] = 3;
          if (g.hit_mask)
            input.pressed = input.pressed_keys = 0;
        }
        g.AdvanceFrame(time, 1.f / 60.f, input);
        ++ticks;
        peak = std::max(peak, g.ActiveEnd() - g.next);
        slots = std::max(slots, g.ActiveSlots());
        if (g.next == before)
          continue;
        if (!group.PureContinuation())
          ++judged;
        if (g.next != before + 1 || g.counts[0] != judged)
          throw std::runtime_error(
              script.name + " group " + std::to_string(before) + " frame " +
              std::to_string(frame) + " code " + std::to_string(g.last_code) +
              " error " + std::to_string(g.last_error));
        if (group.chain_end || (!group.chain_head && !group.continuation))
          held = 0;
      }
      Require(g.next == notes.size(), script.name + " unconsumed groups");
      Require(!g.DroppedTargets() && !g.ActiveSlots(),
              script.name + " slot overflow");
      g.Finish();
      ++charts;
      groups += g.next;
    }
  }
  Require(charts > 0, "no playable charts");
  std::cout << charts << " routes " << groups << " groups " << ticks
            << " frames, peak " << peak << " active groups, " << slots
            << " members\n";
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc > 2 && std::string_view(argv[2]) == "--hud") {
      Require(argc == 4, "usage: rhythm_frame_test ROM --hud HUD_DIRECTORY");
      fs::path root(argv[1]);
      if (!fs::is_directory(root / "script"))
        root /= "rom";
      ObservedLife(root, argv[3]);
      return 0;
    }
    Queue();
    PracticeStart();
    SlotBoundary();
    TimingAndScore();
    ChainTimeout();
    if (argc > 1) {
      fs::path root(argv[1]);
      if (!fs::is_directory(root / "script"))
        root /= "rom";
      PracticeScripts(root);
      SameDirection(root);
      OppositeDirections(root);
      ChainRelease(root);
      FinalHold(root);
      NoInput(root);
      std::cout << "5 chart scenarios passed\n";
      if (argc > 2) {
        Reference(root, argv[2]);
        if (argc > 3)
          Walk(root, argv[3]);
      } else
        Integration(root);
    }
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
