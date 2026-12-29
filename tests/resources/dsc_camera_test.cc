#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

#include "actors/assets.h"
#include "animation/motion.h"
#include "resources/dsc.h"
#include "resources/edit_camera_clock.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 走正式的二进制解码和场景投影，刻意不提供 74、81，验证比例只取决于原表。
void PlacementUnits() {
  std::vector<std::uint8_t> bytes;
  for (int value : {0x16030121, 1, 0,    25,     2,      0,       1000, 0,
                    0,          3, 0,    -12345, 1,      100000,  38,   1000,
                    0,          0, 2000, 1000,   170000, -170000, 0})
    for (int i = 0; i < 4; ++i)
      bytes.push_back(static_cast<unsigned>(value) >> (8 * i));
  for (int edit : {0, 2, 3}) {
    auto timeline = ChartTimeline::Project(DscScript::Decode(bytes), 1, edit);
    auto start = timeline.MotionPlacement(0, 0);
    const auto scale = edit == 2 ? 1.f : .227f;
    Require(start && std::abs(start->x - scale) < 1e-6f, "PV edit scale");
    const auto unit = std::numbers::pi_v<float> / 32768.f;
    Require(start->yaw == -2247 * unit, "Signed 16-bit yaw");
    auto middle = timeline.MotionPlacement(0, 1.5);
    Require(middle && std::abs(middle->x - scale) < 1e-6f &&
                std::abs(middle->z - .5f * scale) < 1e-6f &&
                std::abs(std::abs(middle->yaw) - std::numbers::pi_v<float>) <
                    .0001f,
            "EDIT_MOVE shortest arc and plane");
  }
}

// 演员槽有空洞时不压缩。跟随目标落在镜头的上轴时应重建正交基。
void SparseSlots() {
  ChartTimeline timeline;
  EditCamera cue{};
  cue.duration = 2.;
  cue.speed = 1.f;
  cue.follow = 4;
  cue.target = cue.to_target = {0, 0, 2};
  cue.up = cue.to_up = {0, 1, 0};
  timeline.edit_cameras.push_back(cue);
  CameraTargets points;
  points.actors[4][0] = DscVector{0, 1, 0};
  points.actors[4][1] = DscVector{2, 3, 4};
  points.actors[4][2] = DscVector{3, 4, 5};
  Require(!points.Lookup(-1, 0) && !points.Lookup(6, 0) && !points.Lookup(0, 0),
          "Invalid actor slot aliased");
  auto view = timeline.CameraAt(.5, nullptr, &points);
  Require(view && view->target.y == 1.f && view->up.z == 1.f, "Follow up axis");
  auto& key = timeline.edit_cameras.front();
  key.follow_point = 1;
  Require(timeline.CameraAt(.5, nullptr, &points)->target.x == 2, "Chest");
  key.follow_point = 7;
  Require(timeline.CameraAt(.5, nullptr, &points)->target.x == 3, "Waist");
  key.follow = 3;
  Require(timeline.CameraAt(.5, nullptr, &points)->target.z == 2, "Fallback");

  // 31 的显式定位应与从指令零时刻补一次同样间隔一致，暂停不二次积分。
  key.orbit = true;
  key.pivot = .3f;
  key.speed = .7f;
  EditCameraClock positioned, played;
  positioned.Position(timeline, .12733);
  played.Advance(timeline, 0);
  played.Advance(timeline, .12733);
  positioned.Advance(timeline, .12733, .01f);
  Require(positioned.Weight(key, .12733) == played.Weight(key, .12733) &&
              positioned.Weight(key, .12733).has_value(),
          "Camera seek step");
  for (auto* clock : {&positioned, &played})
    clock->Advance(timeline, .14, .01267f);
  Require(positioned.Weight(key, .14) == played.Weight(key, .14), "Resume");
}

// 在同一姿态的 201 节点世界矩阵上独立重建挂点，防止误取紧凑表下标。
rig::Vec Anchor(const MotionPlayer& pose, int point) {
  auto world = [&](int node) { return rig::Mul(pose.model, pose.world[node]); };
  if (point == 0)
    return rig::TransformPoint(world(13), {.005f, 0, .08f});
  if (point == 1)
    return rig::TransformPoint(world(6), {.165f, -.02f, .015f});
  return rig::TransformPoint(world(177), {.02f, -.005f, 0});
}

float Distance(DscVector p, rig::Vec q) {
  return std::hypot(p.x - q.x, p.y - q.y, p.z - q.z);
}

