#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "gameplay/hold_state.h"
#include "gameplay/rhythm.h"

namespace anydiva {

// 只隔离目标判定，四路来源、先续后判、HUD 及分数回写均调用正式演奏方法。
struct RhythmScoreProbe {
  RhythmGame game{{}, 3, false};
  double time{};
  int held{};

  // 按给定的单精度时间步推进一轮，首次命中发生在该步的持续处理之后。
  void Step(float dt, int mask, const HoldState::Sources& fresh,
            const HoldState::Sources& down) {
    time += dt;
    held = mask;
    game.BeginHoldFrame(time, dt, 0, mask, fresh, down);
  }

  // 只登记当前已决成员，保留尚未齐全的同押和本组的历史来源。
  void Member(bool slide = false) { game.RecordHoldMember(time, slide); }

  // 完成一次组判，参数只指定本组需要加入 HOLD 的逻辑轨道。
  void Resolve(int add) {
    RhythmGroup group;
    for (int lane = 0; lane < 4; ++lane)
      if (add & (1 << lane))
        group.notes.push_back({4 + lane, lane});
    game.AppendHold(group, time, held);
    game.hold_.ClearGroup();
  }
};

namespace {
namespace fs = std::filesystem;
using Sources = HoldState::Sources;

// Release 测试同样拒绝静默跳过失败用例。
void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 用不同物理来源模拟首段、换手、分次补齐、重按收尾及新段重启。
void SourceTransitions() {
  RhythmScoreProbe p;
  const auto& game = p.game;
  constexpr std::uint64_t chord = std::uint64_t{1} << 37;
  p.Step(0.f, 1, {1}, {1});
  p.Member();
  p.Step(.01f, 3, {0, 2}, {1, 2});
  p.Member();
  p.Resolve(3);
  p.Step(.2f, 3, {chord, chord}, {chord, chord});
  Check(game.hold_mask == 3 && game.hold_score == 240,
        "Same-step handoff lost a source");
  p.Member(true);
  p.Resolve(0);
  Check(game.hold_mask == 3, "Slide retriggered HOLD");
  p.Step(.1f, 3, {1}, {1, chord});
  Check(game.hold_score == 360, "Old HOLD must receive this step first");
  p.Member();
  Check(!game.hold_mask && game.HoldVisual().end == p.time,
        "Fresh face did not stop the active HOLD");
  p.Resolve(1);
  Check(
      game.hold_mask == 1 && game.hold_origin == 360 && !game.HoldVisual().mask,
      "Same-step re-entry did not reset the old HUD and timer");
  p.Step(.2f, 1, {}, {chord});
  Check(!game.hold_mask && game.hold_score == 360,
        "Already-held, unregistered source continued a new HOLD");

  // 先按的 HOLD 成员在整组完成前已经释放，不能凭当前逻辑状态重建初始来源。
  p.Step(0.f, 1, {1}, {1});
  p.Member();
  p.Step(.02f, 2, {0, 2}, {0, 2});
  p.Member();
  p.Resolve(3);
  Check(game.hold_mask == 3, "Completed chord lost the released member");
  p.Step(.4f, 2, {}, {0, 2});
  Check(!game.hold_mask && game.hold_score == 360,
        "Released chord was credited for its final update");
}

// 先跨越门槛再追加，验证按段保留计分、重叠拒绝和发满奖前同帧重开。
void SegmentTransitions() {
  RhythmScoreProbe p;
  const auto& game = p.game;
  p.Step(0.f, 1, {1}, {1});
  p.Member();
  p.Resolve(1);
  p.Step(.15f, 3, {0, 1}, {1, 1});
  p.Member();
  p.Resolve(2);
  Check(game.hold_score == 0 && game.HoldVisual().added,
        "Extension paid an initial segment below the threshold");
  p.Step(.15f, 7, {0, 0, 1}, {1, 1, 1});
  p.Member();
  p.Resolve(4);
  Check(game.hold_score == 180 && game.hold_mask == 7,
        "New segment retained the initial delay");
  p.Step(.2f, 15, {0, 0, 0, 1}, {1, 1, 1, 1});
  p.Member();
  p.Resolve(9);
  Check(game.hold_mask == 7 && game.hold_score == 540,
        "Partially overlapping HOLD was partially appended");
  p.Step(4.8f, 15, {0, 0, 0, 2}, {1, 1, 1, 2});
  Check(!game.hold_mask && game.hold_score == 9180 && !game.max_award &&
            game.HoldVisual().full,
        "Normal five-second update must only queue MAX");
  p.Member();
  p.Resolve(8);
  p.Step(.2f, 8, {}, {0, 0, 0, 2});
  Check(game.hold_score == 9300 && game.score == 9300 && !game.max_award,
        "New HOLD retained the previous pending award");
}

// 用四个独立的物理来源驱动正式队列。标记曲终的同一轮仍会先处理旧 HOLD。
RhythmInputFrame Buttons(int pressed, int held, bool pv_end = false) {
  RhythmInputFrame input;
  input.pressed = input.pressed_keys = pressed;
  input.held = input.source_keys = held;
  input.pv_end = pv_end;
  for (int lane = 0; lane < 4; ++lane) {
    input.fresh[lane] = pressed & (1 << lane);
    input.down[lane] = held & (1 << lane);
  }
  return input;
}

// 单键从 0.25 秒开始，先经过 elapsed 秒。16 ms 只用于初始化目标时抵消固定修正。
RhythmGame StartHold(float elapsed) {
  RhythmChart chart;
  chart.groups = {{0., .25, {{4, 0}}}};
  RhythmGame game(std::move(chart), 3, false);
  game.AdvanceFrame(0., .25f, {}, 16);
  game.AdvanceFrame(.25, 0.f, Buttons(1, 1), 16);
  game.AdvanceFrame(.25 + elapsed, elapsed, Buttons(0, 1));
  Check(game.next == 1 && game.hold_mask == 1 && game.last_code == 0,
        "Failed to start a scored HOLD");
  return game;
}

// 242AB6 检查的是派发前已有的活动标志。冻结分数、松手或本轮才越过门槛均不补时。
void FinalStep() {
  for (const auto& [offset, expected] :
       {std::pair{-300, 490}, {-100, 370}, {0, 310}, {100, 250}, {300, 130}}) {
    auto game = StartHold(.2f);
    game.AdvanceFrame(.46, .01f, Buttons(0, 1, true), offset);
    Check(game.hold_score == expected && game.score == 500 + expected,
          "Wrong end compensation at offset " + std::to_string(offset));
    game.AdvanceFrame(.46, 0.f, Buttons(0, 1, true), offset);
    Check(game.hold_score == expected, "Duplicate end compensation");
  }
  auto early = StartHold(HoldState::kInitialDelay);
  early.AdvanceFrame(.5, 1.f / 60.f, Buttons(0, 1, true));
  Check(early.hold_score == 110,
        "Initial threshold skipped on the ending frame");
  auto released = StartHold(.2f);
  released.AdvanceFrame(.46, .01f, Buttons(0, 0, true));
  Check(released.hold_score == 120 && !released.hold_mask,
        "Release on the ending frame received time");
  auto frozen = StartHold(.2f);
  frozen.FreezeScore();
  frozen.AdvanceFrame(.46, .01f, Buttons(0, 1, true));
  Check(frozen.hold_score == 130 && frozen.ResultScore().hold == 120,
        "Frozen score still enabled the ending adjustment");
}

// 27333A 仅当补时为正才立即发满奖。普通 4.995 秒能量化到 3000，但尚未达到 5 秒。
void FinalMax() {
  auto immediate = StartHold(4.8f);
  immediate.AdvanceFrame(5.06, .01f, Buttons(0, 1, true), 100);
  Check(immediate.hold_score == 4500 && immediate.score == 5000 &&
            !immediate.hold_mask && immediate.HoldVisual().full,
        "MAX was not included in the compensated update");
  immediate.AdvanceFrame(5.07, .01f, {});
  Check(immediate.hold_score == 4500, "Compensated MAX paid twice");
  auto pending = StartHold(4.995f);
  Check(pending.hold_score == 3000 && !pending.HoldVisual().full,
        "Rounded points completed HOLD before five seconds");
  pending.AdvanceFrame(5.251, .006f, Buttons(0, 1, true), 300);
  Check(pending.hold_score == 3000 && pending.HoldVisual().full,
        "A zero end adjustment bypassed the pending MAX state");
  pending.AdvanceFrame(5.26, .009f, {});
  Check(pending.hold_score == 4500, "Missing deferred MAX");
}

// 追加不清 H+3D，但新开的首段若未过门槛，显示追加动画还不足以取得曲终补时。
void FinalExtension() {
  for (float first : {.15f, .25f}) {
    RhythmChart chart;
    chart.groups = {{0., .25, {{4, 0}}}, {0., .25 + first, {{5, 1}}}};
    RhythmGame game(std::move(chart), 3, false);
    game.AdvanceFrame(0., .25f, {}, 16);
    game.AdvanceFrame(.25, first, Buttons(1, 1), 16);
    game.AdvanceFrame(.25 + first, first, Buttons(2, 3), 16);
    Check(game.hold_mask == 3 && game.HoldVisual().added,
          "Failed to extend on the previous update");
    game.AdvanceFrame(.35 + first, .1f, Buttons(0, 3, true));
    Check(game.hold_score == (first < .2f ? 120 : 630),
          "Wrong eligibility after adding a second HOLD");
  }
}

// 26D12A 排除的是错键和漏键。SAFE、SAD 虽然断连，仍可开 HOLD 并续计。
void Eligibility() {
  for (const auto& [late, code] : {std::pair{.09f, 2}, {.11f, 3}, {.15f, 8}}) {
    RhythmChart chart;
    chart.groups = {{0., .25, {{4, 0}}}};
    RhythmGame game(std::move(chart), 3, false);
    game.AdvanceFrame(0., .25f + late, {}, 16);
    game.AdvanceFrame(.25 + late, .01f, Buttons(1, 1), 16);
    game.AdvanceFrame(.45 + late, .2f, Buttons(0, 1), 16);
    Check(game.last_code == code && !game.combo &&
              game.hold_score == (code == 8 ? 0 : 120),
          "Wrong hold eligibility at judgement " + std::to_string(code));
  }
}

// 使用原版单精度加法逐轮驱动，不用理论时间乘刷新率来替代实际边界。
void RunTicks(int keys, int hz, int first, int points, int cap, int subtotal,
              int pending, int total) {
  RhythmScoreProbe p;
  const auto& game = p.game;
  const int held = (1 << keys) - 1;
  Sources sources{};
  for (int lane = 0; lane < keys; ++lane)
    sources[lane] = 1;
  p.Step(0.f, held, sources, sources);
  p.Member();
  p.Resolve(held);
  const float dt = 1.f / hz;
  for (int i = 1; i <= cap; ++i) {
    p.Step(dt, held, {}, sources);
    if (i < first)
      Check(!game.hold_score && !game.HoldVisual().mask,
            "Initial threshold paid too early");
    if (i == first)
      Check(game.hold_score == points && game.HoldVisual().mask == held,
            "Initial payment or HUD did not appear on the expected update");
    if (i < cap)
      Check(game.hold_mask == held, "MAX became available below five seconds");
  }
  Check(game.hold_mask == 0 && game.hold_score == subtotal && !game.max_award,
        "Wrong subtotal or pending MAX state");
  p.Step(dt, 0, {}, {});
  Check(game.hold_score == total && game.score == total &&
            game.max_award == pending && game.max_award_time == p.time,
        "MAX was not paid on the next update");
  p.Step(dt, 0, {}, {});
  Check(game.hold_score == total && game.score == total, "Duplicate MAX");
}

using Row = std::vector<std::string>;

// 逆向表均为无引号、定列数的数字和短标签。拒绝截断行和空文件。
std::vector<Row> ReadRows(const fs::path& file, std::size_t columns) {
  std::ifstream stream(file);
  std::string line;
  Check(bool(std::getline(stream, line)), "Missing reference table");
  std::vector<Row> rows;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    std::istringstream input(line);
    auto& row = rows.emplace_back();
    for (std::string cell; std::getline(input, cell, ',');)
      row.push_back(cell);
    Check(row.size() == columns, "Malformed reference row");
  }
  return rows;
}

// gates.csv 只列出第 4 和 7 类 HOLD，对应内部逻辑轨道 0 与 3。
Sources Pair(const std::string& token) {
  Sources result{};
  std::istringstream input(token);
  Check(bool(input >> result[0] >> result[3]), "Malformed HOLD source pair");
  return result;
}

// 按原版初始状态构造 17 个来源场景。备选掩码、暂停和强制屏蔽不从普通输入推断。
void CheckGates(const fs::path& root) {
  const auto rows = ReadRows(root / "full/hold/gates.csv", 17);
  Check(rows.size() == 17, "Incomplete source vectors");
  for (const auto& r : rows) {
    const int mask = std::stoi(r[1], nullptr, 16) >> 6;
    HoldState hold;
    hold.BeginFrame(0, 0, Pair(r[3]), {});
    hold.RecordMember(0, false);
    hold.Register(0, mask);
    hold.ClearGroup();
    const bool ok = hold.BeginFrame(mask, mask, Pair(r[6]), Pair(r[5]));
    Check(ok == (r[8] == "1"), "Wrong source intersection in " + r[0]);
    if (!ok || r[13].empty() || r[14] == "21")
      continue;
    const int kind = std::stoi(r[13]);
    const bool slide = (kind >= 11 && kind <= 17) || (kind >= 22 && kind <= 24);
    Check(hold.RecordMember(mask, slide) ==
              (r[16] == "tick_then_retrigger_finish"),
          "Wrong member retrigger in " + r[0]);
  }
}

// 原版逆向矩阵覆盖四种键数与六种更新频率，达到边界的步数随累积误差变化。
void CheckTicks(const fs::path& root) {
  const auto rows = ReadRows(root / "deep/hold/ticks.csv", 11);
  Check(rows.size() == 24, "Incomplete HOLD timing vectors");
  for (const auto& r : rows)
    RunTicks(std::stoi(r[0]), std::stoi(r[2]), std::stoi(r[3]), std::stoi(r[5]),
             std::stoi(r[6]), std::stoi(r[8]), std::stoi(r[9]),
             std::stoi(r[10]));
}

// 逆向表假设每组精确到点、每段只更新一次。到达时直接派发，隔离飞行时钟，
// 让正式判定根据谱面的目标类型自行计算本组要登记的 HOLD，不能把期望值传入。
void CheckSequence(std::span<const Row> sequence) {
  RhythmChart chart;
  for (const auto& row : sequence) {
    auto& group = chart.groups.emplace_back();
    group.spawn = group.hit = std::stod(row[6]) * 1.e-9;
    std::istringstream types(row[3]);
    for (int kind; types >> kind;) {
      Check(kind >= 0 && kind <= 7, "Invalid HOLD type");
      group.notes.push_back({kind, kind % 4});
      ++chart.targets;
    }
  }
  RhythmGame game(std::move(chart), 3, false);
  Sources saved{};
  for (const auto& row : sequence) {
    const auto lanes = [&](int column) {
      return std::stoi(row[column], nullptr, 16) >> 6;
    };
    Check(game.hold_mask == lanes(8), "Unexpected previous HOLD mask");
    const auto& group = game.chart.groups.at(game.next);
    Check(group.Mask(true) == lanes(10), "Unexpected chart HOLD mask");
    auto input = Buttons(lanes(9), lanes(8) | lanes(9));
    input.down = saved;
    // 瞬时成员在下一轮前松开，持续成员用另一个来源重按。
    for (int lane = 0; lane < 4; ++lane) {
      if (input.pressed & (1 << lane)) {
        input.fresh[lane] = saved[lane] ? 2 : 1;
        input.down[lane] |= input.fresh[lane];
      }
    }
    const int before = game.hold_score;
    game.AdvanceFrame(group.hit, static_cast<float>(std::stod(row[7]) * 1.e-9),
                      input, 16);
    Check(game.hold_score - before == std::stoi(row[11]) &&
              game.hold_score == std::stoi(row[12]) &&
              game.hold_mask == lanes(14) &&
              (!game.hold_mask ||
               game.HoldVisual().added == (row[13] == "extend")),
          "Live HOLD mismatch at " + row[0] + " group " + row[1]);
    for (int lane = 0; lane < 4; ++lane)
      saved[lane] = (game.hold_mask & (1 << lane)) ? input.down[lane] : 0;
  }
  Check(game.next == sequence.size(), "Unresolved HOLD sample");
}

// 每一份原谱独立开局。一个片段中各组之间的来源和计分状态必须连续保留。
void CheckExamples(const fs::path& root) {
  const auto rows = ReadRows(root / "deep/hold/examples.csv", 15);
  Check(rows.size() == 8, "Incomplete real HOLD sequences");
  std::size_t first = 0;
  while (first < rows.size()) {
    auto end = first + 1;
    while (end < rows.size() && rows[end][0] == rows[first][0])
      ++end;
    CheckSequence(std::span(rows).subspan(first, end - first));
    first = end;
  }
}
}  // namespace
}  // namespace anydiva

// 不带参数可在没有原始资源的机器上运行。可选参数指向原始 gameplay 资料目录。
int main(int argc, char** argv) try {
  using namespace anydiva;
  SourceTransitions();
  SegmentTransitions();
  FinalStep();
  FinalMax();
  FinalExtension();
  Eligibility();
  RunTicks(1, 60, 11, 110, 300, 3000, 1500, 4500);
  RunTicks(2, 30, 6, 240, 151, 6000, 3000, 9000);
  if (argc > 2)
    throw std::invalid_argument("Usage: rhythm_hold_test [gameplay]");
  if (argc == 2) {
    CheckGates(argv[1]);
    CheckTicks(argv[1]);
    CheckExamples(argv[1]);
    std::cout << "17 source, 24 timing and 8 chart vectors passed\n";
  }
  std::cout << "HOLD tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
