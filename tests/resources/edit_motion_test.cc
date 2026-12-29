#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "animation/motion.h"
#include "physics/osage_motion.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

// 独立报错便于定位哪一种编辑语义退化。
void Require(bool ok, const char* error) {
  if (!ok)
    throw std::runtime_error(error);
}

// 使用现代 DSC 的实际命令宽度，避免绕过上下文和分支分派。
ChartTimeline Track(std::initializer_list<std::int32_t> body) {
  std::vector<std::uint8_t> bytes;
  auto word = [&](std::uint32_t value) {
    for (int i = 0; i < 32; i += 8)
      bytes.push_back(static_cast<std::uint8_t>(value >> i));
  };
  word(0x16030121);
  word(1);
  word(0);
  word(25);
  for (auto value : body)
    word(value);
  word(0);
  return ChartTimeline::Project(DscScript::Decode(bytes));
}

// 保留脚本起点的强制重选，即使 27 被暂存到非零时刻才提交。
void ResumeSelection() {
  auto tl =
      Track({44,    0,  27, 1,   1000,   0,  0, 1,     25000, 44,  1,   1,
             50000, 27, 1,  500, 0,      0,  1, 75000, 91,    1,   600, 0,
             0,     0,  0,  1,   100000, 91, 1, 700,   0,     250, 0,   0});
  Require(tl.motions.size() == 4 && !tl.motions[0].resume_edit &&
              tl.motions[1].resume_edit && tl.motions[2].resume_edit &&
              !tl.motions[3].resume_edit,
          "Edit reselection flag");
}

// 46 不产生目线或旋转。7、27 替换隐藏槽的旧暂存，77 和 91 直接提交。
void Visibility() {
  auto tl = Track({46, 1,  11,    22,     44,   2,     27,    4,    500, 0,
                   0,  1,  10000, 7,      1,    3,     -1,    1000, 1,   20000,
                   64, 1,  300,   27,     2,    500,   1,     250,  1,   30000,
                   77, -1, -10,   2,      1300, 1,     40000, 91,   1,   0,
                   0,  -5, 3,     7,      1,    50000, 44,    -1,   1,   100000,
                   44, 1,  1,     110000, 44,   1});
  Require(tl.routed[2] && tl.faces.empty() && !tl.Place(0, .5) &&
              !tl.Place(1, .5)->visible && tl.Place(1, 1)->visible &&
              tl.Place(1, 1)->yaw == 0 && tl.motions.size() == 3,
          "AIM actor, EDIT_DISP or queue consumption");
  const auto& loop = tl.motions[0];
  Require(loop.performer == 1 && loop.time == .3 && loop.index == 0 &&
              loop.loop && loop.start_permille == 1000 && loop.rate == 1 &&
              loop.blend_seconds == .2,
          "Hidden loop, clamp, rate or smoothing reset");
  Require(tl.motions[1].loop && tl.motions[1].rate == 0 &&
              tl.motions[1].start_permille == 0,
          "EDIT_MOTION_F hidden dispatch");
  const auto& restored = tl.motions[2];
  Require(restored.time == 1 && restored.index == 2 && !restored.loop &&
              restored.previous == 1 && restored.rate == .5f &&
              std::abs(restored.blend_seconds - .3) < 1.e-6 &&
              restored.FrameAt(1, 121) == 30,
          "Restored phase or premature playback");
  const auto saved = Track({4, 1,    0, 8,      1,  2, 1,  50000, 7,    1, 2,
                            0, 1000, 1, 150000, 44, 1, 27, 1,     1000, 0, 0});
  Require(saved.motions.size() == 2 && saved.motions[0].time == 1.5 &&
              saved.motions[0].SkinFrame() == 30 &&
              saved.motions[1].time == 1.5 && saved.motions[1].index == 1,
          "SET_PLAYDATA key or same-tick submit order");
}

