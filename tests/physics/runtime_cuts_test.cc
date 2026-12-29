#include <algorithm>
#include <cmath>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "debug/rig_debug.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using namespace anydiva::rig;

// 发布构建也必须验证脚本、姿态与实际积分结果，避免缺失资源时误报通过。
void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

struct Sample {
  Vec head;
  std::vector<Vec> tips;
  int motion{};
  int tick{};
  bool snapshot{};
  float speed_mm{};
};

// 时间用 60 Hz 动作帧表示，步长为零表示固定步定位。末端先变回头部
// 局部坐标，跨镜头的整人位移不能算成发束速度。逐节速度直接取粒子。
Sample Read(ActorRig& actor, double frame, float step) {
  actor.Sample(frame / 60., step);
  Require(actor.PoseValid() && !actor.Pose().layers.empty(), "Missing pose");
  const auto& pose = actor.Pose();
  const Mat head = Mul(pose.model, pose.joints.at(actor.BoneKey(13)));
  const Mat inverse = Inverse(head);
  HairReport report;
  actor.Physics().InspectHair(report);
  Sample out;
  out.head = Pos(head);
  out.motion = pose.layers.front().motion_id;
  out.tick = report.tick;
  out.snapshot = report.snapshot;
  Require(!report.snapshot || report.remapped, "Snapshot not restored");
  for (const auto& link : report.links) {
    Require(std::isfinite(link.speed), "Invalid particle speed");
    out.speed_mm = std::max(out.speed_mm, 1000 * link.speed);
    if (link.index + 1 == link.count) {
      const Vec end = TransformPoint(inverse, link.end);
      Require(std::isfinite(Length2(end)), "Invalid hair position");
      out.tips.push_back(end);
    }
  }
  Require(!out.tips.empty(), "Missing live hair");
  return out;
}

// 同一套服装在连续两次呈现间保持拓扑，取所有实时链的最大端点差，单位毫米。
float TipDelta(const Sample& a, const Sample& b) {
  Require(a.tips.size() == b.tips.size(), "Hair topology changed");
  float peak = 0;
  for (std::size_t i = 0; i < a.tips.size(); ++i)
    peak = std::max(peak, 1000 * Length(a.tips[i] - b.tips[i]));
  return peak;
}

// 657.5 帧在旧片段，实机下一步可能恰好命中或跨过入口。第一次呈现后
// 立即同帧取景，确认暂停时没有再次推进。跟踪黑幕结束后的静止发束。
void CheckCut(ActorRig& actor, const char* outfit, float height, float step,
              bool seek) {
  actor.ResetPhysics();
  double frame = seek ? 657.5 : 657.25;
  if (!seek)
    for (double t = frame - 36.; t < frame; t += step)
      actor.Sample(t / 60., step);
  const auto old = Read(actor, frame, seek ? 0.f : step);
  Require(old.tick == 657 && !old.snapshot, "Early snapshot before cut");
  const Mat& model = actor.Pose().model;
  Require(std::abs(Length(Vec{model[0], model[1], model[2]}) - height) < .001f,
          "Unexpected model scale");
  frame += step;
  if (frame < 658.) {
    const auto middle = Read(actor, frame, step);
    Require(!middle.snapshot && middle.motion == old.motion,
            "Entry consumed before script time");
    frame += step;
  }
  const auto entry = Read(actor, frame, step);
  Require(entry.snapshot && entry.motion != old.motion &&
              Length(entry.head - old.head) > 4.f,
          "Missing snapshot across covered transfer");
  const auto paused = Read(actor, frame, step);
  Require(TipDelta(entry, paused) < .01f && entry.speed_mm == paused.speed_mm,
          "Repeated presentation advanced hair");
  float rebound = 0;
  float speed = entry.speed_mm;
  auto last = entry;
  for (frame += step; frame <= 702.; frame += step) {
    const auto next = Read(actor, frame, step);
    Require(!next.snapshot && next.motion == entry.motion,
            "Snapshot consumed again after cut");
    rebound = std::max(rebound, TipDelta(last, next));
    speed = std::max(speed, next.speed_mm);
    last = next;
  }
  std::cout << outfit << " h=" << step << " seek=" << seek
            << " entry_mm_per_step=" << entry.speed_mm
            << " peak_mm_per_step=" << speed << " rebound_mm=" << rebound
            << '\n';
  // 原始静止段每 60 Hz 步的头部局部摆幅不足 1 毫米。速度是世界空间
  // 每步量，乘实际步长后限制整次更新的位移，防止近根节点的冲击漏检。
  Require(rebound < 1.5f * step, "Hair rebounded after covered transfer");
  Require(speed < .5f && speed * step < 1.f,
          "Particle impulse after covered transfer");
}

// 同一个入口分别使用原身高、较矮和较高的服装，覆盖 30、60、120 Hz。
// 使用原始 DSC、动作和装备装配链，不能把静态构造的矩阵当作演员身高。
void Run(const Rom& rom) {
  const auto* source = rom.Find(44);
  Require(source, "Missing PV044");
  const auto* chart = source->Choose();
  for (const auto& c : source->charts)
    if (c.exists && c.label == "EXTREME")
      chart = &c;
  Require(chart && chart->label == "EXTREME", "Missing EXTREME");
  auto song = source->ForChart(*chart);
  auto timeline = ChartTimeline::Load(chart->path);
  WindTrack wind(rom, song, timeline);

  struct Case {
    const char* outfit;
    float height;
  };

  for (const auto& [outfit, height] :
       {Case{"MIK:059", 1.f}, Case{"RIN:001", .96f}, Case{"KAI:001", 1.07f}}) {
    StageScene scene;
    ModelLoader loader(rom, scene);
    std::vector<Part> parts;
    ActorRig actor(0, outfit, loader, parts, rom, song, timeline, wind);
    for (float step : {.5f, 1.f, 2.f})
      for (bool seek : {false, true})
        CheckCut(actor, outfit, height, step, seek);
  }
}
}  // namespace

// 独立运行与 CTest 共用同一入口，唯一参数为已解包 ROM 根目录。
int main(int argc, char** argv) try {
  if (argc != 2)
    return 2;
  Run(anydiva::Rom::Open(argv[1]));
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
