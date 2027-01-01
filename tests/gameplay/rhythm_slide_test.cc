#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "gameplay/rhythm.h"

namespace {

using namespace anydiva;

// 以物理槽和方向边沿分别构造采样，连按或换手时两者不一定同步。
RhythmInputFrame Sample(int edge, unsigned left, unsigned right) {
  RhythmInputFrame input;
  input.held = (left ? 16 : 0) | (right ? 32 : 0);
  input.pressed = edge;
  input.slide_down = {left, right};
  return input;
}

void Require(bool ok, const std::string& reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 固定相对时钟，方向、X 排列和成员顺序完全由传入谱面决定。
RhythmGame Pair(RhythmGroup group, float first_step = 1.f) {
  group.spawn = 0.;
  group.hit = group.flight_seconds = 1.f;
  RhythmGame g(RhythmChart{{group}}, 3, true);
  g.AdvanceFrame(0., first_step, {}, 16);
  return g;
}

// 输入一路只能点亮相应端点。两个槽同时保持时按原版的成员遍历顺序补齐。
void SameDirection(const RhythmGroup& pair) {
  const bool left = pair.notes[0].lane == 4;
  const int mask = left ? 16 : 32;
  const int first = (pair.notes[0].x < pair.notes[1].x) == left ? 0 : 1;
  const auto single = Sample(mask, left, !left);
  auto g = Pair(pair);
  g.AdvanceFrame(1., .14f, single);
  Require(g.next == 0 && !g.score && g.MemberHit(0, first) &&
              !g.MemberHit(0, 1 - first),
          "one source resolved both ends");
  g.AdvanceFrame(1.14, 0.f, Sample(0, left, !left));
  Require(g.next == 1 && !g.score && g.last_code == 8, "missing second source");

  auto both = Pair(pair);
  auto input = Sample(mask, left ? 3 : 0, left ? 0 : 3);
  both.AdvanceFrame(1., .02f, input);
  Require(both.next == (first == 0 ? 1u : 0u), "secondary slot ordering");
  input.pressed = 0;
  both.AdvanceFrame(1.02, .01f, input);
  Require(both.next == 1 && both.combo == 1 && both.last_code == 9 &&
              both.score == 1000 + (pair.bonus ? 10 : 0) &&
              both.slide_score == 1000,
          "held second source");

  auto late = Pair(pair);
  late.AdvanceFrame(1., .08f, single);
  late.AdvanceFrame(1.08, .01f, input);
  Require(late.last_code == 10 && late.score == 600 + (pair.bonus ? 10 : 0) &&
              late.slide_score == 600,
          "later direction did not supply the worse band");
}

// 内收和外开都允许跨轮补齐，重复输入同侧不能冒充另一端。
void Opposite(const RhythmGroup& pair) {
  for (bool left : {false, true}) {
    const int mask = left ? 16 : 32;
    auto g = Pair(pair);
    const auto input = Sample(mask, left, !left);
    g.AdvanceFrame(1., .04f, input);
    g.AdvanceFrame(1.04, .04f, input);
    Require(!g.next && !g.score && g.hit_mask == mask,
            "same edge counted twice");
    g.AdvanceFrame(1.08, .01f, Sample(mask ^ 48, !left, left));
    Require(g.next == 1 && g.last_code == 10 && g.slide_score == 600 &&
                std::abs(g.last_error - 80.) < .001,
            "crossed directions");
    auto miss = Pair(pair);
    miss.AdvanceFrame(1., .14f, input);
    miss.AdvanceFrame(1.14, 0.f, {});
    Require(miss.last_code == 8 && !miss.score,
            "opposite missing side treated as WRONG");
  }
  auto g = Pair(pair);
  g.AdvanceFrame(1., .01f, Sample(48, 1, 1));
  Require(g.next == 1 && g.score == 1000 + (pair.bonus ? 10 : 0) &&
              g.last_code == 9,
          "simultaneous opposite");

  // 先命中谱面第二项。第二项较差时沿用其偏差，两项同档时改取第一项。
  const bool first_left = pair.notes[0].lane == 4;
  const auto first = Sample(1 << pair.notes[0].lane, first_left, !first_left);
  const auto second = Sample(1 << pair.notes[1].lane, !first_left, first_left);
  auto fine = Pair(pair, .92f);
  fine.AdvanceFrame(.92, .08f, second);
  fine.AdvanceFrame(1., .01f, first);
  Require(fine.next == 1 && fine.last_code == 10 && fine.slide_score == 600 &&
              std::abs(fine.last_error + 80.) < .001,
          "second member's FINE replaced by first member's COOL");

  auto tied = Pair(pair, .98f);
  tied.AdvanceFrame(.98, .04f, second);
  tied.AdvanceFrame(1.02, .01f, first);
  Require(tied.next == 1 && tied.last_code == 9 && tied.slide_score == 1000 &&
              std::abs(tied.last_error - 20.) < .001,
          "tied slides did not use the first chart member's timing");
}

// 一轮输入只供给一次方向距离。连续八次能预充十一点，七次只够十点。
// 第一次更新只派发并推进，预充结束仍在 30 ms 早界外。
RhythmGame Precharge(int count, int steps, unsigned slots, int lane = 4) {
  RhythmChart chart;
  for (int i = 0; i < count; ++i)
    chart.groups.push_back(
        {0., .5 + i * .05, {{lane + 11, lane}}, i == 0, i > 0, i + 1 == count});
  RhythmGame g(std::move(chart), 3, true);
  g.life = 255;
  g.AdvanceFrame(0., .39f, {}, 16);
  for (int i = 0; i < steps; ++i)
    g.AdvanceFrame(
        .39 + i * .01, .01f,
        Sample(i ? 0 : 1 << lane, lane == 4 ? slots : 0, lane == 5 ? slots : 0),
        16);
  Require(!g.next, "chain judged before the inner window");
  return g;
}

// 预充后不再输入。纯续点只贡献基础分、距离奖励和满血分，不写普通判定桶。
void StoredDistance() {
  for (int lane : {4, 5}) {
    for (int steps : {7, 8}) {
      auto g = Precharge(11, steps, 3, lane);
      for (int i = 39 + steps; i < 120; ++i)
        g.AdvanceFrame(i * .01, .01f, {}, 16);
      const int n = steps == 8 ? 11 : 10;
      const int bonus = 5 * n * (n - 1) + (n == 11 ? 1000 : 0);
      Require(g.next == 11 && g.combo == 1 && g.counts[0] == 1 &&
                  g.life_bonus == n * 10 && g.chain_bonus == bonus &&
                  g.slide_score == n * 500 + bonus &&
                  g.score == n * 510 + bonus,
              "precharged distance, single bonus or full-life points");
    }
  }

  // 方向键在冻结的逻辑帧内保持不会灌满目标。
  auto paused = Precharge(2, 0, 0);
  for (int i = 0; i < 5; ++i)
    paused.AdvanceFrame(.39, 0.f, Sample(i ? 0 : 16, 1, 0), 16);
  paused.AdvanceFrame(.39, .11f, {}, 16);
  paused.AdvanceFrame(.50, .01f, {}, 16);
  Require(!paused.next, "zero-step input charged the chain");
}

// 已满后松手不能发失败音。真正漏过续点后重接仍有分，但不能恢复尾奖。
void Reconnect() {
  auto g = Precharge(4, 1, 1);
  g.AdvanceFrame(.40, .1f, {}, 16);
  g.AdvanceFrame(.50, .19f, {}, 16);
  Require(g.next == 1 && g.combo == 1 && g.Cues().size() == 1 &&
              g.Cues().front() == RhythmCue::kChainFirst,
          "precharged head missed or stopped on release");
  g.AdvanceFrame(.69, .01f, {}, 16);
  Require(g.next == 2 && !g.chain_bonus && g.Cues().size() == 1 &&
              g.Cues().front() == RhythmCue::kChainFailure,
          "expired point did not break the chain");
  g.AdvanceFrame(.70, .01f, Sample(16, 1, 0), 16);
  Require(g.next == 3 && g.chain_bonus == 10,
          "reconnect on a late correct edge");
  g.AdvanceFrame(.71, .01f, {}, 16);
  Require(g.next == 4 && g.chain_bonus == 30 && g.combo == 1 &&
              g.last_code == 0 && g.life == 255,
          "reconnected chain got tail bonus");
}

// 方向反转暂存为错键，70 ms 后的首次更新仍可先用正确方向纠正。
void ReverseEdge() {
  for (bool chain : {false, true}) {
    auto sample = Pair({0., 1., {{chain ? 15 : 12, 4}}, chain});
    sample.AdvanceFrame(1., .07f, Sample(32, 0, 1), 16);
    sample.AdvanceFrame(1.07, .01f, {}, 16);
    Require(!sample.next,
            "wrong direction committed at the inclusive boundary");
    auto correct = sample;
    correct.AdvanceFrame(1.08, .01f, Sample(16, 1, 0), 16);
    Require(correct.next == 1 && correct.last_code == (chain ? 0 : 1),
            "positive edge lost to prior reverse fallback");
    sample.AdvanceFrame(1.08, .01f, {}, 16);
    Require(sample.next == 1 && sample.last_code == 4 && sample.score == 250,
            "reverse fallback was not consumed after 70 ms");
  }
}

// 两段都已派发。第一段的尾点即使早已蓄满，也要截断剩余量，不能灌给
// 下一段。验证同方向重新起链与换向两种情况，避免隔离测试漏掉跨段影响。
void ChainBoundary() {
  for (int lane : {4, 5}) {
    RhythmChart chart;
    chart.groups = {{0., .5, {{15, 4}}, true},
                    {0., .55, {{15, 4}}, false, true, true},
                    {0., .62, {{lane + 11, lane}}, true},
                    {0., .67, {{lane + 11, lane}}, false, true, true}};
    RhythmGame g(std::move(chart), 3, true);
    g.AdvanceFrame(0., .39f, {}, 16);
    for (int i = 39; i < 100; ++i) {
      const auto input =
          i < 46 ? Sample(i == 39 ? 48 : 0, 1, 1) : RhythmInputFrame{};
      g.AdvanceFrame(i * .01, .01f, input, 16);
    }
    Require(g.next == 4 && g.chain_bonus == 1010 && g.slide_score == 2010 &&
                g.counts[0] == 1 && g.counts[5] == 1,
            "distance leaked to a separately dispatched chain");
  }
}

void CheckPair(const RhythmGroup& pair) {
  if (pair.notes[0].lane == pair.notes[1].lane)
    SameDirection(pair);
  else
    Opposite(pair);
}

// 对原始 DSC 每个双滑组分别测试方向、端点顺序和部分命中，不修改源谱面的类型与坐标。
void Scan(std::filesystem::path root) {
  if (!std::filesystem::is_directory(root / "script"))
    root /= "rom";
  std::array<int, 4> count{};
  for (const auto& entry :
       std::filesystem::directory_iterator(root / "script")) {
    if (entry.path().extension() != ".dsc")
      continue;
    const auto chart = RhythmChart::Read(DscScript::Load(entry.path()));
    for (const auto& pair : chart.groups) {
      if (pair.notes.size() != 2 || !pair.notes[0].Slide() ||
          !pair.notes[1].Slide())
        continue;
      CheckPair(pair);
      auto a = pair.notes[0], b = pair.notes[1];
      if (a.x > b.x)
        std::swap(a, b);
      ++count[a.lane == b.lane ? a.lane - 4 : a.lane == 4 ? 2 : 3];
    }
  }
  for (int n : count)
    Require(n > 0, "missing slide family");
  std::cout << "Dual slides, left " << count[0] << ", right " << count[1]
            << ", outward " << count[2] << ", inward " << count[3] << '\n';
}

}  // namespace

int main(int argc, char** argv) try {
  for (int a : {4, 5})
    for (int b : {4, 5})
      for (float x : {60.f, 420.f})
        CheckPair({0., 1., {{a + 8, a, x}, {b + 8, b, 480.f - x}}});
  StoredDistance();
  Reconnect();
  ChainBoundary();
  ReverseEdge();
  if (argc > 1)
    Scan(argv[1]);
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