// 末帧等于终点时已经回绕。验证多圈、定帧和无效跨度不会丢失相位。
void Loop() {
  const auto tl = Track({77, 1, 1000, 0, 500, 1, 200000, 27, 1, 1000, 0, 0});
  const auto& cue = tl.motions.at(0);
  Require(cue.FrameAt(0, 121) == 60 && cue.FrameAt(1, 121) == 0 &&
              cue.FrameAt(5.025, 121) == 1.5 &&
              MotionCue::LoopFrame(119.75, 121) == 119.75 &&
              MotionCue::LoopFrame(120.25, 121) == .25 &&
              MotionCue::LoopFrame(1, 1) == 1 &&
              tl.motions[1].FrameAt(5, 121) == 180,
          "Loop endpoint, overshoot or leaked clip state");
}

// 直接采样和跨越末端的实时推进必须得到同一帧。
void SampleLoop(const Rom& rom, const Song& song) {
  const auto tl = Track({77, 1, 1000, 0, 0, 1, 100000, 27, 1, 1000, 0, 0});
  MotionPlayer actor(rom, song, tl, 0, "MIK");
  const int period = actor.PhysicsLayer(1).frames - 1;
  Require(period > 10 && !actor.PhysicsLayer(1).edit_loop &&
              actor.Sample(0, 1) && actor.layers.front().edit_loop,
          "Loop fixture motion missing or shared with preparation");
  Require(actor.Sample(.1, float(period) * 2 + .5f) &&
              actor.layers.front().frame == .5,
          "Runtime loop phase");
  auto points = actor.world;
  Require(actor.Sample(.5 / 60) && actor.world == points, "Seek pose mismatch");
  Require(actor.Sample(1.1) && !actor.layers.front().edit_loop,
          "A normal motion inherited edit loop mode");
}

// 91 与 77 共享 508440。真实谱面的 8 号动作在下一条命令前已跨过两圈。
void RealEditLoop(const Rom& rom) {
  const auto* source = rom.Find(436);
  Require(source != nullptr, "Missing edit fixture");
  for (const auto& chart : source->charts) {
    if (!chart.exists || chart.path.filename() != "pv_436_easy.dsc")
      continue;
    const auto tl = ChartTimeline::Load(chart.path);
    const auto song = source->ForChart(chart);
    MotionPlayer actor(rom, song, tl, 0, song.cast.at(0));
    constexpr double t = 135.125;
    constexpr double expected = (t - 131.93334) * 60. * .71 - 2 * 56.;
    Require(actor.Sample(t, 1.f) && actor.layers.front().frames == 57 &&
                actor.layers.front().edit_loop &&
                !actor.PhysicsLayer(8).edit_loop &&
                std::abs(actor.layers.front().frame - expected) < .0001,
            "Real EDIT_MOTION_F did not loop twice");
    return;
  }
  throw std::runtime_error("Missing edit chart");
}

// 91 的冻结过渡保存派发前最后一个真实局部帧。取原版实播的四个脚本时刻
// 和 M 步长，首拍权重为零，暂停重复同一时刻不能多消费一步。
void FrozenTransition(const Rom& rom) {
  const auto* source = rom.Find(441);
  Require(source != nullptr, "Missing frozen transition fixture");
  for (const auto& chart : source->charts) {
    if (!chart.exists || chart.label != "HARD")
      continue;
    const auto tl = ChartTimeline::Load(chart.path, 1, source->edit);
    const auto song = source->ForChart(chart);
    MotionPlayer actor(rom, song, tl, 1, song.cast.at(1));
    const auto sample = [&](double seconds, float ratio) {
      return actor.Sample(seconds - tl.music_start, ratio);
    };
    Require(sample(174.52426147460938, .97536f) && actor.layers.size() == 1 &&
                actor.layers[0].motion_id == 4880,
            "Missing layer before frozen transition");
    const double prior = actor.layers[0].frame;
    const auto frozen = [&](float age) {
      return actor.layers.size() == 2 && actor.layers[0].motion_id == 4756 &&
             actor.layers[1].motion_id == 4880 &&
             actor.layers[1].frame == prior &&
             std::abs(actor.layers[0].weight - age / 18.f) < 1.e-6f;
    };
    Require(sample(174.54112243652344, 1.01136f) && frozen(0.f),
            "Frozen transition resampled the old layer at dispatch");
    const double first = actor.layers[0].frame;
    constexpr double second = 174.5592041015625;
    Require(sample(second, 1.08504f) && frozen(1.01136f) &&
                std::abs(actor.layers[0].frame - first - 1.08504 * 1.2) < 1.e-5,
            "Frozen transition advanced the old layer or used the wrong age");
    const double paused = actor.layers[0].frame;
    Require(sample(second, 1.f) && frozen(1.01136f) &&
                actor.layers[0].frame == paused,
            "Repeated presentation consumed a frozen transition step");
    Require(
        sample(174.5778350830078, 1.11744f) && frozen(1.01136f + 1.08504f) &&
            std::abs(actor.layers[0].frame - paused - 1.11744 * 1.2) < 1.e-5,
        "Frozen transition lost its age after resuming");
    return;
  }
  throw std::runtime_error("Missing frozen transition chart");
}

