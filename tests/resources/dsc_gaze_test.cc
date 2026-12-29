#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

#include "animation/auto_blink.h"
#include "animation/gaze_track.h"
#include "animation/head_tracking.h"
#include "animation/motion.h"
#include "animation/motion_internal.h"
#include "gameplay/rhythm.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using namespace anydiva::mot;

// 报错保留触发的控制通道和判据。
void Require(bool ok, const char* label) {
  if (!ok)
    throw std::runtime_error(label);
}

// 单独验证以米计的死区和两种进入条件，避免只比较最终姿态掩盖越界历史。
void TrackingLimits() {
  const Vec next = head::Follow({1, 1, 1}, {.99f, 1.2f, -.3f});
  Require(rig::Length(next - Vec{1, 1.15f, -.25f}) < 1e-6f, "dead band");
  Require(!head::Reject({0, 1, 0}, 100 * head::kDegree, false) &&
              head::Reject({0, 1, 0}, 100 * head::kDegree, true) &&
              !head::Reject({0, 1, 0}, 29 * head::kDegree, true),
          "yaw hysteresis");
  Require(!head::Reject({0, 1, 2}, 0, false) &&
              head::Reject({0, 1, 2}, 0, true) &&
              head::Reject({0, 1, 10}, 0, false),
          "elevation hysteresis");
}

// 75 的模式 2、3 不改 AUTO_BLINK，全闭、部分闭和释放必须保留原脚本顺序。
void LidCommands() {
  const auto words = {0x16030121, 1, 0,   25,   75, 0,      100, 0,
                      75,         1, 0,   0,    75, 2,      50,  1000,
                      75,         3, 300, 450,  75, 3,      -1,  -1,
                      75,         8, 0,   1000, 1,  100000, 0};
  std::vector<std::uint8_t> bytes;
  for (const auto word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint32_t>(word) >> shift);
  const auto timeline = ChartTimeline::Project(DscScript::Decode(bytes), 1);
  const auto& cues = timeline.faces;
  Require(cues.size() == 9 && cues[0].command == 56 && cues[0].index == 1 &&
              cues[2].command == 56 && cues[2].index == 0 &&
              cues[4].command == 18 && cues[4].index == 1 &&
              cues[5].index == 3 && cues[5].weight == 450 &&
              cues[5].milliseconds == 300 && cues[6].milliseconds == 0 &&
              cues[6].weight == 0 && cues[7].command == 56 &&
              cues[7].index == 1 && cues[8].index == 2,
          "EDIT_EYELID_ANIM routing");
}

// 普通漏键使下一条口型静音。有效 HOLD 和纯续段漏键只保留现有状态，
// 成功的纯续点不进判定桶，但必须重新启用后续口型。
void VocalFeedback() {
  RhythmChart chart;
  chart.groups = {{0., .25, {{4, 0}}}, {0., .5, {{1, 1}}}};
  for (bool hold : {false, true}) {
    RhythmGame game(chart, 3, false);
    game.AdvanceFrame(0., .25f, {}, 16);
    Require(!game.VocalCommand(), "unexpected vocal command before hit");
    RhythmInputFrame press{1, 1, 1, 1};
    press.fresh[0] = press.down[0] = 1;
    game.AdvanceFrame(.25, 0, press, 16);
    Require(game.VocalCommand() == true, "COOL should resume singing");
    RhythmInputFrame held{};
    if (hold) {
      held.down[0] = 1;
      held.held = held.source_keys = 1;
    }
    game.AdvanceFrame(.75, .5f, held, 16);
    game.AdvanceFrame(.76, .01f, held, 16);
    Require(game.next == 2 && game.last_code == 8, "missing WORST");
    Require(hold ? !game.VocalCommand() : game.VocalCommand() == false,
            "HOLD vocal protection");
    game.AdvanceFrame(.77, .01f, held, 16);
    Require(!game.VocalCommand(), "vocal command leaked to next frame");
  }
  RhythmChart slides;
  slides.groups = {{0, .25, {{15, 4}}, false, true, true}};
  RhythmGame game(slides, 3, false);
  game.Advance(1., 0, 0);
  Require(game.next == 1 && !game.VocalCommand(), "pure slide vocal miss");
  RhythmGame success(std::move(slides), 3, false);
  success.Advance(.25, 16, 16);
  Require(success.next == 1 && success.VocalCommand() == true,
          "pure slide vocal hit");
}

