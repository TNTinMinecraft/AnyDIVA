// CPU 隔离实验，比较一次人为缺失显示更新后不同输入策略的姿态。所有时间均为模拟值。
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/model.h"
#include "physics/solver_internal.h"
#include "physics/wind.h"
#include "player/actor_clock.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::rig {
struct OsageFixture {
  struct State {
    double frame;
    Vec head;
    Vec tip;
  };

  // 角色位移和局部摆动分开计算。取同一条主束的写骨末端，避免把渲染层级混入。
  static State Read(const ActorRig& actor, const std::string& name) {
    const auto& sim = *actor.Physics().impl_;
    if (!actor.PoseValid() || actor.Pose().layers.empty())
      throw std::runtime_error("No valid pose");
    const auto& pose = actor.Pose();
    const auto head = Mul(pose.model, pose.joints.at(actor.BoneKey(13)));
    for (const auto& c : sim.chains) {
      if (c.external != name || c.nodes.empty())
        continue;
      const auto& draw = sim.scratch.at(c.first + c.nodes.size() - 1);
      const auto tip = Pos(solver::Shifted(draw.world, draw.span));
      return {pose.layers.front().frame, Pos(head),
              TransformPoint(Inverse(head), tip)};
    }
    throw std::runtime_error("Unknown chain " + name);
  }
};
}  // namespace anydiva::rig

