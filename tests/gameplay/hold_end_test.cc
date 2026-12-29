#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "gameplay/rhythm.h"
#include "resources/dsc.h"

namespace {
namespace fs = std::filesystem;
using anydiva::DscScript;
using anydiva::RhythmChart;
using anydiva::RhythmGame;
using anydiva::RhythmInputFrame;

struct Summary {
  int charts{}, playable{}, active{}, changed{}, max_paid{};
};

// 无论构建类型，一旦发现曲终前未判完、信号重复入账等问题都返回失败。
void Check(bool ok, const std::string& reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 只取脚本首次派发的 PV_END。不能把末个音符、OGG 尾部或 END 当作补时信号。
int EndTick(const DscScript& script) {
  for (const auto& command : script.commands) {
    if (command.op == 0)
      break;
    if (command.op == 32 && command.tick)
      return *command.tick;
  }
  throw std::runtime_error(script.name + " has targets but no timed PV_END");
}

// 用两套交替来源重按同一方向，已进入 HOLD 的其他方向持续按住。方向和来源槽
// 的顺序不同，按原包 defaults.csv 选取键盘槽，不依赖 SDL 或本机自定义键位。
class Player {
 public:
  RhythmInputFrame Sample(const RhythmGame& game, double time) {
    RhythmInputFrame input;
    input.held = game.hold_mask;
    if (game.next < game.chart.groups.size()) {
      const auto& group = game.chart.groups[game.next];
      const bool due =
          game.Active(game.next) && game.Remaining(game.next, time) <= 0.f;
      // 连滑续点只持续按住。双滑次端可能要等下一轮，此时保留来源，不再次按下。
      if (group.PureContinuation() || due || game.hit_mask) {
        input.held |= group.Mask();
        if (!group.PureContinuation() && !game.hit_mask)
          input.pressed = group.Mask();
        for (const auto& note : group.notes)
          if (note.Slide()) {
            auto& sources = input.slide_down[note.lane - 4];
            const int slot = note.lane == 4 ? 8 : 12;
            sources |= std::uint64_t{1} << (slot + (sources != 0));
          }
      }
    }
    constexpr std::array<int, 4> kFirstSlot{0, 6, 4, 2};
    for (int i = 0; i < 4; ++i) {
      if (input.pressed & (1 << i)) {
        const auto first = std::uint64_t{1} << kFirstSlot[i];
        keys_[i] = keys_[i] == first ? first << 1 : first;
        input.fresh[i] = keys_[i];
      }
      if (input.held & (1 << i))
        input.down[i] = keys_[i];
    }
    input.pressed_keys = input.pressed;
    input.source_keys = input.held;
    return input;
  }

 private:
  std::array<std::uint64_t, 4> keys_{};
};

// 用独立的每秒 60 档模型交叉核验最后一轮。零校准的补时正好是 18 档，
// 第一段须在本轮之前已过门槛，正补时触及五秒时每键立即发 1500。
int ExpectedDifference(const RhythmGame& game, float dt) {
  const auto keys = std::popcount(static_cast<unsigned>(game.hold_mask));
  const double elapsed = game.HoldSeconds();
  if (!keys || elapsed <= (game.HoldVisual().added ? 0. : 1.f / 6))
    return 0;
  const double normal = elapsed + dt;
  const double adjusted = normal + .3;
  auto units = [](double t) {
    return static_cast<int>(std::lround(std::min(t, 5.) * 60.));
  };
  const int max = adjusted >= 5. ? 1500 : 0;
  return keys * (10 * (units(adjusted) - units(normal)) + max);
}

// 复制最后一轮之前的状态，在同一组输入下开关曲终指令。对照组仍更新最后一步，
// 避免把正常持续分计入补偿差值。额外检查松手和冻结统计均不会获得补偿。
void Compare(const DscScript& script, int branch, int hz, int end_tick,
             double end, float dt, RhythmInputFrame input, RhythmGame& game,
             Summary& summary) {
  Check(game.next == game.chart.groups.size() && !game.failed,
        script.name + " unresolved or failed before PV_END at group " +
            std::to_string(game.next + 1));
  Check(game.counts[0] + game.counts[1] == game.JudgementCount(),
        script.name + " unexpected judgement before PV_END");
  const int mask = game.hold_mask;
  const double duration = game.HoldSeconds();
  const int original = game.hold_score;
  const int expected = ExpectedDifference(game, dt);
  auto control = game;
  control.AdvanceFrame(end, dt, input);
  input.pv_end = true;
  if (mask) {
    ++summary.active;
    auto released = game;
    RhythmInputFrame release;
    release.pv_end = true;
    released.AdvanceFrame(end, dt, release);
    Check(released.hold_score == original && !released.hold_mask,
          script.name + " credited released keys");
    auto frozen = game;
    frozen.FreezeScore();
    frozen.AdvanceFrame(end, dt, input);
    Check(frozen.hold_score == control.hold_score &&
              frozen.ResultScore().hold == original,
          script.name + " credited frozen result");
  }
  game.AdvanceFrame(end, dt, input);
  const int extra = game.hold_score - control.hold_score;
  const bool max_paid = mask && game.HoldVisual().full;
  Check(extra == expected && game.score - control.score == extra &&
            max_paid == (extra >= 1500) && game.life == control.life &&
            game.combo == control.combo,
        script.name + " end delta " + std::to_string(extra) + " expected " +
            std::to_string(expected));
  const auto score = game.score;
  game.Finish();
  Check(game.ResultScore().total == score &&
            game.ResultScore().hold == control.hold_score + extra,
        script.name + " changed score while settling");
  if (!mask)
    return;
  summary.changed += extra > 0;
  summary.max_paid += max_paid;
  std::cout << script.name << ',' << branch << ',' << hz << ',' << game.next
            << ',' << end_tick << ',' << script.MusicTick(branch) << ',' << end
            << ',' << game.chart.groups.back().hit << ',' << dt << ',' << mask
            << ',' << duration << ',' << original << ',' << control.hold_score
            << ',' << game.hold_score << ',' << extra << ',' << max_paid
            << '\n';
}

// 与正式播放共用 MUSIC_PLAY 原点和起始倒计时。末帧精确截到原始时间戳，
// 不把补足到下一固定步的间隔算作按住时间。
void Replay(const fs::path& path, int branch, int hz, Summary& summary) {
  const auto script = DscScript::Load(path);
  auto chart = RhythmChart::Read(script, branch);
  ++summary.charts;
  if (chart.groups.empty())
    return;
  ++summary.playable;
  const int tick = EndTick(script);
  const double end =
      (static_cast<double>(tick) - script.MusicTick(branch)) / 1e5;
  Check(end >= chart.groups.back().hit,
        script.name + " ends before last target");
  const double begin = std::min(-2.5, chart.groups.front().spawn - .25);
  RhythmGame game(std::move(chart), RhythmChart::DifficultyOf(script.name),
                  false);
  Player player;
  double last = begin;
  for (int frame = static_cast<int>(std::ceil(begin * hz));; ++frame) {
    const double time = std::min(end, static_cast<double>(frame) / hz);
    const float dt = static_cast<float>(time - last);
    const auto input = player.Sample(game, time);
    if (time == end) {
      Compare(script, branch, hz, tick, time, dt, input, game, summary);
      return;
    }
    game.AdvanceFrame(time, dt, input);
    last = time;
  }
}

// 输出 CSV 的每行只对应一份在曲终前一轮仍有活动 HOLD 的原谱。
// 汇总独立写入标准错误，便于调用方直接重定向表格。
void Run(fs::path root, int hz, int branch) {
  if (!fs::is_directory(root / "script"))
    root /= "rom";
  std::vector<fs::path> paths;
  for (const auto& file : fs::directory_iterator(root / "script"))
    if (file.path().extension() == ".dsc")
      paths.push_back(file.path());
  std::sort(paths.begin(), paths.end());
  std::cout
      << "file,branch,hz,groups,end_tick,music_tick,end_s,last_note_s,"
         "dt_s,mask,segment_s,previous_hold,control_hold,end_hold,delta,max_paid\n"
      << std::fixed << std::setprecision(9);
  Summary summary;
  for (const auto& path : paths)
    Replay(path, branch, hz, summary);
  Check(summary.playable > 0 && summary.active > 0,
        "No active holds found at PV_END");
  std::cerr << hz << " Hz branch " << branch << ": " << summary.charts
            << " charts, " << summary.playable << " playable, "
            << summary.active << " active, " << summary.changed << " adjusted, "
            << summary.max_paid << " MAX\n";
}
}  // namespace

// 默认回放普通分支 60 Hz，另可指定 30 或 120 Hz 和成功分支。
int main(int argc, char** argv) try {
  if (argc < 2 || argc > 4)
    throw std::invalid_argument("Usage: hold_end_test ROM [30|60|120] [1|2]");
  const int hz = argc > 2 ? std::stoi(argv[2]) : 60;
  const int branch = argc > 3 ? std::stoi(argv[3]) : 1;
  Check(hz == 30 || hz == 60 || hz == 120, "Invalid frame rate");
  Check(branch == 1 || branch == 2, "Invalid branch");
  Run(argv[1], hz, branch);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
