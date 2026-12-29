#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "gameplay/rhythm.h"

namespace anydiva {

// 原始表直接指定采样时的倒计时。只置队首时钟，不替代派发后任何判定或计分。
struct RhythmScoreProbe {
  static void SetCountdown(RhythmGame& game, float remaining) {
    // 通过正式派发入口同时登记成员槽和脚本游标。直接插入倒计时会在
    // AdvanceFrame 中再次派发同一组，导致已判完的组又回到队首。
    const auto& group = game.chart.groups.at(0);
    game.DispatchTargets(group.spawn, 16);
    if (game.targets_.size() != 1 || game.ActiveSlots() != group.notes.size())
      throw std::runtime_error("Expected one dispatched group");
    game.targets_.front().remaining = remaining;
  }

  // 组结算会清空成员缓存，只有等待补按时才从这里读取中间结果。
  static bool Pending(const RhythmGame& game, int accumulated, int worst) {
    return game.accumulated_ == accumulated && game.worst_ == worst;
  }
};

namespace {
using Row = std::array<std::string, 13>;
namespace fs = std::filesystem;

// 两份固定列数的表均不带引号。保留 examples.csv 最后一列的空值。
std::vector<Row> ReadTable(const fs::path& file) {
  std::ifstream stream(file);
  std::string line;
  if (!std::getline(stream, line))
    throw std::runtime_error("Missing table: " + file.string());
  std::vector<Row> rows;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto& row = rows.emplace_back();
    std::istringstream input(line + ',');
    for (auto& field : row)
      if (!std::getline(input, field, ','))
        throw std::runtime_error("Truncated row in " + file.string());
    if (input.peek() != std::char_traits<char>::eof())
      throw std::runtime_error("Unexpected column in " + file.string());
  }
  return rows;
}

// 原版表把上右下左分别放在位 6–9，另有向右移四位的等价来源。
int Lanes(const std::string& hex) {
  int bits = std::stoi(hex, nullptr, 16);
  return ((bits >> 6) | (bits >> 2)) & 15;
}

// 每个案例只注入一组真实谱面成员，保留谱面顺序以区分同档平局。
RhythmGame MakeGame(const Row& example, const std::string& name) {
  RhythmChart chart;
  auto& group = chart.groups.emplace_back();
  group.spawn = std::stoll(example[5]) * 1e-5;
  group.hit = std::stoll(example[7]) * 1e-9;
  group.flight_seconds = static_cast<float>(group.hit - group.spawn);
  chart.longest_flight = group.flight_seconds;
  std::istringstream types(example[4]);
  for (int kind; types >> kind;) {
    if (kind < 0 || kind > 7)
      throw std::runtime_error("Not an ordinary face button: " + example[0]);
    group.notes.push_back({kind, kind % 4});
    ++chart.targets;
  }
  if (!chart.targets)
    throw std::runtime_error("No targets for " + example[0]);
  RhythmGame game(std::move(chart), RhythmChart::DifficultyOf(example[1]),
                  false);
  // full/test.js 仅这三个案例改变初始连击、满血或 ALMOST 开关。
  game.combo = name == "连击封顶" ? 9999 : 9;
  game.life = name == "四押满血" ? 255 : 127;
  game.assist = name != "同数量错一键关闭提示";
  return game;
}

// 同押允许跨轮补齐，期望成员结果来自逆向表。实际值只读取正式更新后的状态。
void Replay(const Row& example, const std::vector<Row>& trace) {
  const auto& name = trace.front()[0];
  auto game = MakeGame(example, name);
  const auto& group = game.chart.groups[0];
  std::array<int, 4> prior{21, 21, 21, 21};
  std::array<float, 4> snapshot{};
  int previous_ms = 0;
  for (std::size_t step = 0; step < trace.size(); ++step) {
    const auto& row = trace[step];
    auto check = [&](bool ok, const char* field) {
      if (!ok)
        throw std::runtime_error(name + " step " + row[2] + ": " + field);
    };
    check(row[1] == example[0] && std::stoul(row[2]) == step + 1,
          "inconsistent trace");
    const int late_ms = std::stoi(row[3]);
    const float late = static_cast<float>(late_ms / 1000.);
    const float dt = step == 0 ? 0.f : (late_ms - previous_ms) / 1000.f;
    previous_ms = late_ms;
    RhythmInputFrame input;
    input.pressed = input.held = Lanes(row[4]);
    input.pressed_keys = input.source_keys = input.pressed;
    for (int lane = 0; lane < 4; ++lane)
      if (input.pressed & (1 << lane))
        input.fresh[lane] = input.down[lane] = 1 << lane;
    RhythmScoreProbe::SetCountdown(game, -late);
    game.AdvanceFrame(group.hit + late, dt, input);

    int decided = 0, worst = -1;
    std::size_t first_worst = 0;
    std::istringstream codes(row[7]);
    for (std::size_t i = 0; i < group.notes.size(); ++i) {
      int code;
      check(bool(codes >> code), "missing member");
      check(prior[i] == 21 || prior[i] == code, "member was overwritten");
      if (code == 21)
        continue;
      if (prior[i] == 21)
        snapshot[i] = late;
      prior[i] = code;
      decided |= 1 << group.notes[i].lane;
      if (code > worst) {
        worst = code;
        first_worst = i;
      }
    }
    const bool complete = decided == group.Mask();
    check(game.next == (complete ? 1u : 0u), "completion");
    check(game.ActiveSlots() == (complete ? 0u : group.notes.size()),
          "active member count");
    if (!complete) {
      check(game.hit_mask == decided, "pending directions");
      check(RhythmScoreProbe::Pending(game, Lanes(row[8]), worst),
            "pending accumulated input or worst grade");
      check(game.score == 0 && game.last_code == 21, "premature score");
    } else {
      check(step + 1 == trace.size(), "unexpected sample after resolution");
      if (worst < 4)
        check(game.last_error == 1000. * snapshot[first_worst],
              "first worst member timestamp");
    }
  }
  const auto& last = trace.back();
  if (game.last_code != std::stoi(last[9]) ||
      game.last_almost != std::stoi(last[10]) ||
      game.score != std::stoi(last[11]) || game.hold_mask != Lanes(last[12]))
    throw std::runtime_error(name + ": unexpected code, ALMOST, score or HOLD");
  if (name == "连击封顶" && game.combo != 9999)
    throw std::runtime_error("Combo limit exceeded");
}

// 对照 full/test.js 生成的独立轨迹，缺少案例或采样时直接失败。
void Verify(const fs::path& root) {
  std::map<std::string, Row> examples;
  for (const auto& row : ReadTable(root / "examples.csv"))
    examples.emplace(row[0], row);
  const auto rows = ReadTable(root / "traces.csv");
  std::map<std::string, std::vector<Row>> cases;
  for (const auto& row : rows)
    cases[row[0]].push_back(row);
  if (cases.size() != 53 || rows.size() != 65)
    throw std::runtime_error("Incomplete ordinary button traces");
  for (const auto& [name, trace] : cases)
    Replay(examples.at(trace.front()[1]), trace);
  std::cout << cases.size() << " ordinary button cases, " << rows.size()
            << " frame samples passed\n";
}
}  // namespace
}  // namespace anydiva

// 命令行参数为本地 gameplay 资料目录，测试不加载游戏或图形后端。
int main(int argc, char** argv) try {
  if (argc != 2)
    throw std::invalid_argument("Usage: gameplay_reference_test gameplay");
  anydiva::Verify(std::filesystem::path(argv[1]) / "full");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