// 对照实际 MOT 非整帧，而非用两个端点自行构造期望。反向从 frames−1 开始。
void Sweep(const Rom& rom) {
  Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  auto body = library.Get("CMN_HAND_RESET");
  auto clip = library.Common("MIK", 185);
  Require(body && clip && clip->frames > 1, "missing gaze clips");
  Values values, target;
  body->Sample(0, values);
  Song song;
  // 独立抄录 BEA1C0 的有向扫视项。负号仅用于表示模式 3。
  constexpr int kSlots[] = {185,  -185, 187,  -187, 189,  191,  -189, -191,
                            169,  171,  173,  175,  179,  183,  177,  181,
                            -169, -171, -173, -175, -179, -183, -177, -181};
  for (int i = 0; i < int(std::size(kSlots)); ++i) {
    const auto motion = library.Common("MIK", std::abs(kSlots[i]));
    Require(bool(motion), "missing eye preset");
    for (int milliseconds : {0, 375, 1000}) {
      ChartTimeline tl;
      tl.faces = {{0, 0, 41, i + 10, 0, 1000, milliseconds}};
      PartialTracks tracks(library, rom, song, tl, 0, "MIK", bank);
      for (double time : {.0, .125, .375, .773, 1.1}) {
        Pose pose;
        pose.Primary(bank, values);
        tracks.Apply(pose, bank, values, time, *body, 0);
        const double frame = milliseconds
                                 ? time * motion->frames * 1000 / milliseconds
                                 : time * 60;
        motion->Sample(kSlots[i] > 0 ? frame : motion->frames - 1 - frame,
                       target);
        for (int id : GazeTrack::kControls) {
          const auto& control = bank.controls[id];
          Require(rig::Length(Angles(pose.local[control.node]) -
                              Read(target, control.offset)) < 1e-5f,
                  "EDIT_EYE sweep departed from MOT");
        }
      }
    }
  }
  // 以带有非平凡关键帧的片段代替同步槽，隔离验证时间来源。
  GazeTrack synced;
  synced.Preset(bank, {0, 0, 21, 10, 0, 1000, 0}, clip, true);
  const auto& control = bank.controls[17];
  for (double frame : {0., 1.75, 2.5, .5}) {
    clip->Sample(frame, target);
    const auto at = synced.At(bank, .1, frame);
    Require(rig::Length(at.At(0, {}) - Read(target, control.offset)) < 1e-6f,
            "LOOK_ANIM sync frame");
  }
}

// 原版首段闭眼。63/69 号关节沿头部 Y 轴的间距以毫米表示，M 来自同帧时钟。
// 比较整段轨迹，不能只凭闭眼的峰值确定进度或开合交接时机。
void LiveBlinkShape() {
  BlinkCycle blink{BlinkCycle::Phase::kClosing};
  constexpr float steps[] = {1.64496f, 1.18818f, 1.49574f, 1.19394f,
                             1.38360f, 1.46796f, 1.43832f, 1.51104f};
  constexpr float gaps[] = {24.037f, 8.350f,  -2.981f, -4.572f,
                            4.964f,  18.159f, 32.158f, 33.574f};
  for (int i = 0; i < 8; ++i) {
    const float weight = blink.Step(steps[i]);
    Require(std::abs(33.574f - weight * 38.146f - gaps[i]) < .002f,
            "AUTO_BLINK recorded envelope");
  }
  Require(blink.phase == BlinkCycle::Phase::kIdle, "blink never reopened");
}

// 使用本地 MT 流独立累加阈值，检查非等距步长、暂停、回放和手动眼睑打断。
void LiveBlinkClock() {
  auto prepare = [](RuntimeBlinks& clock) {
    clock.Bind(0, 0, 12.);
    clock.Add({0, 0, 22, 0, 0, 1000, 0}, true);
    clock.Add({0, 0, 18, 2, 0, 1000, 0}, false);
  };
  RuntimeBlinks live, disabled, manual;
  RuntimeBlinks expression, edit;
  prepare(live);
  prepare(disabled);
  prepare(manual);
  prepare(edit);
  expression.Bind(0, 0, 12., true);
  expression.Add({0, 0, 22, 0, 0, 1000, 0}, true);
  std::mt19937 stream(0);
  float timer = 0;
  double t = 0;
  for (int i = 0; i < 600; ++i) {
    const float step = i % 2 ? 1.7f : .9f;
    timer += float(stream() >> 8) / 16777216.f * (1.f / 30.f) * step;
    const float expected = timer >= 5 ? .25f : 0.f;
    Require(live.At(t, step) == expected && live.At(t, 2.f) == expected &&
                disabled.At(t, step) == expected &&
                manual.At(t, step) == expected &&
                edit.At(t, step) == expected &&
                expression.At(t, step) == expected,
            "Default AUTO_BLINK, step or repeated presentation");
    if (expected > 0) {
      t += 1. / 60;
      disabled.Add({t, 0, 56, 0, 0, 1000, 0}, false);
      manual.Add({t, 0, 18, 2, 0, 1000, 0}, false);
      expression.Add({t, 0, 22, 0, 0, 1000, 0}, true);
      edit.Add({t, 0, 22, 0, 0, 1000, 0}, true);
      Require(live.At(t, 1.f) == (1.f + step) * .25f &&
                  disabled.At(t, 1.f) == live.At(t, 1.f) &&
                  manual.At(t, 1.f) == 0,
              "Manual lids or AUTO_BLINK switch priority");
      Require(expression.At(t, 1.f) == 0.f && edit.At(t, 1.f) == .25f &&
                  edit.At(t + 1. / 60., 1.f) == .5f,
              "Expression failed to reopen or reissue the current blink");
      Require(live.At(0., .9f) == 0, "Blink replay retained old cycle");
      return;
    }
    t += step / 60.;
  }
  throw std::runtime_error("Default AUTO_BLINK did not run");
}