// 同一谱面涉及两个演员和三种挂点。只固化实测的时间与槽位，不把参考坐标写入求解器。
void Follow(const Rom& rom) {
  const auto* song = rom.Find(441);
  Require(song && song->edit == 2 && song->Choose(), "Missing edit-mode chart");
  const auto& chart = *song->Choose();
  auto timeline = ChartTimeline::Load(chart.path, 1, song->edit);
  Require(timeline.camera_follows, "EDIT_CAMERA dispatch");
  auto chosen = song->ForChart(chart);
  Actors actors(rom, chosen, timeline, "");

  struct Sample {
    double first, second;
    int slot, point;
    rig::Vec reference;
  };

  constexpr Sample samples[] = {
      {36.39743423, 36.41343689, 1, 0, {-2.026555f, 1.571349f, -6.090093f}},
      {66.58853912, 66.60561371, 1, 2, {-.132031f, 1.095881f, -3.226245f}},
      {68.28459930, 68.30162048, 1, 1, {-4.819607f, 1.303872f, -.162962f}},
      {151.24798584, 151.26603699, 0, 1, {-2.901933f, 1.215112f, -4.075899f}},
      {159.28851318, 159.30554199, 0, 2, {4.183039f, 1.115636f, .025140f}}};
  for (const auto& sample : samples) {
    EditCameraClock clock;
    actors.ResetPhysics();
    MotionPlayer pose(rom, chosen, timeline, sample.slot,
                      chosen.cast.at(sample.slot));
    rig::Vec expected;
    for (double t : {sample.first, sample.second}) {
      clock.Advance(timeline, t);
      actors.Sample(t, &timeline, 0, &clock);
      // 原版可跟随未绘制的演员，调试器只返回可见角色，因此用独立动作播放器核对。
      Require(pose.Sample(t, 0, &clock), "Missing tracked pose");
      if (t == sample.first) {
        expected = Anchor(pose, sample.point);
        const auto point =
            actors.scene.camera_targets.Lookup(sample.slot, sample.point);
        Require(point && Distance(*point, Anchor(pose, sample.point)) < 1e-5f,
                "Pose target");
      }
    }
    const auto previous =
        actors.scene.camera_targets.Lookup(sample.slot, sample.point);
    const auto view =
        timeline.CameraAt(sample.second, &clock, &actors.scene.camera_targets);
    Require(previous && view && Distance(view->target, expected) < 1e-5f,
            "Wrong camera slot or point");
    std::cout << "script=" << sample.second << " slot=" << sample.slot
              << " point=" << sample.point << " seek_pair_original_mm="
              << Distance(view->target, sample.reference) * 1000 << '\n';
    actors.Sample(sample.second, &timeline, 0, &clock);
    const auto repeated =
        timeline.CameraAt(sample.second, &clock, &actors.scene.camera_targets);
    Require(repeated && Distance(repeated->target, {previous->x, previous->y,
                                                    previous->z}) < 1e-5f,
            "Paused camera changed");
  }
}

// 仅使用去标识化的呈现时钟和实测坐标。实测坐标不参与姿态或镜头求值。
void Replay(const Rom& rom, int pv, const char* path, const char* result) {
  const auto* song = rom.Find(pv);
  Require(song, "Unknown PV");
  const auto chart = std::find_if(
      song->charts.begin(), song->charts.end(),
      [](const Chart& c) { return c.label == "HARD" && c.exists; });
  Require(chart != song->charts.end(), "Missing HARD script");
  const auto timeline = ChartTimeline::Load(chart->path, 1, song->edit);
  auto chosen = song->ForChart(*chart);
  Actors actors(rom, chosen, timeline, "");
  EditCameraClock clock;
  std::ifstream input(path);
  std::ofstream output(result);
  Require(input && output, "Missing camera replay input or output");
  output
      << "script_seconds,slot,point,original_target_error_mm,script_only_error_mm,eye_error_mm\n";
  double t;
  float ratio;
  int slot, point;
  rig::Vec eye, target;
  int count = 0;
  while (input >> t >> ratio >> slot >> point >> eye.x >> eye.y >> eye.z >>
         target.x >> target.y >> target.z) {
    const double seconds = t - timeline.music_start;
    clock.Advance(timeline, seconds);
    actors.Sample(seconds, &timeline, ratio, &clock);
    if (slot < 0)
      continue;
    auto raw = timeline.CameraAt(seconds, &clock);
    auto camera =
        timeline.CameraAt(seconds, &clock, &actors.scene.camera_targets);
    Require(camera && raw, "Missing follow cue");
    output << std::setprecision(10) << t << ',' << slot << ',' << point << ','
           << Distance(camera->target, target) * 1000 << ','
           << Distance(raw->target, target) * 1000 << ','
           << Distance(camera->eye, eye) * 1000 << '\n';
    if (++count % 100 == 0)
      output.flush();
  }
  Require(input.eof() && count > 0, "Malformed or empty replay");
  std::cout << "Compared " << count << " camera targets\n";
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc == 5) {
    Replay(Rom::Open(argv[1]), std::stoi(argv[2]), argv[3], argv[4]);
    return 0;
  }
  Require(argc == 2, "Expected ROM path");
  PlacementUnits();
  SparseSlots();
  Follow(Rom::Open(argv[1]));
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