// 根点高度开关独立于 59。显式倍率保留上次预设的补偿，62 只平移显示层。
void Height(const Rom& rom, const Song& song) {
  const auto tl =
      Track({27,  1,   0,    0, 0,      59, 0, 0,  59, 0,      1100, 62, 0,
             300, 100, -200, 1, 100000, 60, 0, -1, 1,  200000, 60,   0,  0});
  Require(!tl.HeightAdjustment(0, 0) && tl.HeightAdjustment(0, 1) == true &&
              tl.HeightAdjustment(0, 2) == false,
          "Missing, enabled or disabled height flag");
  MotionPlayer actor(rom, song, tl, 0, "RIN");
  Require(actor.Sample(1), "Height fixture motion missing");
  const auto p = rig::Pos(actor.world[0]);
  const auto q = rig::TransformPoint(actor.model, p);
  const auto physical = actor.MotionModel();
  const auto enabled = actor.model;
  Require(rig::Length(q - (p + rig::Vec{.3f, .1f - .03859f, -.2f})) < 2.e-6f &&
              rig::Pos(physical).y == 0 &&
              std::abs(physical[0] - 1.1f) < 1.e-6f,
          "Root compensation, explicit size or physics offset");
  Require(actor.Sample(2) && actor.MotionModel() == physical &&
              std::abs(rig::TransformPoint(actor.model, p).y -
                       (1.1f * p.y + .1f)) < 2.e-6f &&
              actor.Sample(1) && actor.model == enabled,
          "Default pivot, physics separation or backward seek");
  const auto header = rig::OsageMotion::Load(rom, "PV044", 1643);
  const auto keys = header.SizePivots();
  Require(!keys.empty() && keys[0].frame == 0 &&
              std::abs(keys[0].center.y - .425f) < 1.e-6f &&
              keys[0].locked[0] && !keys[0].locked[1] && keys[0].locked[2],
          "Real MOTHEAD 0x48 pivot or axis flags");
  Song stage;
  stage.cast[0] = "MIK";
  stage.parts[0][1] = "PV044_MGN_00_C05_00A_P2";
  const auto adjusted =
      Track({27, 1, 0, 0, 0, 59, 0, 1100, 60, 0, 0, 1, 100000, 60, 0, 1});
  MotionPlayer partner(rom, stage, adjusted, 0, "MIK");
  Require(partner.Sample(0) && partner.layers.front().motion_id == 1643,
          "Bound motion does not match pivot fixture");
  const auto root = rig::Pos(partner.world[0]);
  const auto anchored = rig::TransformPoint(partner.model, root);
  const float height = .425f + (root.y - .425f) * 1.1f;
  Require(
      rig::Length(anchored - rig::Vec{root.x, height, root.z}) < 2.e-6f &&
          partner.Sample(1) &&
          rig::Length(rig::TransformPoint(partner.model, root) - root) < 2.e-6f,
      "MOTHEAD pivot did not yield to CHARA_HEIGHT_ADJUST");
}
}  // namespace

// 可独立执行纯脚本用例，提供 ROM 目录时附加实际 MOT 和 MOTHEAD 核对。
int main(int argc, char** argv) {
  try {
    ResumeSelection();
    Visibility();
    Loop();
    if (argc > 1) {
      const auto rom = Rom::Open(argv[1]);
      Song song;
      song.cast[0] = "MIK";
      song.parts[0][1] = "PV272_HBN";
      SampleLoop(rom, song);
      RealEditLoop(rom);
      FrozenTransition(rom);
      Height(rom, song);
    }
    std::cout << "EDIT_DISP, AIM, EDIT_MOTION_LOOP and height checks passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