// 22、30、78 在非编辑模式重选睁眼。现代 edit 1、2 保持手动眼睑，
// 编辑谱面没有 18 的时候也不能从空状态凭空生成闭眼。
void ExpressionLids(const Rom& rom) {
  Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  auto body = library.Get("CMN_HAND_RESET");
  Require(bool(body), "expression body");
  Values values;
  body->Sample(0, values);
  for (int command : {22, 30, 78}) {
    for (int edit : {0, 1, 2, 3}) {
      Song song;
      song.edit = edit;
      ChartTimeline tl;
      tl.script.modern = true;
      tl.end_time = 12;
      tl.faces = {{0, 0, 18, 1, 0, 1000, 0}, {.5, 0, command, 0, 0, 1000, 0}};
      PartialTracks tracks(library, rom, song, tl, 0, "MIK", bank);
      auto sample = [&](double seconds, float step) {
        Pose pose;
        pose.Primary(bank, values);
        return tracks.Apply(pose, bank, values, seconds, *body, 0, step).blink;
      };
      const bool keep = edit == 1 || edit == 2;
      Require(sample(.25, 0.f) == 1.f && sample(.5, 0.f) == (keep ? 1.f : 0.f),
              "expression did not respect edit eyelid mode");
      bool blinked = false;
      for (int frame = 30; frame < 420; ++frame) {
        const double t = frame / 60.;
        const float weight = sample(t, 1.f);
        Require(weight == sample(t, 0.f), "fixed and live blink disagree");
        if (keep)
          Require(weight == 1.f, "expression released a manually closed lid");
        else if (weight == 1.f)
          blinked = true;
      }
      Require(keep || blinked, "expression failed to enable automatic blink");
    }
  }
}

// 56 在自动闭眼途中关闭时，恢复睁眼的后半周期必须照常执行。
void Blink(const Rom& rom) {
  Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  auto body = library.Get("CMN_HAND_RESET");
  Require(bool(body), "blink body");
  Values values;
  body->Sample(0, values);
  ChartTimeline tl;
  tl.end_time = 12;
  tl.faces = {{0, 0, 22, 0, 0, 1000, 0},
              {0, 0, 18, 2, 0, 1000, 0},
              {0, 0, 56, 1, 0, 1000, 0}};
  Song song;
  auto sample = [&](const PartialTracks& tracks, int frame) {
    Pose pose;
    pose.Primary(bank, values);
    return tracks.Apply(pose, bank, values, frame / 60., *body, 0).blink;
  };
  PartialTracks regular(library, rom, song, tl, 0, "MIK", bank);
  int peak = 0;
  while (peak < 600 && sample(regular, peak) < .999f)
    ++peak;
  Require(peak > 3 && peak < 600, "automatic blink peak");
  auto implicit = tl;
  implicit.faces.pop_back();
  PartialTracks enabled(library, rom, song, implicit, 0, "MIK", bank);
  Require(sample(enabled, peak) == sample(regular, peak),
          "Default AUTO_BLINK disabled without 56");
  tl.faces.push_back({(peak - 1) / 60., 0, 56, 0, 0, 1000, 0});
  PartialTracks disabled(library, rom, song, tl, 0, "MIK", bank);
  for (int frame = peak - 3; frame <= peak + 3; ++frame)
    Require(sample(regular, frame) == sample(disabled, frame),
            "disabled AUTO_BLINK cancelled active blink");
  tl.faces.pop_back();
  for (int i = 0; i < 3; ++i) {
    auto cue = tl.faces[i];
    cue.performer = 1;
    tl.faces.push_back(cue);
  }
  PartialTracks duet(library, rom, song, tl, 0, "MIK", bank);
  bool shared = false;
  for (int frame = 250; frame < 380; ++frame)
    if (sample(duet, frame) != sample(regular, frame))
      shared = true;
  Require(shared, "AUTO_BLINK streams were isolated per actor");
}

