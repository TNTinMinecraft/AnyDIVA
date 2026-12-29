// 使用原始 DSC、MOTHEAD 与装备完整装载一名演员，无需启动图形或音频设备。
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "debug/rig_debug.h"
#include "physics/osage_motion.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

constexpr int kReissue = 1140;
constexpr int kReturn = 2400;
constexpr int kPeriod = 48;
constexpr int kMotionId = 391;

void Require(bool condition, const std::string& reason) {
  if (!condition)
    throw std::runtime_error(reason);
}

// PV015 的首两条演员动作都查局部零帧快照。先检查原始键和值，避免演员回退到
// 待机动作时，只凭两个相似的空姿态误判为连续模式快照可用。
void CheckSource(const Rom& rom, const Song& song,
                 const ChartTimeline& timeline) {
  int count = 0;
  for (const auto& cue : timeline.motions) {
    if (cue.performer != 0)
      continue;
    const auto* motion = rom.Motion(song.Motion(0, cue.index));
    Require(motion && motion->id == kMotionId && cue.lookup_frame == 0 &&
                cue.blend_seconds == 0 &&
                std::abs(cue.time * 60 - count * kReissue) < 1.e-6,
            "Unexpected PV015 SET_MOTION key");
    if (count == 0)
      Require(rig::OsageMotion::Load(rom, motion->set, motion->id).Sequential(),
              "PV015 no longer uses sequential preparation");
    if (++count == 2)
      break;
  }
  Require(count == 2, "Missing PV015 motion reissue");
  for (const auto& cue : timeline.motions) {
    if (cue.performer != 0 || std::abs(cue.time * 60 - kReturn) > 1.e-6)
      continue;
    const auto* motion = rom.Motion(song.Motion(0, cue.index));
    Require(motion && motion->id == kMotionId && cue.lookup_frame == 0 &&
                cue.previous >= 0 &&
                timeline.motions[cue.previous].index != cue.index,
            "Expected a switch back to the original motion");
    return;
  }
  throw std::runtime_error("Missing PV015 return after a different motion");
}

// 只保留自有数据，后续重播可能重建求解器内部的链和动作层。
struct Link {
  std::string name;
  int index;
  rig::Vec end;
  float speed;
};

using Sample = std::vector<Link>;

// 以 60 Hz 整步检查入口。零帧命中后不能在下一步或停留于末帧时再次消费快照。
Sample Read(ActorRig& actor, int tick, bool entry) {
  const auto where = " at tick " + std::to_string(tick);
  Require(actor.Sample(tick / 60.), "Hidden actor" + where);
  const auto& layers = actor.Pose().layers;
  Require(layers.size() == 1 && layers.front().motion_id == kMotionId &&
              layers.front().skin_frame == 0 &&
              layers.front().frames == kPeriod + 1 &&
              std::abs(layers.front().frame - tick % kPeriod) < 1.e-5,
          "Unexpected MOT layer" + where);
  rig::HairReport report;
  actor.Physics().InspectHair(report);
  Require(report.tick == tick && !report.links.empty(), "No live hair" + where);
  Require(report.snapshot == entry && (!entry || report.remapped),
          "Unexpected snapshot consumption" + where);
  Sample result;
  result.reserve(report.links.size());
  float peak = 0;
  for (const auto& link : report.links) {
    Require(std::isfinite(rig::Length(link.end)) && std::isfinite(link.speed) &&
                link.speed >= 0,
            "Invalid hair state" + where);
    peak = std::max(peak, link.speed);
    result.push_back(
        {std::string(link.strand), link.index, link.end, link.speed});
  }
  Require(peak > 0, "All hair velocities are zero" + where);
  return result;
}

// 同一套装备的各节位置以米计，速度以米/步计。分别统计，不能以整体均值掩盖单节漂移。
struct Difference {
  float position = 0;
  float speed = 0;

  void Compare(const Sample& left, const Sample& right) {
    Require(left.size() == right.size(), "Hair topology changed");
    for (std::size_t i = 0; i < left.size(); ++i) {
      const auto& a = left[i];
      const auto& b = right[i];
      Require(a.name == b.name && a.index == b.index, "Hair order changed");
      position = std::max(position, rig::Length(a.end - b.end));
      speed = std::max(speed, std::abs(a.speed - b.speed));
    }
  }
};

// 分别走普通前进、保留检查点的倒退、清空运行时状态后的直接定位。
// 19 秒处同 ID 未强制切换，动作到达第 36 帧但仍要消费零帧快照。
// 40 秒处切回原来的 ID，这次动作和装备都从零开始。
void Exercise(ActorRig& actor) {
  const auto first = Read(actor, 0, true);
  const auto after_first = Read(actor, 1, false);
  Read(actor, 49, false);
  Read(actor, kReissue - 1, false);
  const auto reissue = Read(actor, kReissue, true);
  const auto next = Read(actor, kReissue + 1, false);
  const auto fresh = Read(actor, kReturn, true);
  const auto after_fresh = Read(actor, kReturn + 1, false);
  // 曲首和切回后的角色位置与动作姿态一致，保留原先的全部发链位置和速度阈值。
  Difference repeated;
  repeated.Compare(first, fresh);
  repeated.Compare(after_first, after_fresh);
  Require(repeated.position <= 1.e-5f && repeated.speed <= 1.e-5f,
          "Different hair state after switching back to the same start");
  Difference advance;
  advance.Compare(reissue, next);
  Require(advance.position > 1.e-5f, "Hair stopped after SET_MOTION");
  Difference replay;
  replay.Compare(first, Read(actor, 0, true));
  replay.Compare(after_first, Read(actor, 1, false));
  replay.Compare(reissue, Read(actor, kReissue, true));
  replay.Compare(next, Read(actor, kReissue + 1, false));
  replay.Compare(fresh, Read(actor, kReturn, true));
  replay.Compare(after_fresh, Read(actor, kReturn + 1, false));
  actor.ResetPhysics();
  replay.Compare(reissue, Read(actor, kReissue, true));
  replay.Compare(next, Read(actor, kReissue + 1, false));
  std::cout << "PV015 motion " << kMotionId << ", entry ticks 0/" << kReissue
            << "/" << kReturn << ", live links " << first.size()
            << ", repeat difference " << repeated.position * 1000
            << " mm, peak replay difference " << replay.position * 1000
            << " mm, " << replay.speed * 1000 << " mm/step\n";
  Require(replay.position <= 1.e-5f && replay.speed <= 1.e-5f,
          "Replay diverged after restoring a prepared motion");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "Usage: hair_preparation_test ROM");
  const auto rom = Rom::Open(argv[1]);
  const auto* source = rom.Find(15);
  Require(source && source->Choose(), "Missing PV015 chart");
  const auto& chart = *source->Choose();
  const auto song = source->ForChart(chart);
  const auto timeline = ChartTimeline::Load(chart.path);
  CheckSource(rom, song, timeline);
  const rig::WindTrack wind(rom, song, timeline);
  StageScene scene;
  ModelLoader loader(rom, scene);
  std::vector<Part> parts;
  ActorRig actor(0, "MIK:001", loader, parts, rom, song, timeline, wind);
  Exercise(actor);
  return 0;
} catch (const std::exception& e) {
  std::cerr << "Hair preparation check failed: " << e.what() << '\n';
  return 1;
}