namespace {
using namespace anydiva;
using namespace anydiva::rig;
using State = OsageFixture::State;
using Clock = std::chrono::steady_clock;
using player::ActorClock;
constexpr int kBefore = 600;
constexpr int kResume = 606;
constexpr int kCheck = 647;
constexpr int kEnd = 658;

void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 仅改变呈现顺序。用 cap 模拟旧版，把 100 ms 截成四拍；直接回放已知 M 是独立对照。
enum class Mode {
  kContinuous,
  kCap,
  kReset,
  kMeasured,
  kLive,
  kHidden,
  kJitter
};

struct Observation {
  State pose;
  int intermediate;
  float ratio;
  double cpu_ms;
};

using Trace = std::vector<Observation>;

// 主画面只在时钟前进后提交最终姿态，历史取景不会改变共享演员。
Trace Run(ActorRig& actor, Mode mode) {
  actor.ResetPhysics();
  ActorClock clock;
  Trace trace(kEnd + 1);
  double sampled = -999.;
  for (int tick = 0; tick <= kEnd; ++tick) {
    const bool gap = tick > kBefore && tick < kResume;
    if (gap && mode != Mode::kContinuous && mode != Mode::kHidden)
      continue;
    const double seconds = tick / 60.;
    if (mode == Mode::kMeasured && tick == kResume)
      clock.BeginMeasured(seconds, float(kResume - kBefore));
    else
      clock.Begin(seconds, tick > 0, 0.);
    if (gap && mode == Mode::kHidden)
      continue;
    if (tick == kResume && mode == Mode::kJitter) {
      // 比上一画面晚、又早于本拍的照片，以前会错误走入一次固定步重演。
      const double photo = seconds - .5 / 60.;
      Require(photo > sampled && !clock.IsCurrent(photo) &&
                  clock.IsCurrent(seconds),
              "Historical monitor sampled the live actor");
    }
    const auto begin = Clock::now();
    int intermediate = 0;
    auto advance = [&](double when, float ratio) {
      Require(when > sampled && when < seconds && ratio > 0,
              "Invalid intermediate pose");
      actor.Sample(when, ratio);
      sampled = when;
      ++intermediate;
    };
    const bool edge = tick == kResume;
    const float m = edge && mode == Mode::kCap ? 4.f
                    : edge && mode == Mode::kReset
                        ? 0.f
                        : clock.AdvancePose(sampled, advance);
    actor.Sample(clock.Time(), m);
    sampled = clock.Time();
    const double ms =
        std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    if (edge && mode == Mode::kJitter) {
      // 抖动、暂停和恢复不应消费下一步。若错误接受时刻，后续连续姿态也会偏离。
      clock.Begin(seconds - .003, true, 0.);
      Require(clock.IsCurrent(seconds) && clock.Ratio(seconds) == 0,
              "Small clock reversal changed accepted time");
      clock.Begin(seconds, false, 0.);
      clock.Reset();
      Require(clock.IsCurrent(seconds), "Pause shifted the actor");
    }
    if (tick >= kResume)
      trace[tick] = {OsageFixture::Read(actor, "c_tail_l_osg"), intermediate, m,
                     ms};
  }
  return trace;
}

// 对齐动画相位、头部世界位置与局部写骨尾端。时间成本只报告，不作为通过条件。
void Check(ActorRig& actor) {
  const auto reference = Run(actor, Mode::kContinuous);
  const auto single = Run(actor, Mode::kMeasured);
  std::cout
      << "mode,tick,M,intermediate,frame,head_world_mm,tip_local_mm,cpu_ms\n";
  for (const auto& [mode, label] : std::array{
           std::pair{Mode::kCap, "cap4"}, std::pair{Mode::kReset, "reset"},
           std::pair{Mode::kMeasured, "single"}, std::pair{Mode::kLive, "live"},
           std::pair{Mode::kHidden, "hidden"},
           std::pair{Mode::kJitter, "jitter"}}) {
    const auto trace = Run(actor, mode);
    for (int tick = kResume; tick <= kEnd; ++tick) {
      const auto& obs = trace[tick];
      const auto& ref = reference[tick].pose;
      const float head = Length(obs.pose.head - ref.head) * 1000;
      const float tip = Length(obs.pose.tip - ref.tip) * 1000;
      if (tick == kResume || tick == kCheck || tick == kEnd)
        std::cout << label << ',' << tick << ',' << obs.ratio << ','
                  << obs.intermediate << ',' << obs.pose.frame << ',' << head
                  << ',' << tip << ',' << obs.cpu_ms << '\n';
      if (mode == Mode::kCap && (tick == kResume || tick == kCheck))
        Require(std::abs(ref.frame - obs.pose.frame - 2.) < .001,
                "Cap control did not lose phase");
      if (mode == Mode::kMeasured && tick == kResume)
        Require(obs.intermediate == 0 && obs.ratio == 6,
                "Measured M was altered");
      // 实播长拍必须匹配同倍率的实测派发，包括其后各拍的粒子历史。
      if (mode == Mode::kLive || mode == Mode::kJitter) {
        const auto& raw = single[tick].pose;
        Require(obs.intermediate == 0 &&
                    std::abs(obs.ratio - single[tick].ratio) < .0001f &&
                    std::abs(obs.pose.frame - ref.frame) < .001 &&
                    head < .01f && Length(obs.pose.tip - raw.tip) * 1000 < .05f,
                "Live actor diverged from one measured update");
      }
      if (mode == Mode::kHidden) {
        Require(obs.intermediate == (tick == kResume ? 5 : 0) &&
                    std::abs(obs.ratio - 1.f) < .0001f,
                "Incorrect catch-up count or ratio");
        Require(std::abs(obs.pose.frame - ref.frame) < .001 && head < .01f &&
                    tip < .05f,
                "Playback drifted after stall");
      }
    }
  }
}
}  // namespace

// 从真实 HARD 谱面装配一次，所有模式使用相同造型。
int main(int argc, char** argv) {
  try {
    if (argc != 2)
      throw std::invalid_argument("Usage: actor_stall_test ROM");
    const auto rom = Rom::Open(argv[1]);
    const auto* source = rom.Find(44);
    if (!source)
      throw std::runtime_error("Missing PV044");
    const auto chart = std::find_if(
        source->charts.begin(), source->charts.end(),
        [](const Chart& c) { return c.exists && c.label == "HARD"; });
    if (chart == source->charts.end())
      throw std::runtime_error("Missing HARD chart");
    const auto song = source->ForChart(*chart);
    const auto timeline = ChartTimeline::Load(chart->path);
    WindTrack wind(rom, song, timeline);
    StageScene scene;
    ModelLoader loader(rom, scene);
    std::vector<Part> parts;
    ActorRig actor(0, "MIK:059", loader, parts, rom, song, timeline, wind);
    std::cout << std::setprecision(9);
    Check(actor);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