// 2026-12-28 原版实播。在同一条 7 秒过渡内，头部累计实际步长，
// 眼球累计求值次数。以下秒数是脚本时钟，左右偏航为父空间实测角度。
void LiveEyes(const Rom& rom) {
  const auto* song = rom.Find(8);
  Require(song && song->Choose(), "missing recorded gaze chart");
  auto tl = ChartTimeline::Load(song->Choose()->path);
  MotionPlayer actor(rom, *song, tl, 0, song->cast.at(0));
  actor.Sample(27.017467498779297, 1.59126008f);

  struct Observation {
    double seconds;
    float step, left, right;
  };

  constexpr Observation kObserved[] = {
      {27.04111671447754, 1.42170f, .00771558f, .00546184f},
      {27.065048217773438, 1.43736f, .01543101f, .01092342f},
      {27.08952522277832, 1.46808f, .02314683f, .01638544f}};
  for (const auto& row : kObserved) {
    Require(actor.Sample(row.seconds, row.step), "missing live gaze");
    const auto eye = [&](int node) {
      return Angles(
          rig::Mul(rig::Inverse(actor.world[node - 1]), actor.world[node]));
    };
    Require(std::abs(eye(21).y / head::kDegree - row.left) < .0001f &&
                std::abs(eye(25).y / head::kDegree - row.right) < .0001f,
            "live gaze used song seconds instead of controller steps");
  }
}

// 以真实指令的时间为基准，各做一份只关 p3 和只关 p4 的对照。
void Camera(const Rom& rom, int pv) {
  const Song* song = rom.Find(pv);
  Require(song && song->Choose(), "missing camera chart");
  auto tl = ChartTimeline::Load(song->Choose()->path);
  auto on =
      std::find_if(tl.faces.begin(), tl.faces.end(), [](const FaceCue& c) {
        return c.command == 23 && c.index && c.weight > 0;
      });
  Require(on != tl.faces.end(), "no head tracking cue");
  auto eyes = tl, head_only = tl;
  for (auto& c : eyes.faces)
    if (c.command == 23)
      c.weight = 0;
  for (auto& c : head_only.faces)
    if (c.command == 23)
      c.secondary = 0;
  const int slot = on->performer;
  const auto& character = song->cast.at(slot);
  MotionPlayer normal(rom, *song, tl, slot, character);
  MotionPlayer previous(rom, *song, eyes, slot, character);
  MotionPlayer neutral(rom, *song, head_only, slot, character);
  const auto time = on->time + std::min(1., on->milliseconds * .0005);
  Require(normal.Sample(time) && previous.Sample(time) && neutral.Sample(time),
          "missing motion");
  const auto snapshot = normal.world;
  Require(snapshot[11] == previous.world[11] &&
              snapshot[106] == previous.world[106] &&
              snapshot[142] == previous.world[142],
          "head tracking changed body or shoulders");
  Require(snapshot[13] == neutral.world[13], "p4 changed head angle");
  const float distance =
      rig::Length(rig::Pos(snapshot[14]) - rig::Pos(previous.world[14]));
  Require(distance > 1e-5f, "p3 did not affect the head endpoint");
  Require(normal.Sample(time + .244), "invisible at next sample");
  // 视线可在角色仍隐藏时开启，定位到第一拍不要求角色已可见。
  normal.Sample(on->time);
  Require(normal.Sample(time), "invisible on seek");
  Require(normal.world == snapshot, "head tracking changed across seeks");
  for (int i = 0; i < 30; ++i)
    normal.Sample(time - .5 + i / 60.);
  Require(normal.Sample(time) && normal.world == snapshot, "replay drift");
  std::cout << "PV" << pv << " p3 head endpoint " << distance * 1000 << " mm\n";
}

}  // namespace

int main(int argc, char** argv) {
  try {
    TrackingLimits();
    LiveBlinkShape();
    LiveBlinkClock();
    LidCommands();
    VocalFeedback();
    if (argc > 1) {
      const auto rom = Rom::Open(argv[1]);
      Sweep(rom);
      ExpressionLids(rom);
      Blink(rom);
      Camera(rom, 8);
      Camera(rom, 24);
      LiveEyes(rom);
    }
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
