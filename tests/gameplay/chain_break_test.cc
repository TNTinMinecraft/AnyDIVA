#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "gameplay/rhythm.h"

namespace {

using anydiva::DscScript;
using anydiva::RhythmChart;
using anydiva::RhythmCue;
using anydiva::RhythmGame;
using anydiva::RhythmGroup;
using anydiva::RhythmInputFrame;

constexpr double kLead = .116;
constexpr double kPulseStep = .005;
constexpr int kReleaseSteps = 15;

enum class Input { kHold, kRelease, kReconnect };

struct Summary {
  int charts{}, chains{}, points{};
  int released_full{}, limited{}, missed_head{}, missed_middle{};
};

// 以实际派发使用的飞行时间对齐输入，不拿预扫排序时刻替代脚本时钟。
double Arrival(const RhythmGroup& group) {
  return group.spawn + group.flight_seconds;
}

// 26B5E0 的每次按住量约为 25/16 点。前 15 轮均在最内窗之前，
// 直接用整数求可蓄满的前缀。超过当前派发总容量的部分当轮丢弃。
int FilledPrefix(const RhythmChart& chain, int steps) {
  const double start = Arrival(chain.groups.front()) - kLead;
  int sent = 0;
  int amount = 0;
  for (int i = 0; i < steps; ++i) {
    const double time = start + i * kPulseStep;
    while (sent < chain.targets && chain.groups[sent].spawn <= time)
      ++sent;
    amount = std::min(16 * sent, amount + 25);
  }
  return amount / 16;
}

// 仅在物理键从松开变为按住的那一轮提供方向边沿。
RhythmInputFrame Sample(int lane, bool held, bool previous) {
  RhythmInputFrame input;
  if (held) {
    input.held = input.source_keys = 1 << lane;
    input.slide_down[lane - 4] = std::uint64_t{1} << (lane == 4 ? 8 : 12);
    if (!previous)
      input.pressed = input.pressed_keys = input.held;
  }
  return input;
}

// 持续输入按 60 Hz 推进。短脉冲使用 5 ms 的逻辑轮次以覆盖较长连滑。
// 早松只应命中已蓄满的前缀。重接在中间点超时后一轮起按至链尾。
void Play(const RhythmChart& chain, int difficulty, Input mode, int steps,
          int prefix) {
  RhythmGame game(chain, difficulty, false);
  const bool hold = mode == Input::kHold;
  const bool reconnect = mode == Input::kReconnect;
  const int lane = chain.groups.front().notes.front().lane;
  const int count = chain.targets;
  const double dt = hold ? 1. / 60 : kPulseStep;
  const double start = Arrival(chain.groups.front()) - kLead;
  const double end = Arrival(chain.groups.back()) + .2;
  int streak = 0;
  bool previous = false;
  for (int frame = 0; game.next < chain.groups.size(); ++frame) {
    const double time = start + frame * dt;
    const int index = static_cast<int>(game.next);
    auto fail = [&](std::string_view reason) {
      const char* name = hold ? "hold" : reconnect ? "reconnect" : "release";
      throw std::runtime_error(
          std::string(name) + " point " + std::to_string(index + 1) + " of " +
          std::to_string(count) + " at " + std::to_string(time) + " s, " +
          std::string(reason));
    };
    if (time > end)
      fail("stalled queue");
    const bool held = hold || frame < steps || (reconnect && index > prefix);
    const int score = game.slide_score;
    const int bonus = game.chain_bonus;
    // +16 ms 恰好抵消派发阶段的固定偏置，保留原谱实际相对间隔。
    game.AdvanceFrame(time, static_cast<float>(dt),
                      Sample(lane, held, previous), 16);
    previous = held;
    if (game.next == static_cast<std::size_t>(index)) {
      if (std::ranges::find(game.Cues(), RhythmCue::kChainFailure) !=
          game.Cues().end())
        fail("key release broke chain before a miss");
      continue;
    }
    if (game.next != static_cast<std::size_t>(index + 1))
      fail("multiple groups resolved in one step");

    const bool hit = index < prefix || (reconnect && index > prefix);
    const double late = time - Arrival(chain.groups[index]);
    if (hit ? (late < -.0301 || late > .1301)
            : (late < .1299 || late > .1301 + dt))
      fail("judgement outside expected timing");
    const bool complete = index == count - 1 && prefix == count;
    streak = hit && index ? std::min(streak + 1, 50) : 0;
    const int award = 10 * streak + (complete ? 1000 : 0);
    if (game.chain_bonus - bonus != award ||
        game.slide_score - score != award + (hit ? 500 : 0))
      fail("unexpected base points, streak or tail bonus");
    if (award && (game.slide_award.group != game.next - 1 ||
                  game.slide_award.points != award))
      fail("wrong award group or amount");
    const auto& cues = game.Cues();
    if (hit) {
      const auto expected = index == 0 ? RhythmCue::kChainFirst
                            : complete ? RhythmCue::kChainSuccess
                                       : RhythmCue::kChainSub;
      if (cues.size() != 1 || cues.front() != expected)
        fail("wrong chain hit sound");
    } else if (index == prefix && index > 0) {
      if (cues.size() != 1 || cues.front() != RhythmCue::kChainFailure)
        fail("missing break sound");
    } else if (!cues.empty()) {
      fail("repeated break sound");
    }
    if (game.counts[0] != (prefix > 0) || game.counts[5] != (prefix == 0) ||
        game.combo != (prefix > 0))
      fail("continuation changed ordinary judgement or combo");
  }
}

// 不足三点的链没有中段，改测漏掉首点后接上尾点。两者都不能恢复尾奖。
void CheckChain(const RhythmChart& chain, int difficulty, Summary& summary) {
  const int count = chain.targets;
  if (count < 2)
    throw std::runtime_error("no continuation");
  const int early = FilledPrefix(chain, kReleaseSteps);
  const int steps =
      count == 2 ? 0 : std::clamp(count * 8 / 25, 1, kReleaseSteps);
  const int before_miss = FilledPrefix(chain, steps);
  if (before_miss >= count - 1 || (count > 2 && before_miss == 0))
    throw std::runtime_error("invalid reconnect interval");

  Play(chain, difficulty, Input::kHold, 0, count);
  Play(chain, difficulty, Input::kRelease, kReleaseSteps, early);
  Play(chain, difficulty, Input::kReconnect, steps, before_miss);
  ++summary.chains;
  summary.points += count;
  summary.released_full += early == count;
  summary.limited += early < std::min(count, kReleaseSteps * 25 / 16);
  summary.missed_head += before_miss == 0;
  summary.missed_middle += before_miss != 0;
}

// 每段使用自己的原始组、派发秒、飞行时长及位置。只隔离相邻段的判定状态。
void Scan(const std::filesystem::path& path, Summary& summary) {
  const auto chart = RhythmChart::Read(DscScript::Load(path));
  const int difficulty = RhythmChart::DifficultyOf(path.filename().string());
  ++summary.charts;
  for (std::size_t i = 0; i < chart.groups.size();) {
    if (!chart.groups[i].chain_head && !chart.groups[i].continuation) {
      ++i;
      continue;
    }
    const auto start = i;
    try {
      RhythmChart chain;
      chain.music_start = chart.music_start;
      do {
        const auto& group = chart.groups.at(i++);
        if (group.notes.size() != 1 || !group.notes.front().Chain() ||
            group.chain_head != chain.groups.empty() ||
            group.continuation == chain.groups.empty() ||
            (!chain.groups.empty() &&
             group.Mask() != chain.groups.front().Mask()))
          throw std::runtime_error("unexpected chain layout");
        chain.groups.push_back(group);
        ++chain.targets;
      } while (!chain.groups.back().chain_end);
      CheckChain(chain, difficulty, summary);
    } catch (const std::exception& e) {
      throw std::runtime_error(path.filename().string() + " group " +
                               std::to_string(start + 1) + " " + e.what());
    }
  }
}

}  // namespace

// 按文件扫描普通分支，不依赖音频、显示设备或外部转换后的谱面。
int main(int argc, char** argv) try {
  if (argc != 2)
    throw std::invalid_argument("Usage: chain_break_test ROM");
  std::filesystem::path root(argv[1]);
  if (!std::filesystem::is_directory(root / "script"))
    root /= "rom";
  Summary summary;
  for (const auto& file : std::filesystem::directory_iterator(root / "script"))
    if (file.path().extension() == ".dsc")
      Scan(file.path(), summary);
  std::cout << summary.charts << " charts, " << summary.chains << " chains, "
            << summary.points << " points, " << summary.released_full
            << " fully charged on release, " << summary.limited
            << " dispatch limited, " << summary.missed_middle
            << " mid-chain reconnects, " << summary.missed_head
            << " head misses\n";
  if (!summary.chains)
    throw std::runtime_error("no chains found");
  if (summary.charts == 1061 &&
      (summary.chains != 6344 || summary.points != 61574 ||
       summary.missed_head != 53 || !summary.limited))
    throw std::runtime_error("chain coverage mismatch in the reference corpus");
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
