#include <algorithm>
#include <bit>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <numbers>
#include <sstream>
#include <stdexcept>

#include "animation/eye_profile.h"
#include "animation/motion_face_track.h"
#include "animation/motion_internal.h"
#include "resources/edit_camera_clock.h"

namespace {
using namespace anydiva;
using namespace anydiva::mot;

// 首个失败立即报告对应曲目或控制点，避免后续采样覆盖定位信息。
void Check(bool ok, const std::string& what) {
  if (!ok)
    throw std::runtime_error(what);
}

// 正向比较同时拒绝 NaN。容差沿用各参考表所采用的单位。
void Near(float got, float want, float tolerance, const std::string& what) {
  Check(std::abs(got - want) <= tolerance,
        what + ": " + std::to_string(got) + " vs " + std::to_string(want));
}

// 核对 4E00F0 的十种角色限角、44A9F0 基准切换及 45331A 近景会聚。
void EyeProfiles() {
  constexpr float kRad = std::numbers::pi_v<float> / 180;
  constexpr std::string_view kNames[] = {"MIK", "RIN", "LEN", "LUK", "NER",
                                         "HAK", "KAI", "MEI", "SAK", "TET"};
  constexpr float kPitch[] = {-2.5f, -4.3f, -4.8f, -2,    -2,
                              -3,    -4.2f, -3.8f, -3.7f, -4};
  Song song;
  song.old_pv = true;
  for (std::size_t i = 0; i < std::size(kNames); ++i) {
    auto eyes = EyeProfile::ForCharacter(kNames[i], song);
    for (const auto& limit : eyes.limits)
      Near(limit.min.x * eyes.negative_gain, kPitch[i] * kRad, 1e-7f,
           "Old gaze pitch " + std::string(kNames[i]));
    Near(eyes.limits[0].min.y, -eyes.limits[1].max.y, 1e-7f, "Mirror inward");
    Near(eyes.limits[0].max.y, -eyes.limits[1].min.y, 1e-7f, "Mirror outward");
  }
  song.eye_adjustment = EyeAdjustment::kClearance;
  auto len = EyeProfile::ForCharacter("LEN", song);
  Near(len.negative_gain, 6 / 3.8f, 1e-6f, "LEN negative clearance");
  Near(len.positive_gain, 2 / 6.f, 1e-6f, "LEN positive clearance");
  Near(len.limits[0].min.x, -4.8f * kRad * 3.8f / 6.5f, 1e-7f,
       "LEN direction normalization");
  song.eye_adjustment = EyeAdjustment::kOff;
  auto luk = EyeProfile::ForCharacter("LUK", song);
  Check(luk.negative_gain == 1 && luk.positive_gain == 1,
        "OFF must disable gain");
  Near(luk.limits[0].min.y, -5 * kRad, 1e-7f, "OFF must retain old limits");
  song = Song{};
  auto fallback = EyeProfile::ForCharacter("?", song);
  Near(fallback.limits[0].min.x, -3.5f * kRad, 1e-7f, "Common gaze pitch");
  Check(fallback.negative_gain == 1 && fallback.positive_gain == 1 &&
            rig::Length2(fallback.offset) == 0,
        "Fallback gaze adjustment");

  auto left = rig::Identity(), right = rig::Identity();
  left[12] = .025f;
  right[12] = -.025f;
  // 共轴近距下，双眼向内的角度只随两米处目标收紧。远处仍直视真实机位。
  for (float z : {.25f, 1.99f, 2.f, 2.01f, 3.f}) {
    auto aimed = fallback.Track({0, 0, z}, left, right);
    float yaw = std::atan2(.025f, std::max(z, 2.f));
    Near(Angles(aimed[0]).y, -yaw, 1e-7f, "Left convergence");
    Near(Angles(aimed[1]).y, yaw, 1e-7f, "Right convergence");
  }
  for (float y : {.6f, 3.f}) {
    auto vertical = fallback.Track({0, y, 0}, left, right);
    for (const auto& m : vertical) {
      Near(Angles(m).y, 0, 1e-7f, "Vertical convergence");
      Near(Angles(m).x, -3.5f * kRad, 1e-7f, "Vertical gaze");
    }
  }
}

// 构造一份最小 MOT 库，独立验证四种通道、重排、乱序键、切线和越界，不需要外部资源。
void Synthetic() {
  auto bytes = std::make_shared<Bytes>(216 + 388);
  auto half = [&](int at, int x) {
    (*bytes)[at] = std::uint8_t(x);
    (*bytes)[at + 1] = std::uint8_t(x >> 8);
  };
  auto real = [&](int at, float x) {
    auto bits = std::bit_cast<std::uint32_t>(x);
    half(at, bits & 65535);
    half(at + 2, bits >> 16);
  };
  half(0, 16);
  half(4, 20);
  half(8, 172);
  half(12, 216);
  half(16, 583);
  half(18, 11);
  (*bytes)[20] = 1 | 2 << 2 | 3 << 4;
  real(172, 7);
  half(176, 2);
  half(178, 10);
  half(180, 0);
  real(184, 2);
  real(188, 0);
  half(192, 2);
  half(194, 0);
  half(196, 10);
  real(200, 0);
  real(204, 1);
  real(208, 10);
  real(212, 1);
  std::array<int, 193> offsets{};
  for (int i = 0; i < 193; ++i) {
    half(216 + i * 2, i);
    offsets[i] = i == 0 ? 0 : i <= 190 ? 3 * i + 3 : -1;
  }
  std::swap(offsets[1], offsets[2]);
  Clip clip("sample", bytes, 0, offsets);
  Values v;
  clip.Sample(2.5, v);
  Check(v[0] == 7 && v[1] == .3125f && v[2] == 2.5f && v[3] == 0,
        "MOT interpolation");
  clip.Sample(-1, v);
  Check(v[1] == 0 && v[2] == 0, "MOT start clamp");
  clip.Sample(1e8, v);
  Check(v[1] == 2 && v[2] == 10, "MOT end clamp");
  clip.Sample(std::numeric_limits<double>::quiet_NaN(), v);
  Check(v[1] == 0 && v[2] == 0, "NaN frame must sample the start");
  auto reject = [&](std::shared_ptr<const Bytes> bank) {
    try {
      Clip bad("invalid", std::move(bank), 0, offsets);
    } catch (const std::runtime_error&) {
      return;
    }
    throw std::runtime_error("MOT invalid bank was accepted");
  };
  reject({});
  reject(std::make_shared<Bytes>(bytes->begin(), bytes->end() - 1));
  // 两个关键帧都落在开头时取后者，损坏的常数不应污染其他通道。
  bytes = std::make_shared<Bytes>(*bytes);
  half(196, 0);
  real(172, std::numeric_limits<float>::quiet_NaN());
  Clip duplicate("duplicate", bytes, 0, offsets);
  duplicate.Sample(0, v);
  Check(v[0] == 0 && v[1] == 0 && v[2] == 10,
        "Duplicate MOT key or invalid constant");
  constexpr float pi = std::numbers::pi_v<float>;
  Mat mid = Mix(rig::RotZ(pi - .1f), rig::RotZ(-pi + .1f), .5f);
  Near(mid[0], -1, 1e-6f, "180 degree blend took the long arc");
  for (Vec turn :
       {Vec{.5f, .1f, -.4f}, Vec{1, pi / 2, -.3f}, Vec{1, -pi / 2, 1.1f}}) {
    auto m = Rotation(turn);
    auto roundtrip = Rotation(Angles(m));
    for (int i = 0; i < 16; ++i)
      Near(roundtrip[i], m[i], 1e-5f, "MOT Euler round trip");
  }
}

using Row = std::vector<std::string>;

// 逆向算例的单元格不含引号或逗号。保留末列空值，并同时校验表宽和样本数量。
template <class F>
void Rows(const fs::path& path, int count, F process) {
  std::ifstream file(path);
  std::string line;
  Check(bool(std::getline(file, line)), "Cannot read " + path.string());
  auto width = std::count(line.begin(), line.end(), ',') + 1;
  int seen = 0;
  while (std::getline(file, line)) {
    if (line.ends_with('\r'))
      line.pop_back();
    std::istringstream csv(line);
    Row row;
    std::string cell;
    while (std::getline(csv, cell, ','))
      row.push_back(cell);
    if (line.ends_with(','))
      row.emplace_back();
    Check(int(row.size()) == width, "Wrong CSV width in " + path.string());
    process(row);
    ++seen;
  }
  Check(seen == count, "Wrong row count in " + path.string());
}

// 使用逆向目录保存的十组短弧样本。采用输出矩阵的旋转轴基向量求有符号角，避免跨 ±180° 误报。
void CrossAngles(const fs::path& source) {
  constexpr double radians = std::numbers::pi / 180;
  float largest = 0;
  Rows(source / "algorithm/blend/angles.csv", 10, [&](const Row& r) {
    int axis = r[1][0] - 'x', j = (axis + 1) % 3, k = (axis + 2) % 3;
    Check(axis >= 0 && axis < 3, "Invalid blend axis");
    auto turn = [&](double degrees) {
      auto m = rig::Identity();
      float c = float(std::cos(degrees * radians));
      float s = degrees == 180 ? 0.f : float(std::sin(degrees * radians));
      m[5 * j] = m[5 * k] = c;
      m[j * 4 + k] = s;
      m[k * 4 + j] = -s;
      return m;
    };
    auto m = CrossRotation(turn(std::stod(r[2])), turn(std::stod(r[3])),
                           std::stof(r[4]));
    double angle =
        std::atan2(double(m[j * 4 + k]), double(m[j * 4 + j])) / radians;
    float error =
        float(std::abs(std::remainder(angle - std::stod(r[10]), 360.)));
    Near(error, 0, 3e-5f, "Cross rotation " + r[0]);
    largest = std::max(largest, error);
  });
  std::cout << "10 Cross angles, max error " << largest << " degrees\n";
}

// 48 组方向算例只覆盖 453870 的常规分支。限角和倍率来自合成输入，不代表真实角色设定。
void GazeAxes(const fs::path& source) {
  float largest = 0;
  Rows(source / "algorithm/mirror/eyes.csv", 48, [&](const Row& r) {
    const int eye = std::stoi(r[1]);
    Check(eye == 17 || eye == 21, "Invalid eye control");
    const EyeLimits limits{{-.30f, eye == 17 ? -.20f : -.36f, 0},
                           {.35f, eye == 17 ? .36f : .20f, 0}};
    const Vec direction{std::stof(r[4]), std::stof(r[5]), std::stof(r[6])};
    const auto m = limits.Aim(direction, std::stof(r[2]), std::stof(r[3]));
    for (int i = 0; i < 3; ++i) {
      const float error = std::abs(m[8 + i] - std::stof(r[9 + i]));
      Near(error, 0, 2e-7f, "Eye forward axis " + r[1]);
      largest = std::max(largest, error);
    }
  });
  std::cout << "48 eye directions, max axis error " << largest << '\n';
}

// 将真实 CMN 骨架、MOT 片段和两次姿态求解结果分别对照关节、IK 及跨动作样本。
void Compare(const Rom& rom, const fs::path& source) {
  CrossAngles(source);
  GazeAxes(source);
  Skeleton cmn(rom, "CMN");
  Library library(rom, cmn);
  // 2F3080 的独立参考采用单位父矩阵且无极向点。按播放路径核对限幅、内半径和轴向退化。
  auto chain = cmn;
  Rows(source / "algorithm/data/boundary.csv", 22, [&](const Row& r) {
    auto& c = chain.controls[std::stoi(r[1]) == 5 ? 102 : 168];
    Check(c.type == std::stoi(r[1]), "Wrong IK boundary fixture");
    c.parent = c.pole = -1;
    chain.positions[c.position] = {};
    Near(chain.positions[c.position + 1].x, std::stof(r[2]), 1e-7f,
         "Upper segment");
    Near(chain.positions[c.position + 2].x, std::stof(r[3]), 1e-7f,
         "Lower segment");
    Values values{};
    std::istringstream input(r[4]), trace(r[10]);
    Vec expected;
    Check(bool(input >> values[c.offset] >> values[c.offset + 1] >>
               values[c.offset + 2]) &&
              bool(trace >> expected.x >> expected.y >> expected.z),
          "Invalid IK reference");
    Pose pose;
    pose.Primary(chain, values, std::stof(r[5]));
    auto tip = rig::Pos(pose.world[c.node + 3]);
    Near(rig::Length(tip - expected), 0, 2e-6f,
         "IK boundary " + r[0] + " type " + r[1]);
    Near(Angles(pose.local[c.node + 2]).z, std::stof(r[8]), 2e-6f,
         "IK hinge " + r[0] + " type " + r[1]);
  });
  std::map<std::string, ClipPtr> clips = {
      {"PV043", library.Get("PV043_RTS_00_C00_00A")},
      {"PV832", library.Get("PV832_HIH_P1_00")}};
  // 两个片段的 0、513、61 号通道在重排前后索引相同，覆盖零切线及显式切线。
  Rows(source / "motion/examples.csv", 6, [&](const Row& r) {
    auto clip = clips.at(r[0]);
    Check(bool(clip), "Missing MOT curve sample " + r[0]);
    Values values;
    clip->Sample(std::stod(r[11]), values);
    Near(values.at(std::stoi(r[1])), std::stof(r[12]), 1e-7f,
         "MOT scalar " + r[0] + "/" + r[1]);
  });
  auto primary = [&](const std::string& id, double frame) {
    auto clip = clips.at(id);
    Check(clip && frame >= 0 && frame < clip->frames, "Missing sample " + id);
    Values values;
    clip->Sample(frame, values);
    for (float v : values)
      Check(std::isfinite(v), "Nonfinite MOT channel");
    Pose p;
    p.Primary(cmn, values);
    return p;
  };
  std::map<std::string, Pose> solved;
  for (auto& [id, clip] : clips) {
    auto& p = solved[id] = primary(id, 3600);
    p.Rebuild(cmn);
  }
  std::set<std::pair<std::string, int>> seen;
  float worst_trace = 0, worst_model = 0, worst_position = 0;
  Rows(source / "data/pose_nodes.csv", 402, [&](const Row& r) {
    int node = std::stoi(r[3]);
    Check(seen.emplace(r[0], node).second && std::stod(r[1]) == 3600 &&
              r[2] == "CMN" && cmn.names.at(node) == r[4],
          "Invalid node reference");
    auto& m = solved.at(r[0]).world.at(node);
    for (int field : {11, 12}) {
      std::istringstream matrix(r[field]);
      for (int i = 0; i < 16; ++i) {
        float value = 0;
        Check(bool(matrix >> value), "Missing matrix entry");
        float delta = std::abs(value - m[(i % 4) * 4 + i / 4]);
        Check(std::isfinite(delta), "Nonfinite model matrix");
        auto& worst = field == 11 ? worst_trace : worst_model;
        worst = std::max(worst, delta);
        if (i % 4 == 3 && i < 15)
          worst_position = std::max(worst_position, delta);
      }
    }
  });
  std::cout << "402 reference nodes, max errors (trace/model/position) "
            << worst_trace << " / " << worst_model << " / " << worst_position
            << '\n';
  Check(worst_trace <= 3e-4f && worst_model <= 3e-5f && worst_position <= 2e-5f,
        "Bone matrix mismatch");
  Rows(source / "algorithm/data/rigs.csv", 22, [&](const Row& r) {
    Skeleton target(rom, r[3]);
    Check(cmn.names == target.names, "Different rig hierarchy");
    auto p = primary(r[0], std::stod(r[1]));
    p.Rebuild(cmn);
    auto baseline = p.world;
    p.Rebuild(target);
    auto distance = [&](int j) {
      return rig::Length(rig::Pos(p.world[j]) - rig::Pos(baseline[j]));
    };
    float maximum = 0;
    for (int i = 0; i < 201; ++i)
      maximum = std::max(maximum, distance(i));
    Near(maximum, std::stof(r[5]), 2e-5f, "Retargeted pose " + r[3]);
    for (int j : {7, 14, 109, 145, 181, 188})
      Near(distance(j), 0, 1e-6f, "Moving limb tip " + r[3]);
  });
  float cross_error = 0;
  Rows(source / "algorithm/data/cross.csv", 60, [&](const Row& r) {
    Pose a = primary(r[0], std::stod(r[1])), b = primary(r[2], std::stod(r[3]));
    b.Blend(cmn, a, 1 - std::stof(r[4]));
    b.Rebuild(cmn);
    int j = cmn.controls.at(std::stoi(r[5])).node, field = 6;
    for (int node : {j, j + 2, j + 3}) {
      std::istringstream xyz(r[field++]);
      Vec reference;
      Check(bool(xyz >> reference.x >> reference.y >> reference.z),
            "Invalid cross-fade reference");
      Vec d = rig::Pos(b.world.at(node)) - reference;
      Check(std::isfinite(rig::Length2(d)), "Nonfinite blend");
      cross_error =
          std::max({cross_error, std::abs(d.x), std::abs(d.y), std::abs(d.z)});
    }
  });
  std::cout
      << "22 IK boundaries, 22 rig checks, 60 cross-fade limbs, max error "
      << cross_error << '\n';
  Check(cross_error <= 2e-5f, "Cross-fade mismatch");
}

// 这些近景在同一帧同时使用外层 X、Y、Z 旋转。相机来自独立 A3DA 资源，按半画幅高度
// 预演按 mot_db 选择另一片段的局部帧，不应挪动正在播放的动作、IK 目标或眼球历史。
// 用两个原始片段和替换角色覆盖隐藏、半帧、显式身高和错误输入。
void PhysicsClip(const Rom& rom) {
  Song song;
  song.cast[0] = "MIK";
  song.parts[0][1] = "PV832_HIH_P1_00";
  song.parts[0][2] = "PV272_HBN";
  ChartTimeline timeline;
  timeline.motions = {{.5, 0, 1, 1, 42}, {10, 0, 2, 1, 5158.5f}};
  timeline.sizes = {{0, 0, 1070}, {6, 0, 960}};
  MotionPlayer actor(rom, song, timeline, 0, "RIN");
  Check(actor.Sample(10) && actor.layers.size() == 1, "Missing preview MOT");
  const auto layer = actor.layers.front();
  const auto expected = actor.world;
  // 预演与实时物理共用运动根。支点默认锁 XZ 后，显示根会额外平移，
  // 这里分别检查物理缩放和未缩放的可见根，防止把修正二次传给物理。
  const auto placement = actor.MotionModel();
  const auto root = rig::Pos(expected[0]);
  const auto displayed = rig::TransformPoint(actor.model, root);
  Check(placement == rig::Scale({.96f, .96f, .96f}) &&
            actor.model != placement &&
            std::abs(displayed.x - root.x) < 1.e-6f &&
            std::abs(displayed.z - root.z) < 1.e-6f,
        "Default pivot moved the visible root or changed the physics model");
  Check(layer.frame == 5158.5 && layer.motion_id >= 0,
        "Unexpected preview motion id or local frame");
  Check(actor.Sample(1) && actor.layers.size() == 1 &&
            actor.layers.front().motion_id != layer.motion_id,
        "Expected a different active MOT");
  const auto playing = actor.world;
  const auto model = actor.model;
  const auto motion_model = actor.MotionModel();
  Check(motion_model == rig::Scale({1.07f, 1.07f, 1.07f}), "Wrong first size");
  const auto active = actor.layers.front();
  std::vector<rig::IkGoal> before, after;
  actor.IkGoals(before);
  Matrices joints{};
  Mat stage{};
  Check(actor.SamplePhysicsClip(layer.motion_id, layer.frame, 10, joints,
                                stage) &&
            stage == placement,
        "Physics MOT placement");
  for (auto name : {"j_kao_wj", "kl_mune_b_wj", "j_ude_l_wj", "j_ude_r_wj"}) {
    const int node = actor.Find(name);
    Check(node >= 0 && joints[node] == expected[node],
          std::string("Incorrect physics joint ") + name);
  }
  actor.IkGoals(after);
  Check(actor.visible && actor.world == playing && actor.model == model &&
            actor.layers.size() == 1 &&
            actor.layers.front().frame == active.frame &&
            actor.layers.front().motion_id == active.motion_id &&
            !before.empty() && before.size() == after.size(),
        "Physics sampling changed active playback");
  for (std::size_t i = 0; i < before.size(); ++i)
    Check(before[i].tip == after[i].tip &&
              rig::Length2(before[i].world - after[i].world) == 0,
          "Physics sampling overwrote live IK inputs");

  Check(!actor.Sample(.1) &&
            actor.SamplePhysicsClip(layer.motion_id, layer.frame, .1, joints,
                                    stage) &&
            stage == motion_model && stage != placement && !actor.visible &&
            actor.layers.empty(),
        "Hidden actor must accept local MOT frames and use the selected size");
  const auto saved = joints;
  const auto invalid = [&](int id, double frame, double seconds) {
    Check(!actor.SamplePhysicsClip(id, frame, seconds, joints, stage) &&
              joints == saved && stage == motion_model,
          "Invalid physics MOT request changed the output");
  };
  invalid(-1, 0, 1);
  invalid(std::numeric_limits<int>::max(), 0, 1);
  invalid(layer.motion_id, -1, 1);
  invalid(layer.motion_id, layer.frames, 1);
  invalid(layer.motion_id, std::numeric_limits<double>::quiet_NaN(), 1);
  invalid(layer.motion_id, 0, std::numeric_limits<double>::infinity());
  Check(actor.Sample(1) && actor.world == playing && actor.model == model,
        "Physics sampling changed the subsequent playback pose");
}

// 检查头部距光轴的投影半径。只看 MOT 自身的骨长无法识别旋转次序错误。
void OuterPlacement(const Rom& rom) {
  struct Shot {
    int pv, slot;
    double seconds;
    float max_radius;
    bool upright;
  };

  constexpr Shot shots[] = {
      {262, 0, 166.75, .35f, true},  {435, 0, 55.375, .2f, false},
      {604, 0, 191.625, .2f, true},  {620, 1, 56.625, .3f, false},
      {722, 0, 174.375, .3f, false}, {728, 1, 58.375, .85f, false}};
  for (const auto& shot : shots) {
    const auto label = "PV" + std::to_string(shot.pv) + " outer placement";
    auto source = rom.Find(shot.pv);
    Check(source && source->Choose(), label + " chart");
    auto song = source->ForChart(*source->Choose());
    auto timeline = ChartTimeline::Load(source->Choose()->path);
    auto cue =
        std::find_if(timeline.cameras.rbegin(), timeline.cameras.rend(),
                     [&](const auto& key) { return key.time <= shot.seconds; });
    Check(cue != timeline.cameras.rend() &&
              !timeline.UsesEdit(shot.seconds, &*cue),
          label + " camera cue");
    auto camera =
        CameraTrack::Load(rom.root, song).Sample(timeline, *cue, shot.seconds);
    Check(camera && camera->fov > .01f && camera->fov < 3.1f,
          label + " missing camera");
    MotionPlayer actor(rom, song, timeline, shot.slot, song.cast.at(shot.slot));
    Check(actor.Sample(shot.seconds), label + " actor hidden");
    if (actor.layers.size() == 1 && !actor.layers.front().held) {
      const auto& layer = actor.layers.front();
      Matrices joints;
      Mat stage;
      Check(actor.SamplePhysicsClip(layer.motion_id, layer.frame, shot.seconds,
                                    joints, stage) &&
                stage == actor.MotionModel() && joints[13] == actor.world[13],
            label + " physics placement");
    }
    const Vec eye{camera->eye[0], camera->eye[1], camera->eye[2]};
    const Vec target{camera->target[0], camera->target[1], camera->target[2]};
    const auto axis = rig::Unit(target - eye);
    const auto head =
        rig::TransformPoint(actor.model, rig::Pos(actor.world[13]));
    const float depth = rig::Dot(head - eye, axis);
    Check(depth > 0, label + " head behind camera");
    float radius = rig::Length(rig::Cross(head - eye, axis)) /
                   (depth * std::tan(camera->fov * .5f));
    Check(radius < shot.max_radius,
          label + " head off axis " + std::to_string(radius));
    if (shot.upright) {
      auto root = rig::TransformPoint(actor.model, rig::Pos(actor.world[0]));
      Check(rig::Unit(head - root).y > .95f,
            label + " incorrect torso orientation");
    }
  }
}

// 以 PV832 左臂的超程、回缩和多层过渡帧验证伸直动作不会被人为缩短。
void ArmReach(const Rom& rom) {
  auto song = rom.Find(832);
  Check(song && song->Choose(), "Missing PV832 arm fixture");
  auto tl = ChartTimeline::Load(song->Choose()->path, 1);
  MotionPlayer actor(rom, *song, tl, 0, song->cast.at(0));
  auto reach = [](const MotionPlayer& p) {
    auto position = [&](int node) { return rig::Pos(p.world[node]); };
    Near(rig::Length(position(109) - position(110)), 0, 1e-6f,
         "Wrist separated from forearm tip");
    return rig::Length(position(109) - position(106));
  };
  // intervals.csv 中的目标在 367 帧仍超出手臂可达半径，第 368 帧回到范围内。
  for (int frame : {104, 367, 368, 620}) {
    Check(actor.Sample(frame / 60.) &&
              actor.layers.front().name == "PV832_HIH_P1_00",
          "Missing PV832 arm frame");
    Near(reach(actor), frame == 368 ? .4179493f : .418f, 2e-6f,
         "PV832 arm reach " + std::to_string(frame));
  }
  // 两层冻结动作和当前动作都应保持伸直，旧层限幅会在混合期再次弯肘。
  Song single;
  single.cast[0] = "MIK";
  single.parts[0][1] = "PV832_HIH_P1_00";
  ChartTimeline mixed;
  mixed.motions = {{0, 0, 1, 1},
                   {1, 0, 1, 1, 104, 0, 2, 1, 0},
                   {1.25, 0, 1, 1, 210, 0, 2, 1, 1}};
  MotionPlayer fades(rom, single, mixed, 0, "MIK");
  Check(fades.Sample(1.5) && fades.layers.size() == 3,
        "PV832 interrupted cross-fade");
  Near(reach(fades), .418f, 2e-6f, "PV832 outgoing arm reach");
}

// 逐帧核对两段原始 MOT 的腕点、手臂伸展半径和非共线时的肘尖朝向。
void ArmSweep(const Rom& rom) {
  Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  int frames = 0, poles = 0;
  float error = 0;
  for (auto name : {"PV043_RTS_00_C00_00A", "PV832_HIH_P1_00"}) {
    auto clip = library.Get(name);
    Check(bool(clip), "Missing arm sweep fixture");
    for (int f = 0; f < clip->frames; ++f) {
      Values values;
      clip->Sample(f, values);
      Pose pose;
      pose.Primary(bank, values);
      pose.Rebuild(bank);
      ++frames;
      for (int i : {102, 135}) {
        auto& c = bank.controls[i];
        auto delta = [&](int node) {
          return rig::Pos(pose.world[node]) - rig::Pos(pose.world[c.node]);
        };
        auto tip = delta(c.node + 3);
        Near(rig::Length(tip - delta(c.node + 4)), 0, 1e-6f, "Detached wrist");
        auto distance =
            rig::Length(Read(values, c.offset) - rig::Pos(pose.world[c.node]));
        float radius =
            bank.positions[c.position + 1].x + bank.positions[c.position + 2].x;
        auto gap = std::abs(rig::Length(tip) - std::min(distance, radius));
        Check(gap < 2e-6f, "Arm reach error");
        error = std::max(error, gap);
        auto axis = rig::Unit(tip);
        auto project = [&](Vec v) { return v - axis * rig::Dot(axis, v); };
        auto elbow = project(delta(c.node + 2)), pole = project(delta(c.pole));
        if (rig::Length(elbow) <= 1e-5f || rig::Length(pole) <= 1e-5f)
          continue;
        Check(rig::Dot(elbow, pole) > 0, "Inverted elbow at " + clip->name +
                                             " frame " + std::to_string(f));
        ++poles;
      }
    }
  }
  // 双精度参考共 42,514 个非共线手臂，单精度目标在完全伸直处可能跨过分类阈值。
  Check(frames == 22207 && poles > 0, "Incomplete arm sweep");
  std::cout << frames << " arm frames, " << poles
            << " elbow directions, max reach error " << error << '\n';
}

// 无 PLAYDATA 的实机动作以首次派发为起点。PV044 两组时刻来自 FT 实机时钟，
// PV047、PV051 用真实的同名动作重申和构造的跨帧间隔检查同一逻辑。
void MotionDispatch(const Rom& rom) {
  struct Entry {
    int song, slot;
    double before, first, next;
    float first_ratio, next_ratio;
    bool repeated;
  };

  constexpr Entry cases[] = {
      {44, 0, 10.960382, 10.990441, 11.010342, 1.80432f, 1.19286f, false},
      {44, 1, 13.426843, 13.443692, 13.459809, 1.01106f, .96636f, false},
      {47, 0, 103.992, 104.008, 104.024, .96f, .9375f, true},
      {51, 0, 112.486, 112.509, 112.534, 1.38f, 1.5f, true}};
  for (const Entry& e : cases) {
    const auto* source = rom.Find(e.song);
    Check(source && source->Choose(), "Missing dispatch fixture");
    const auto timeline = ChartTimeline::Load(source->Choose()->path);
    const auto& motions = timeline.motions;
    const auto cue =
        std::find_if(motions.begin(), motions.end(), [&](const MotionCue& c) {
          return c.performer == e.slot && c.time > e.before &&
                 c.time <= e.first;
        });
    Check(cue != motions.end() && cue->previous >= 0 &&
              (cue->index == motions.at(cue->previous).index) == e.repeated &&
              cue->playdata_ns < 0 && cue->lookup_frame == 0,
          "Expected a motion without PLAYDATA");
    MotionPlayer actor(rom, *source, timeline, e.slot, source->cast.at(e.slot));
    auto sample = [&](double seconds, float ratio) {
      Check(actor.Sample(seconds, ratio) && !actor.layers.empty(),
            "Missing runtime motion");
      return actor.layers.front().frame;
    };
    const double absolute = cue->FrameAt(e.first, 0);
    Check(std::abs(sample(e.first, e.first_ratio) - absolute) < 1.e-5,
          "First seek reset a motion to its first frame");
    sample(e.before, 1.f);
    Check(sample(e.first, e.first_ratio) == 0 && sample(e.first, 1.f) == 0 &&
              sample(e.next, e.next_ratio) == e.next_ratio,
          "Clock advanced on dispatch, repeated draw or wrong step");
    Check(std::abs(sample(e.first, 1.f) - absolute) < 1.e-5,
          "Rewind reused the dispatched clock");
    actor.ResetPhase();
    Check(std::abs(sample(e.first, 1.f) - absolute) < 1.e-5,
          "Explicit seek reused the dispatched clock");
  }
}

// PV407 把一个 MOT 切成多段改速。演出局部帧连续，装备查询始终取脚本零帧。
// 同时检查绝对定位、按拍推进、冻结、整段回绕和强制重选的相反分支。
void BodyMotionClock(const Rom& rom) {
  const auto* song = rom.Find(407);
  Check(song && song->Choose(), "Missing body rate fixture");
  auto timeline = ChartTimeline::Load(song->Choose()->path);
  Check(timeline.motions.size() >= 2 && timeline.motions[1].playdata_ns == 0 &&
            timeline.motions[1].lookup_frame == 0,
        "Missing zero-offset SET_PLAYDATA");
  MotionPlayer actor(rom, *song, timeline, 0, song->cast.at(0));
  auto sample = [](MotionPlayer& player, double time, float step = 0.f) {
    Check(player.Sample(time, step) && player.layers.size() == 1,
          "Missing single-layer body pose");
    return player.layers.front();
  };
  const auto change = sample(actor, 3.15);
  Check(change.skin_frame == 0 && change.frames == 521,
        "A rate change overwrote the equipment key");
  Near(change.frame, 120.96f, .001f, "First rate change");
  Near(sample(actor, 7.5).frame, 306.27f, .001f, "Accumulated rate change");
  Near(sample(actor, 91.5).frame, 10.83f, .002f,
       "Loop period must omit the duplicate end");
  const auto head = actor.world[101];
  Near(sample(actor, 93).frame, 72.93f, .002f, "Motion held the last key");
  Check(rig::Length(rig::Pos(head) - rig::Pos(actor.world[101])) > .001f,
        "Loop changed the counter but left the body frozen");
  const auto pause = sample(actor, 100);
  Check(pause.rate == 0 && pause.frame > 5 && pause.frame < 6,
        "Zero speed reset the pose");
  Near(sample(actor, 101).frame, pause.frame, 1.e-5f, "Freeze drifted");
  const float earlier = sample(actor, 119.5).frame;
  Near(sample(actor, 120.7).frame, earlier + 8.64f, .002f,
       "Repeated same speed");
  const float old = sample(actor, 3.14, 1.f).frame;
  const float live = sample(actor, 3.17, 1.8f).frame;
  Near(live, old + .71f * 1.8f, 1.e-5f, "New rate missed its dispatch");
  Near(sample(actor, 3.17, 1.8f).frame, live, 1.e-5f, "Double dispatch");
  Near(sample(actor, 3.15, 1.f).frame, change.frame, .001f, "Backward seek");

  // 正的 PLAYDATA 间隔强制重选同一动作，不能沿用上一段已经推进的时钟。
  auto& forced = timeline.motions[1];
  forced.playdata_ns = 500000000;
  forced.lookup_frame = 30;
  forced.frame = 30;
  forced.rate = 1;
  MotionPlayer reset(rom, *song, timeline, 0, song->cast.at(0));
  sample(reset, 3.14, 1.f);
  Near(sample(reset, 3.15, .6f).frame, 30.f, .001f, "Forced reselect");
}

// 同一编辑动作由 0.98 倍变为 0.25 倍，旧层应从切换点继续走，不能沿用旧速度。
// 对照固定时刻和实机增量路径，核对供物理采样的层记录与回跳的可重复性。
void EditCrossRate(MotionPlayer& actor) {
  constexpr double kChange = 14.16599;
  constexpr double kProbe = 14.30483341217041;
  Check(actor.Sample(kChange) && actor.layers.size() == 2,
        "Missing cross at speed change");
  const auto initial = actor.layers.back();
  // 固定时刻读取混合中的腹部。回看动作不能把播放器的首层换到目标时刻。
  const auto abdomen = actor.CameraAnchorAt(kChange);
  Check(abdomen && rig::Length2(*abdomen - rig::Pos(rig::Mul(actor.model,
                                                             actor.world[4]))) <
                       1.e-10f,
        "Cross-faded camera anchor differs from visible n_hara");
  Check(initial.frames == 577 && std::abs(initial.frame - 544.896) < .001,
        "Prior edit phase before speed change");
  const double step = (kProbe - kChange) * 60.;
  // 编辑动作也可能没有 PLAYDATA，但从指定百分比按实际经过时间采样。
  const double late = kChange + .015;
  Check(actor.Sample(kChange - .01, 1.f), "Missing pre-dispatch edit motion");
  const double prior = actor.layers.front().frame;
  Check(
      actor.Sample(late, 1.5f) && actor.layers.size() == 2 &&
          std::abs(actor.layers.front().frame - (576. * .96 + .9 * .25)) < .001,
      "Edit action mistaken for an unanchored SET_MOTION");
  // 44C460 先以本拍进度计算权重，再累计实机步长。这里故意让脚本
  // 间隔和 M 不成比例，并在首拍重复采样，避免错误退回绝对时刻。
  auto cross = [&](double seconds, float ratio, double weight) {
    Check(actor.Sample(seconds, ratio) && actor.layers.size() == 2 &&
              std::abs(actor.layers.front().weight - weight) < 1.e-6,
          "Edit cross did not consume the prior update exactly once");
  };
  cross(late, 3.f, 0.);
  const double dispatched = prior + 1.5 * .25;
  Check(actor.CameraAnchorAt(kProbe).has_value(),
        "Missing history sample during an active cross-fade");
  Check(std::abs(actor.layers.back().frame - dispatched) < .001,
        "Previous clip sampled at a reconstructed dispatch time");
  cross(late + .015, .6f, 1.5 / 12.);
  cross(late + .03, .75f, 2.1 / 12.);
  Check(std::abs(actor.layers.back().frame - dispatched - 1.35 * .25) < .001,
        "Previous clip and fade timer did not advance independently");
  cross(late + .2, 10.f, 2.85 / 12.);
  Check(actor.Sample(late + .22, 1.f) && actor.layers.size() == 1,
        "Finished edit cross retained its source");
  cross(late, 1.f, .015 / .2);
  actor.ResetPhase();
  cross(late, 1.f, .015 / .2);
  const double old_frame = initial.frame + step * .25;
  for (const bool runtime : {false, true}) {
    actor.ResetPhase();
    Check(actor.Sample(kChange, runtime ? 1.f : 0.f) &&
              actor.Sample(kProbe, runtime ? float(step) : 0.f) &&
              actor.layers.size() == 2,
          "Missing cross layer");
    Check(std::abs(actor.layers.front().frame - (576. * .96 + step * .25)) <
                  .001 &&
              std::abs(actor.layers.back().frame - old_frame) < .001 &&
              actor.layers.back().rate == .25f,
          "Active clip clocks did not share incoming speed");
    Check(std::abs(actor.layers.front().weight - step / 12.) < 1.e-5,
          "Clip speed changed the fade duration");
  }
  actor.ResetPhase();
}

// 重叠过渡时，Cross 的旧层按新倍率推进，Freeze 的旧层停在切换时刻。回跳后应恢复相同姿态。
void TransitionHistory(MotionPlayer& player, double time, std::size_t layers,
                       bool freeze) {
  Check(player.Sample(time) && player.layers.size() == layers,
        "Missing interrupted motion layer");
  const auto pose = player.world;
  const auto before = player.layers;
  Check(player.Sample(time + 1. / 120) && player.layers.size() == layers,
        "Lost layer on half frame");
  Check(player.layers.front().weight > before.front().weight,
        "Stopped incoming fade");
  if (freeze) {
    for (std::size_t i = 1; i < layers; ++i)
      Check(player.layers[i].frame == before[i].frame &&
                player.layers[i].weight == before[i].weight,
            "Frozen motion advanced after interruption");
  } else {
    Check(player.layers[1].weight > before[1].weight,
          "Interrupted cross stopped fading");
    for (std::size_t i = 1; i < layers; ++i)
      Check(player.layers[i].rate == before.front().rate &&
                std::abs(player.layers[i].frame - before[i].frame -
                         .5 * before.front().rate) < 1.e-5,
            "Cross source retained its previous speed");
  }
  Check(player.Sample(time) && player.world == pose,
        "Seeking changed interrupted pose");
}

// 在角色替换和连续动作切换后，手腕必须与前臂末端重合。HAND_SCALE 会缩放手部，
// 故先去除均匀缩放，再按 2F3B50 的整角和 0.333 倍角核对两侧各三个辅助控制。
void TransitionWrists(const Rom& rom, bool full) {
  std::size_t visible = 0, blending = 0, depth = 0;
  float gap = 0, roll_error = 0;
  for (const auto& source : rom.songs) {
    if (!full && source.id != 413 && source.id != 436)
      continue;
    if (source.MusicOnly() || !source.Choose())
      continue;
    const auto timeline = ChartTimeline::Load(source.Choose()->path);
    std::map<int, std::set<double>> moments;
    for (const auto& cue : timeline.motions) {
      if (!cue.Blending(cue.time))
        continue;
      for (double dt : {-1. / 120, 0., 1. / 120, cue.blend_seconds / 4,
                        cue.blend_seconds / 2, cue.blend_seconds})
        moments[cue.performer].insert(cue.time + dt);
    }
    if (moments.empty())
      continue;
    const auto song = source.ForChart(*source.Choose());
    for (const auto& [slot, times] : moments) {
      std::set<std::string> cast{song.cast.at(slot)};
      if (full)
        cast.insert({"RIN", "KAI"});
      for (const auto& character : cast) {
        MotionPlayer actor(rom, song, timeline, slot, character);
        if (slot == 0 && song.id == 413) {
          TransitionHistory(actor, 3.176, 3, false);
          EditCrossRate(actor);
        }
        if (slot == 0 && song.id == 436) {
          TransitionHistory(actor, 57.45, 3, true);
          TransitionHistory(actor, 59.65, 4, true);
        }
        Skeleton target(rom, character);
        std::array<int, 201> parent;
        actor.Hierarchy(parent);
        auto local = [&](int node) {
          auto m = rig::Mul(rig::Inverse(actor.world[parent[node]]),
                            actor.world[node]);
          float scale = rig::Length(rig::TransformVector(m, {1, 0, 0}));
          Check(scale > 0, "Degenerate wrist transform");
          for (int k = 0; k < 12; ++k)
            m[k] /= scale;
          return m;
        };
        for (double t : times) {
          if (!actor.Sample(t))
            continue;
          ++visible;
          blending += actor.layers.size() > 1;
          depth = std::max(depth, actor.layers.size());
          for (int side = 0; side < 2; ++side) {
            const int j = 110 + 36 * side;
            auto delta =
                rig::Pos(actor.world[j]) - rig::Pos(actor.world[j - 1]);
            Check(std::isfinite(rig::Length2(delta)), "Invalid wrist position");
            gap = std::max(gap, rig::Length(delta));
            const float roll = Angles(local(j)).x;
            for (int i = 0; i < 3; ++i) {
              const auto m = local(target.controls[124 + 33 * side + i].node);
              const float expected = i ? roll * .333f : roll;
              Check(std::isfinite(expected) && std::isfinite(m[5]) &&
                        std::isfinite(m[6]),
                    "Invalid wrist roll");
              roll_error =
                  std::max({roll_error, std::abs(std::sin(expected) - m[6]),
                            std::abs(std::cos(expected) - m[5])});
            }
          }
        }
      }
    }
  }
  Check(blending > 0 && depth >= 4, "Missing multi-layer wrist fixtures");
  Near(gap, 0, 1e-6f, "Wrist gap during transition");
  Near(roll_error, 0, 3e-6f, "Wrist roll during transition");
  std::cout << visible << " transition poses, " << blending
            << " active blends, max layers " << depth << ", wrist gap " << gap
            << " m, roll axis error " << roll_error << '\n';
}

// 原版闭眼时眼球和高光仍保留刚性变换。分别检查左右眼的竖轴，允许目线旋转。
void RigidEyes(const MotionPlayer& actor, const std::string& label) {
  for (int node : {20, 21, 22, 23, 24, 25, 26, 27})
    Near(rig::Length(rig::TransformVector(actor.world[node], {0, 1, 0})), 1,
         1e-5f, label + " eye scale at node " + std::to_string(node));
}

// 将局部嘴、眼、手势与手部缩放叠加在同一动作上，验证释放及回跳互不干扰。
void Partial(const Rom& rom) {
  Song song;
  song.cast[0] = "MIK";
  song.parts[0][1] = "CMN_HAND_RESET";
  song.parts[0][2] = "CMN_MCA00_50_10";
  ChartTimeline tl;
  tl.motions.push_back({0, 0, 1, 0});
  tl.motions.push_back({3, 0, 2, 1, 0, 0, 1, .5, 0});
  tl.motions.push_back({3.125, 0, 1, 1, 0, 0, 2, .5, 1});
  tl.faces = {{1, 0, 18, 1, 100, 1000, 0},
              {1, 0, 19, 0, 100, 1000, 0},
              {2, 0, 18, 2, 100, 1000, 0},
              {2, 0, 19, 9, 100, 1000, 0}};
  tl.hands = {{1, 0, 0, 1, 100, 1000}, {2, 0, 0, 9, 100, 1000}};
  tl.hand_scales = {{1, 0, 0, 1500}, {2, 0, 0, 0}};
  MotionPlayer actor(rom, song, tl, 0, "MIK");
  Check(!actor.Sample(-1) && actor.Sample(0), "Before first motion");
  auto open = actor.world;
  Check(actor.Sample(1.5), "Missing partial pose");
  for (int lower : {63, 77})
    Near(rig::Length(rig::Pos(actor.world[lower + 6]) -
                     rig::Pos(actor.world[lower])),
         0, 1e-5f, "Lid seam");
  RigidEyes(actor, "Full blink");
  for (int node = 20; node < 28; ++node)
    Check(actor.world[node] == open[node],
          "Blink shifted the neutral eyeball or highlight");
  Near(rig::Length(rig::TransformVector(actor.world[110], {0, 1, 0})), 1.5f,
       1e-5f, "Wrist scale");
  Check(actor.world[37] != open[37] && actor.world[148] == open[148],
        "Independent mouth and hands");
  Check(actor.Sample(2.5) && actor.world == open, "Release to main motion");
  Check(actor.Sample(3.25) && actor.layers.size() == 3,
        "Overlapping motion layers");
  Check(actor.layers[1].motion_id == 123 && actor.layers[1].frames == 23 &&
            actor.layers[1].name == "CMN_MCA00_50_10" &&
            actor.layers[1].frame == 7.5,
        "Frozen animation source");
  Check(actor.layers[0].weight == .25f && actor.layers[1].weight == .25f &&
            actor.layers[2].weight == 1.f,
        "Interrupted layer weights");
  Check(actor.Sample(3.0) && actor.layers.size() == 2 &&
            actor.layers[0].frame == 0,
        "Rewind during cross-fade");
  Check(!actor.Sample(-1) && actor.layers.empty(),
        "Stale motion layers while hidden");
}

// 主动作已张嘴时，绑定的 RESET 仍须到达原始片段，未绑定的 9 号才回到实时 MOT。
// 固定主动作帧，只让局部轨跨过过渡起点和终点，分别核对下颌、牙齿和嘴唇。
void MouthTransitions(const Rom& rom) {
  constexpr int shifts[] = {15, 33, 35, 37, 39, 41, 43,
                            45, 47, 49, 51, 53, 55, 97};

  struct Sample {
    int pv;
    double onset, release;
  };

  const Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  const int jaw = bank.controls[13].node;
  for (const auto sample :
       {Sample{612, 90.092, 98.89967}, Sample{832, 157.15, 156.46666}}) {
    auto source = rom.Find(sample.pv);
    Check(source && source->Choose(), "Missing KUCHI reference song");
    const auto chart = source->Choose();
    auto song = source->ForChart(*chart);
    const auto timeline = ChartTimeline::Load(chart->path);
    const auto& character = song.cast.at(0);
    for (int id : {8, 28, 9}) {
      auto tl = timeline;
      // 8 保留原始 DSC。其余两次只替换 RESET 编号，保持实际时长和前后动作。
      for (auto& cue : tl.faces)
        if (cue.performer == 0 && cue.command == 19 && cue.index == 8)
          cue.index = id;
      const auto reset = library.Common(character, id == 8    ? 132
                                                   : id == 28 ? 133
                                                              : 131);
      Check(bool(reset) == (id != 9), "Unexpected KUCHI slot binding");
      Values neutral;
      if (reset)
        reset->Sample(reset->frames - 1, neutral);
      PartialTracks tracks(library, rom, song, tl, 0, character, bank);
      for (const double time : {sample.onset, sample.release}) {
        const auto cue = std::find_if(
            tl.motions.rbegin(), tl.motions.rend(),
            [&](const auto& c) { return c.performer == 0 && c.time <= time; });
        Check(cue != tl.motions.rend() && !cue->Blending(time),
              "KUCHI fixture at a motion cut");
        auto clip = library.Get(song.Motion(0, cue->index, chart));
        Check(bool(clip), "Missing live KUCHI motion");
        const double frame = cue->FrameAt(time, clip->frames);
        Values values;
        clip->Sample(frame, values);
        Pose original;
        original.Primary(bank, values);
        const auto turn = Angles(original.local[jaw]);
        Check(rig::Length(turn) > .05f,
              "KUCHI fixture has no base jaw rotation");
        auto driven = [&](double t) {
          auto pose = original;
          tracks.Apply(pose, bank, values, t, *clip, frame);
          return pose;
        };
        const double sign = time == sample.onset ? 1. : -1.;
        const auto edge = driven(time + sign * 1e-7);
        const auto target =
            reset ? Read(neutral, bank.controls[13].offset) : turn;
        Near(rig::Length(Angles(edge.local[jaw]) - target), 0, 1e-6f,
             "KUCHI jaw discontinuity");
        for (int control : shifts) {
          const auto shift = reset
                                 ? Read(neutral, bank.controls[control].offset)
                                 : original.translations[control];
          Near(rig::Length(edge.translations[control] - shift), 0, 1e-7f,
               "KUCHI tooth or lip discontinuity");
        }
        const auto active = driven(time + sign * .05);
        // 相邻口型可共用同一闭合下颌，仍须驱动至少一个牙齿或唇部控制。
        const bool jaw_moved =
            rig::Length(Angles(active.local[jaw]) - target) > 1e-4f;
        const bool lip_moved =
            std::any_of(std::begin(shifts), std::end(shifts), [&](int control) {
              return rig::Length(active.translations[control] -
                                 edge.translations[control]) > 1e-5f;
            });
        Check(jaw_moved || (reset && lip_moved),
              "KUCHI transition did not play");
      }
    }
  }
  std::cout << "KUCHI reset, old reset and release passed (PV612/832)\n";
}

// 在局部轨尚未结束时插入新的预设，验证未被覆盖的 MOT 分量仍能随时间更新。
void InterruptedFaces(const Rom& rom) {
  Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  auto clip = library.Get("CMN_HAND_RESET");
  Check(bool(clip), "Missing face bind pose");
  Values values;
  clip->Sample(0, values);
  Song song;
  ChartTimeline tl;
  // 中断时三条混合轨都还保留 75% 的底层 MOT。
  tl.faces = {{1, 0, 21, 0, 1000, 1000, 0},
              {1, 0, 22, 0, 1000, 1000, 0},
              {1, 0, 19, 0, 1000, 1000, 0}};
  PartialTracks initial(library, rom, song, tl, 0, "MIK", bank);
  tl.faces.push_back({1.25, 0, 21, 1, 1000, 1000, 0});
  tl.faces.push_back({1.25, 0, 22, 1, 1000, 1000, 0});
  tl.faces.push_back({1.25, 0, 19, 2, 1000, 1000, 0});
  PartialTracks interrupted(library, rom, song, tl, 0, "MIK", bank);
  auto sample = [&](const PartialTracks& track, double time, float scale) {
    Pose pose;
    pose.Primary(bank, values);
    int node = bank.controls[17].node;
    pose.local[node] = Rotation({.04f * scale, -.02f * scale, 0});
    pose.translations[65].y = .002f * scale;
    track.Apply(pose, bank, values, time, *clip, 0);
    return std::pair{Angles(pose.local[node]), pose.translations[65]};
  };
  auto a = sample(initial, 1.25, 1), b = sample(interrupted, 1.25, 1);
  Near(rig::Length(a.first - b.first), 0, 1e-6f,
       "Eye jump at interrupted LOOK_ANIM");
  Near(rig::Length(a.second - b.second), 0, 1e-7f,
       "Lid jump at interrupted FACE");
  // 后续帧及回跳均重新读取当前动作值。
  auto live = sample(interrupted, 1.75, 1), zero = sample(interrupted, 1.75, 0);
  Near(live.first.x - zero.first.x, .04f * .75f * .5f, 1e-6f,
       "Interrupted eye MOT weight");
  Near(live.second.y - zero.second.y, .002f * .75f * .5f, 1e-7f,
       "Interrupted lid MOT weight");
  auto rewind = sample(interrupted, 1.25, 1);
  Near(rig::Length(rewind.first - b.first) +
           rig::Length(rewind.second - b.second),
       0, 1e-7f, "Face seek drift");
  auto lips = [&](float scale) {
    Pose pose;
    pose.Primary(bank, values);
    const int jaw = bank.controls[13].node;
    pose.local[jaw] = Rotation({.05f * scale, 0, 0});
    pose.translations[43].y = .009f * scale;
    interrupted.Apply(pose, bank, values, 1.75, *clip, 0);
    return std::pair{Angles(pose.local[jaw]).x, pose.translations[43].y};
  };
  const auto open = lips(1), closed = lips(0);
  Near(open.first - closed.first, .05f * .75f * .5f, 1e-6f,
       "Interrupted jaw MOT weight");
  Near(open.second - closed.second, .009f * .75f * .5f, 1e-7f,
       "Interrupted lip MOT weight");
}

// 每个演员使用自己的满权重笑眼及单眼 MOT。位 0 为左眼，位 1 为右眼。
// 眼睑之外的眉形保持常态，独立闭眼只覆盖活动眼睑控制。
void AuthoredLids(const Rom& rom) {
  struct Expression {
    int id, mask;
  };

  constexpr Expression shapes[] = {{1, 3},  {4, 1},  {42, 1}, {43, 2},
                                   {44, 1}, {45, 2}, {66, 3}, {76, 3}};

  struct Pair {
    int id, open, closed;
  };

  constexpr Pair pairs[] = {{4, 23, 128}, {2, 57, 61}, {65, 59, 63}};
  const Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  const auto neutral = library.Get("CMN_HAND_RESET");
  Check(bool(neutral), "Missing neutral face");
  Values values;
  neutral->Sample(0, values);
  Song song;
  ChartTimeline tl;
  // 现代编辑模式保留独立指定的闭眼，普通模式的表情会重新选择睁眼。
  song.edit = 1;
  tl.script.modern = true;
  double time = 0;
  for (const auto& shape : shapes)
    tl.faces.push_back({time++, 0, 22, shape.id, 0, 1000, 0});
  tl.faces.push_back({time, 0, 18, 1, 0, 1000, 0});
  for (const auto& pair : pairs)
    tl.faces.push_back({time++, 0, 22, pair.id, 0, 1000, 0});
  for (const std::string who :
       {"MIK", "RIN", "LEN", "LUK", "MEI", "KAI", "NER", "HAK", "SAK", "TET"}) {
    PartialTracks track(library, rom, song, tl, 0, who, bank);
    Pose pose;
    double seconds = 0;
    auto sample = [&] {
      pose.Primary(bank, values);
      return track.Apply(pose, bank, values, seconds++, *neutral, 0);
    };
    for (auto [id, mask] : shapes) {
      auto state = sample();
      Check(state.has_lids && state.blink == 0, "Unexpected eye cue " + who);
      for (int eye = 0; eye < 2; ++eye)
        Near(state.covered[eye], float((mask >> eye) & 1), 1e-5f,
             who + " expression " + std::to_string(id));
    }
    for (auto [id, open, closed] : pairs) {
      auto state = sample();
      auto from = library.Common(who, open), to = library.Common(who, closed);
      Check(state.has_lids && state.blink == 1 && from && to,
            "Missing eyelid clip " + who);
      Values a, b;
      from->Sample(from->frames - 1, a);
      to->Sample(to->frames - 1, b);
      for (int joint : {25, 27, 29, 31, 57, 59, 61, 63, 65, 67, 69, 71,
                        73, 75, 77, 79, 81, 83, 85, 87, 89, 91, 93, 95}) {
        const auto target =
            Read(joint < 85 ? b : a, bank.controls[joint].offset);
        Near(rig::Length(pose.translations[joint] - target), 0, 1e-7f,
             who + " lid/brow pair " + std::to_string(id));
      }
    }
  }
  std::cout << "80 expressive eye masks and 30 ROM eyelid pairs passed\n";
}

// PV038 表情淡入 100 ms、独立闭眼立即生效。PV047 第二人在 40% 的 CLOSE_OLD 上
// 再次闭眼。直接比对原始控制，避免仅凭虹膜遮挡量把仍睁开的眼睑判成闭合。
void IndependentLids(const Rom& rom) {
  Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  auto check_pose = [&](int pv, int slot, double seconds, int common,
                        float weight) {
    auto source = rom.Find(pv);
    Check(source && source->Choose(), "Missing independent eyelid fixture");
    const auto song = source->ForChart(*source->Choose());
    const auto tl = ChartTimeline::Load(source->Choose()->path);
    auto cue = std::find_if(
        tl.motions.rbegin(), tl.motions.rend(), [&](const auto& motion) {
          return motion.performer == slot && motion.time <= seconds;
        });
    Check(cue != tl.motions.rend(), "Missing eyelid motion cue");
    const auto& who = song.cast.at(slot);
    const auto clip =
        library.Get(song.Motion(slot, cue->index, source->Choose()));
    const auto target = library.Common(who, common);
    Check(clip && target, "Missing eyelid motion pair");
    PartialTracks track(library, rom, song, tl, slot, who, bank);
    Values values, expected;
    const double frame = cue->FrameAt(seconds, clip->frames);
    clip->Sample(frame, values);
    target->Sample((target->frames - 1) * weight, expected);
    Pose pose;
    pose.Primary(bank, values);
    auto state = track.Apply(pose, bank, values, seconds, *clip, frame);
    Near(state.blink, weight, 1e-6f, "Independent eyelid weight");
    for (int joint : {59, 65, 73, 79}) {
      const auto offset = Read(expected, bank.controls[joint].offset);
      Near(rig::Length(pose.translations[joint] - offset), 0, 1e-7f,
           "PV" + std::to_string(pv) + " eyelid control " +
               std::to_string(joint));
    }
  };
  check_pose(38, 0, 0, 10, 1);
  check_pose(38, 0, .05, 10, 1);
  check_pose(47, 1, 58., 63, .4f);
  check_pose(47, 1, 59.6, 63, 1);
}

// 对齐播放器实际选中的主动作和局部帧。从 ROM 表情和眼睑轨读取左右闭合量，
// 同时核对播放器提交的眼部变换，避免把缩放眼球误判为正常眨眼。
class LidCheck {
  Skeleton bank_;
  Library library_;
  PartialTracks tracks_;

 public:
  // 与播放器共用传入的谱面快照，便于比较取消、打断或重排后的眼睑事件。
  LidCheck(const Rom& rom, const Song& song, const ChartTimeline& tl,
           int slot = 0)
      : bank_(rom, "CMN"),
        library_(rom, bank_),
        tracks_(library_, rom, song, tl, slot, song.cast.at(slot), bank_) {}

  // 左右顺序沿用 PartialTracks。独立眨眼量作用于双眼，WINK 与 LAUGH 按真实眼睑行程判定。
  void Expect(const MotionPlayer& actor, double seconds, float left,
              float right, const std::string& label) {
    Check(!actor.layers.empty(), label + " missing MOT layer");
    const auto& layer = actor.layers.front();
    auto clip = library_.Get(layer.name);
    Check(bool(clip), label + " missing " + layer.name);
    Values values;
    clip->Sample(layer.frame, values);
    Pose pose;
    pose.Primary(bank_, values);
    const auto state =
        tracks_.Apply(pose, bank_, values, seconds, *clip, layer.frame);
    Near(std::max(state.blink, state.covered[0]), left, 1e-5f,
         label + " left lid");
    Near(std::max(state.blink, state.covered[1]), right, 1e-5f,
         label + " right lid");
    RigidEyes(actor, label);
  }
};

// MOTHEAD 第二版的偏移从内表起点算。区分主动作视线、同步面部视线和损坏的指针。
void FaceMotionBindings() {
  Bytes bytes(160);
  const auto word = [&](int offset, unsigned value) {
    for (int shift = 0; shift < 32; shift += 8)
      bytes[offset++] = static_cast<std::uint8_t>(value >> shift);
  };
  word(0, 2);
  word(4, 16);
  word(16 + 4, 500);
  word(16 + 8, 500);
  word(16 + 12, 16);
  word(16 + 16, 24);
  word(16 + 24 + 0x18, 56);
  word(16 + 56, 0x35);
  word(16 + 64, 96);
  word(16 + 68, 0x39);
  word(16 + 76, 116);
  word(16 + 80, 0xffffffff);
  word(16 + 96, 214);
  word(16 + 108, 1);
  word(16 + 116, 224);
  word(16 + 128, 1);
  auto channels = FaceMotionChannels::Decode(bytes, 500);
  Check(channels.expression && !channels.gaze, "MOTHEAD primary gaze 224");
  word(16 + 116, 226);
  channels = FaceMotionChannels::Decode(bytes, 500);
  Check(channels.expression && channels.gaze, "MOTHEAD paired face and gaze");
  word(16 + 72, 1);
  channels = FaceMotionChannels::Decode(bytes, 500);
  Check(channels.expression && !channels.gaze, "MOTHEAD delayed gaze start");
  word(16 + 72, 0);
  word(16 + 76, 0x7fffffff);
  channels = FaceMotionChannels::Decode(bytes, 500);
  Check(!channels.expression && !channels.gaze, "MOTHEAD bad payload");
}

// 从最终骨架还原眼睑、眉毛的局部位移，与本角色表情 MOT 逐键比较。
// 曲目别名、换人、双人第二位及倒退复采都必须按当前主动作的局部帧寻址。
void PairedFaceMotions(const Rom& rom) {
  Skeleton source(rom, "CMN");
  Library library(rom, source);
  auto check = [&](int id, int slot, const std::string& who,
                   const std::string& motion,
                   std::initializer_list<double> frames) {
    const auto* song = rom.Find(id);
    Check(song && song->Choose(), "Missing paired face fixture");
    auto tl = ChartTimeline::Load(song->Choose()->path);
    auto clip = library.Get(who + "_FACE_" + motion);
    Check(clip != nullptr, "Missing authored face " + motion);
    MotionPlayer actor(rom, *song, tl, slot, who);
    Skeleton target(rom, who);
    for (double frame : frames) {
      Check(actor.Sample(frame / 60.) && !actor.layers.empty() &&
                actor.layers.front().name == motion,
            "Missing active face " + motion);
      RigidEyes(actor, motion);
      Values expected;
      clip->Sample(actor.layers.front().frame, expected);
      for (int index : {25, 29, 59, 65, 69, 73, 79, 83, 85, 91}) {
        const auto& joint = target.controls[index];
        const auto local = rig::Mul(rig::Inverse(actor.world[joint.parent]),
                                    actor.world[joint.node]);
        const auto value = Read(expected, source.controls[index].offset);
        Near(rig::Length(rig::Pos(local) - value), 0, 2e-6f,
             motion + " paired face control " + std::to_string(index));
      }
    }
  };
  // PV029 的 DSC 只有开场闭眼一次。MOT 中第 680–690 帧睁眼，965–969 帧眨眼。
  check(29, 0, "MIK", "PV029_MCA00_16_10",
        {0, 680, 683.5, 690, 960, 967, 975, 4800, 690});
  check(67, 0, "RIN", "PV029_MCA00_16_10", {0, 683.5, 690, 967});
  check(31, 0, "LUK", "PV031_MCA00_16_30", {3870, 11520});
  check(214, 1, "LEN", "PV214_MIG_P2", {1416, 7977});
  check(219, 0, "MIK", "PV219_GIRL", {54, 2595, 4724, 9882});
}

// PV268 的第二个演出位置在 7.43333 秒重新从第 446 帧开始。原始表情轨从 554 帧
// 经过 14 帧进入 LAUGH，到 590 帧才离开。该镜头的闭眼来自表情，独立 blink 为零。
void LaughTiming(const Rom& rom) {
  auto source = rom.Find(268);
  Check(source && source->Choose(), "Missing PV268 eye timing fixture");
  auto song = source->ForChart(*source->Choose());
  auto timeline = ChartTimeline::Load(source->Choose()->path);
  MotionPlayer actor(rom, song, timeline, 1, song.cast.at(1));
  LidCheck lids(rom, song, timeline, 1);
  auto check_lids = [&](double time, float closure) {
    Check(actor.Sample(time) && actor.layers.front().name == "PV268_CTW_P2",
          "PV268 performer 2");
    lids.Expect(actor, time, closure, closure, "PV268 laugh");
  };
  check_lids(9.25, 0);
  check_lids(9.7, 1);
  Near(float(actor.layers.front().frame), 582.f, .001f,
       "PV268 local motion frame");
  const auto closed = actor.world;
  check_lids(9.95, 0);
  check_lids(9.7, 1);
  Check(actor.world == closed, "PV268 expression drift after seek");
}

// PV238_SS_1P 在片段第 237 帧取 60% 的 KIRI 表情。独立的眨眼从第 245 帧
// 叠加至 249 帧，250 至 255 帧释放，不能将表情自身的眼睑运动重复叠加。
void ExpressionBlink(const Rom& rom) {
  auto song = rom.Find(238);
  Check(song && song->Choose(), "Missing PV238 expression fixture");
  auto tl = ChartTimeline::Load(song->Choose()->path, 1);
  Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  auto clip = library.Get("PV238_SS_1P"), mood = library.Get("MIK_FACE_KIRI"),
       shut = library.Get("MIK_FACE_KIRI_CL");
  Check(clip && mood && shut, "PV238 missing expression motions");
  PartialTracks track(library, rom, *song, tl, 0, "MIK", bank);
  Values values, open, closed;
  mood->Sample((mood->frames - 1) * .6, open);
  shut->Sample(shut->frames - 1, closed);
  auto sample = [&](int frame, float blink) {
    clip->Sample(frame, values);
    Pose pose;
    pose.Primary(bank, values);
    auto state = track.Apply(pose, bank, values, frame / 60., *clip, frame);
    Near(state.blink, blink, 1e-6f, "PV238 blink envelope");
    for (int id : {59, 65, 73, 79, 85, 91}) {
      auto offset = bank.controls[id].offset;
      auto expected = rig::Lerp(Read(open, offset), Read(closed, offset),
                                id < 85 ? blink : 0.f);
      Near(rig::Length(pose.translations[id] - expected), 0, 1e-6f,
           "PV238 expression and blink");
    }
  };
  sample(249, 1);
  sample(245, 0);
  sample(247, .5f);
}

// 以 Gram–Schmidt 投影独立验证 453E40 的两轴混合，生产端按原指令使用两次叉积。
Mat EyeReference(const Mat& from, const Mat& to, float fraction) {
  auto axis = [&](int i) {
    Vec unit{i == 0 ? 1.f : 0.f, i == 1 ? 1.f : 0.f, 0};
    return rig::Lerp(rig::TransformVector(from, unit),
                     rig::TransformVector(to, unit), fraction);
  };
  auto x = rig::Unit(axis(0));
  auto y = rig::Unit(axis(1) - x * rig::Dot(x, axis(1)));
  auto z = rig::Cross(x, y);
  return {x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, 0, 0, 0, 1};
}

// 对同一镜头临时选择无历史的 EDIT_EYE_ANIM 8，取得 ROM 相机目标作为独立输入。
// 只对原 DSC 23 的峰值与逐帧结果做比较，不依赖上一次测试遗留的姿态。
void CameraHistory(const Rom& rom) {
  auto song = rom.Find(39);
  Check(song && song->Choose(), "Missing PV039 camera fixture");
  auto tl = ChartTimeline::Load(song->Choose()->path, 1);
  auto raw = tl;
  double start = -1;
  for (auto& cue : raw.faces) {
    if (cue.performer || cue.command != 23 || !cue.index || cue.time > 140.4)
      continue;
    start = cue.time + cue.milliseconds * .001;
    cue.command = 79;
    cue.index = 8;
    cue.milliseconds = 0;
    cue.weight = 1000;
  }
  Check(std::abs(start - 138.36667) < .00002, "PV039 follow interval");
  MotionPlayer actor(rom, *song, tl, 0, song->cast.at(0));
  MotionPlayer reference(rom, *song, raw, 0, song->cast.at(0));
  auto left = [](const MotionPlayer& a) {
    return rig::Mul(rig::Inverse(a.world[20]), a.world[21]);
  };
  // 135.36666s 开启，3s 过渡。稳定跟随阶段 p4=500，两个相邻整帧各混入 25%。
  auto at = [&](double frame) { return start + frame / 60; };
  Check(actor.Sample(at(122)), "PV039 direct camera seek");
  auto direct = actor.world;
  for (int i = 120; i <= 122; ++i) {
    Check(actor.Sample(at(i - 1)) && reference.Sample(at(i)),
          "PV039 camera motion");
    auto target = EyeReference(rig::Identity(), left(reference), .5f);
    auto expected = EyeReference(left(actor), target, .25f);
    Check(actor.Sample(at(i)), "PV039 filtered gaze");
    Near(rig::Length(Angles(left(actor)) - Angles(expected)), 0, 3e-6f,
         "PV039 one-frame eye filter");
    if (i == 122)
      Check(Angles(target).y < -.03f && Angles(left(actor)).y > .02f,
            "PV039 filter bypass");
  }
  Check(direct == actor.world, "PV039 direct and continuous gaze disagree");
  auto last = left(actor);
  Check(reference.Sample(at(122.5)) && actor.Sample(at(122.5)),
        "PV039 half-frame gaze");
  auto expected = EyeReference(
      last, EyeReference(rig::Identity(), left(reference), .5f), .125f);
  Near(rig::Length(Angles(left(actor)) - Angles(expected)), 0, 3e-6f,
       "PV039 fractional eye filter");
  Check(actor.Sample(at(1)) && actor.Sample(at(122)) && actor.world == direct,
        "PV039 history on rewind");

  // 三个演员共用时间轴，各自的眼球历史必须独立。交错采样并强制淘汰旧帧。
  song = rom.Find(442);
  Check(song && song->Choose(), "Missing PV442 camera fixture");
  tl = ChartTimeline::Load(song->Choose()->path, 1);
  MotionPlayer a(rom, *song, tl, 0, song->cast.at(0)),
      b(rom, *song, tl, 2, song->cast.at(2));
  Check(a.Sample(13.68333) && b.Sample(116.66667), "PV442 cast history");
  auto first = a.world, third = b.world;
  Check(b.Sample(13.68333) && a.Sample(97.3), "PV442 interleaved samples");
  Check(b.Sample(116.66667) && b.world == third && a.Sample(13.68333) &&
            a.world == first,
        "PV442 shared eye history");
}

// 通过原谱面和公共姿态逐项核对目线开关、双眼对焦、眨眼、单侧闭眼和镜头切换。
void FaceTracks(const Rom& rom) {
  auto sample = [&](int id, auto test) {
    auto song = rom.Find(id);
    Check(song && song->Choose(),
          "Missing face fixture PV" + std::to_string(id));
    auto tl = ChartTimeline::Load(song->Choose()->path, 1);
    MotionPlayer actor(rom, *song, tl, 0, song->cast.at(0));
    test(actor, tl);
  };
  auto eye = [](const MotionPlayer& actor, int parent) {
    return Angles(
        rig::Mul(rig::Inverse(actor.world[parent]), actor.world[parent + 1]));
  };
  auto routed = [](const ChartTimeline& tl, int op) {
    for (std::size_t i = 0; i < tl.script.commands.size(); ++i)
      if (tl.script.commands[i].op == op && tl.routed.at(i))
        return true;
    return false;
  };
  constexpr float rad = std::numbers::pi_v<float> / 180;
  // PV008 在 27.03 秒触发 LOOK_CAMERA(0,1,7000,300,500)，35.08799 秒起
  // 在 3 秒内释放目线。底层 LOOK_ANIM 偏航为零。
  sample(8, [&](MotionPlayer& actor, const ChartTimeline& tl) {
    Check(routed(tl, 23), "LOOK_CAMERA missing from routed DSC controls");
    auto& song = *rom.Find(8);
    ChartTimeline altered = tl;
    std::erase_if(altered.faces,
                  [](const FaceCue& c) { return c.command == 23; });
    MotionPlayer authored(rom, song, altered, 0, song.cast.at(0));
    altered = tl;
    for (auto& c : altered.faces)
      if (c.command == 23)
        c.secondary = 1000;
    MotionPlayer full(rom, song, altered, 0, song.cast.at(0));
    Check(actor.Sample(34.03), "PV008 camera follow");
    auto held = actor.world;
    Near(eye(actor, 20).y, 6.5f * rad * .5f, 2e-5f, "PV008 left eye limit");
    Near(eye(actor, 24).y, 4.6f * rad * .5f, 2e-5f, "PV008 right eye limit");
    Check(full.Sample(34.03) && authored.Sample(34.03), "PV008 reference gaze");
    Check(std::abs(eye(authored, 20).x) > .01f,
          "PV008 missing authored eye pitch");
    auto half = EyeReference(rig::Identity(), Rotation(eye(full, 20)), .5f);
    Near(rig::Length(eye(actor, 20) - Angles(half)), 0, 2e-6f,
         "PV008 p4 scales from neutral");
    Check(actor.Sample(38.09), "PV008 release");
    Near(eye(actor, 20).y, 0, 1e-5f, "PV008 gaze leaked after release");
    Check(actor.Sample(30.53), "PV008 ramp midpoint");
    Near(eye(actor, 20).y, 6.5f * rad * .5f * 211 / 421, 2e-5f,
         "PV008 gaze ramp midpoint");
    Check(actor.Sample(28.78), "PV008 ramp quarter");
    Near(std::abs(eye(actor, 20).y), 6.5f * rad * .5f * 106 / 421, 2e-5f,
         "PV008 gaze ramp quarter");
    Check(actor.Sample(34.03) && actor.world == held,
          "PV008 gaze changed after seek");
    // A further ON cue changes p4 directly, even with a nonzero duration.
    // 开启但强度为零时取中性视线，关闭时恢复原始 MOT。
    altered = tl;
    std::erase_if(altered.faces, [](const FaceCue& c) { return c.time >= 34; });
    altered.faces.push_back({34, 0, 23, 1, 2000, 300, 0});
    altered.faces.push_back({34.2, 0, 23, 0, 0, 300, 500});
    MotionPlayer changed(rom, song, altered, 0, song.cast.at(0));
    Check(changed.Sample(34.03), "PV008 zero strength cue");
    Near(rig::Length(eye(changed, 20)), 0, 1e-6f,
         "Repeated ON restarted the transition");
    Check(changed.Sample(34.2) && authored.Sample(34.2),
          "PV008 immediate release");
    Near(rig::Length(eye(changed, 20) - eye(authored, 20)), 0, 1e-6f,
         "Immediate OFF left stale gaze");
  });
  // EDIT_EYE 1 与 0 共用中性姿态槽，仅 1 跟随镜头。
  sample(413, [&](MotionPlayer& actor, const ChartTimeline& tl) {
    Check(actor.Sample(2), "PV413 first shot");
    Near(eye(actor, 20).y, 6.5f * rad, 1e-5f, "PV413 outward yaw");
    Near(eye(actor, 21).y, -3.25f * rad, 1e-5f,
         "PV413 highlight counter-rotation");
    Check(actor.Sample(4), "PV413 next shot");
    Near(eye(actor, 20).y, -4.6f * rad, 1e-5f, "PV413 inward yaw");
    // MM 原版帧 19864 的观测时刻跨过 MOVE_CAMERA。左眼已到内转限角，
    // 右眼还受到双眼会聚距离限制。两眼的俯仰都采用旧曲角色限角。
    Check(rom.Find(413)->old_pv, "PV413 missing old gaze flag");
    EditCameraClock clock;
    constexpr double seconds = 4.274954795837402;
    for (double time :
         {4.076190948486328, 4.093674182891846, 4.123194217681885,
          4.139162063598633, 4.1583452224731445, 4.1752238273620605,
          4.1960129737854, 4.2150139808654785, seconds})
      clock.Advance(tl, time);
    auto camera = tl.CameraAt(seconds, &clock);
    Check(camera && actor.Sample(seconds), "PV413 direct gaze");
    const auto direct = actor.world;
    const auto direct_yaw = eye(actor, 20).y;
    Check(actor.Sample(seconds, 1.f, &clock), "PV413 continuous gaze");
    Check(std::abs(eye(actor, 20).y - direct_yaw) > .0005f,
          "PV413 fixture did not distinguish the two camera clocks");
    Near(eye(actor, 20).y, -4.6f * rad, 1e-5f, "PV413 MM left gaze");
    Near(eye(actor, 24).y, .02517377f, 1e-5f, "PV413 MM right convergence");
    for (int j : {20, 24})
      Near(eye(actor, j).x, -2.5f * rad, 1e-5f, "PV413 old pitch limit");
    // 换到下一拍后回看原时刻，不能借用新机位或遗留刚才的时钟指针。
    clock.Advance(tl, seconds + 1. / 60);
    Check(actor.Sample(seconds, 0.f, &clock) && actor.world == direct &&
              actor.Sample(seconds) && actor.world == direct,
          "PV413 edit camera leaked into a historical pose");
    // MM 原版帧 20394 中偏航区间退化到同一值。此时仍须求俯仰。
    for (double time :
         {14.280874252319336, 14.30483341217041, 14.324859619140625,
          14.341028213500977, 14.36585521697998, 14.382474899291992,
          14.406563758850098, 14.458709716796875})
      clock.Advance(tl, time);
    Check(actor.Sample(14.458709716796875, 1.f, &clock), "PV413 close-up");
    Near(eye(actor, 20).y, -4.6f * rad, 1e-5f, "PV413 near inward limit");
    Near(eye(actor, 24).y, -6.5f * rad, 1e-5f, "PV413 near outward limit");
    for (int j : {20, 24})
      Near(eye(actor, j).x, -2.5f * rad, 1e-5f, "PV413 near pitch");
    Check(actor.Sample(20.05), "PV413 neutral preset");
    Near(eye(actor, 20).x, 0, 1e-5f, "PV413 stale pitch");
    Near(eye(actor, 24).y, 0, 1e-5f, "PV413 stale yaw");
  });
  // 读取其他曲目的 CLEARANCE、OFF，确保同曲的谱面覆盖不会丢失开关。
  for (auto [id, mode] : {std::pair{425, EyeAdjustment::kClearance},
                          std::pair{208, EyeAdjustment::kOff}}) {
    auto song = rom.Find(id);
    Check(song && song->Choose() &&
              song->ForChart(*song->Choose()).eye_adjustment == mode,
          "Missing gaze mode PV" + std::to_string(id));
  }
  // RIN 的普通镜头共用 -3.5° 上限，俯仰倍率为 5.5/3.8。近景按 2m 处会聚。
  sample(436, [&](MotionPlayer& actor, const ChartTimeline& tl) {
    Check(!rom.Find(436)->old_pv && tl.CameraAt(28) && actor.Sample(28),
          "PV436 camera target");
    constexpr float pitch = -3.5f * rad * 5.5f / 3.8f;
    // 2708 没有 0x48。505E71 的默认支点锁定 XZ，4DDC20 把根点修正写入
    // A+2258，4F3C9D → 452344 取该矩阵。直接用原始站位反解，不读 actor.model。
    constexpr float scale = .96f;
    const auto place = tl.MotionPlacement(0, 28).value();
    const auto c = tl.CameraAt(28)->eye;
    const auto root = rig::Pos(actor.world[0]);
    const auto local = rig::TransformVector(
        rig::RotY(-place.yaw), {c.x - place.x, c.y - place.y, c.z - place.z});
    const auto camera = (local - Vec{root.x, 0, root.z} * (1 - scale)) / scale;
    // 45331A 延长双眼中点到相机的射线。453491…4534EF 扣除左右眼的水平偏移。
    const auto center =
        (rig::Pos(actor.world[20]) + rig::Pos(actor.world[24])) * .5f;
    Check(rig::Length(camera - center) < 2.f, "PV436 not a close-up");
    const auto focus = center + rig::Unit(camera - center) * 2.f;
    for (int j : {20, 24}) {
      const auto point =
          rig::TransformPoint(rig::Inverse(actor.world[j]), focus);
      const float offset = j == 20 ? .0335f : -.0335f;
      Near(eye(actor, j).y, std::atan2(point.x - offset, point.z), 1e-5f,
           j == 20 ? "PV436 left convergence" : "PV436 right convergence");
      Near(eye(actor, j).x, pitch, 1e-5f, "PV436 upper pitch limit");
    }
    Check(actor.Sample(29.5), "PV436 directional preset");
    Near(eye(actor, 20).y, 0, 1e-5f, "PV436 off-axis gaze after preset change");
    // 69.23334 秒切到新编辑镜头。LOOK_CAMERA 的 p4=700，切点立即接管目线。
    Check(actor.Sample(69.23334 - 1. / 60) && eye(actor, 20).y < -.05f,
          "PV436 pre-cut gaze");
    Check(actor.Sample(69.23334), "PV436 camera cut");
    auto target = rig::Mul(rig::RotY(6.5f * rad), rig::RotX(pitch));
    auto expected = Angles(EyeReference(rig::Identity(), target, .7f));
    Near(rig::Length(eye(actor, 20) - expected), 0, 3e-6f,
         "PV436 stale gaze at camera cut");
  });
  // 以下峰值用于验证曲目级 MT 流可复现，原版使用跨系统共享的进程级随机源。
  sample(215, [&](MotionPlayer& actor, const ChartTimeline& tl) {
    Check(routed(tl, 56), "AUTO_BLINK missing from routed DSC controls");
    Check(actor.Sample(315 / 60.), "PV215 automatic blink");
    auto peak = actor.world;
    auto& song = *rom.Find(215);
    LidCheck lids(rom, song, tl);
    lids.Expect(actor, 315 / 60., 1, 1, "PV215 blink peak");
    for (int f = 0; f <= 319; ++f) {
      Check(actor.Sample(f / 60.), "PV215 automatic blink playback");
      if (f == 315)
        Check(actor.world == peak, "PV215 continuous and seek disagree");
      // 首拍从四分之一开始，第三个增量后达到完整闭眼，下一拍反向。
      const float weight = std::max(0.f, 1.f - std::abs(f - 315) * .25f);
      lids.Expect(actor, f / 60., weight, weight, "PV215 blink duration");
    }
    Check(actor.Sample(315 / 60.) && actor.world == peak,
          "PV215 automatic blink after rewind");

    auto check_open = [&](const ChartTimeline& changed, const char* what) {
      MotionPlayer other(rom, song, changed, 0, song.cast.at(0));
      Check(other.Sample(315 / 60.), what);
      LidCheck(rom, song, changed).Expect(other, 315 / 60., 0, 0, what);
    };
    // 509AA0 在 A+6FA 位 1 清零时默认允许眨眼。PV008 HARD 原版实播未派发
    // 56 或 75 也有六次自动眨眼。这里保持同一随机序列核对显式开启与缺省状态。
    auto defaults = tl;
    std::erase_if(defaults.faces,
                  [](const FaceCue& c) { return c.command == 56; });
    MotionPlayer automatic(rom, song, defaults, 0, song.cast.at(0));
    Check(automatic.Sample(315 / 60.) && automatic.world == peak,
          "PV215 default AUTO_BLINK must match explicit enable");
    auto disabled = tl;
    disabled.faces.push_back({4, 0, 56, 0, 0, 1000, 0});
    check_open(disabled, "PV215 disabled AUTO_BLINK");
    // 作者指令从实际派发帧开始覆盖自动闭眼，不能提前抹掉前一拍。
    auto interrupted = tl;
    interrupted.faces.push_back({315 / 60., 0, 18, 2, 100, 1000, 0});
    MotionPlayer manual(rom, song, interrupted, 0, song.cast.at(0));
    Check(manual.Sample(314 / 60.), "PV215 prior automatic blink");
    lids.Expect(manual, 314 / 60., .75f, .75f, "PV215 premature interruption");
    check_open(interrupted,
               "PV215 automatic blink overlapped a scripted lid cue");
  });
  sample(414, [&](MotionPlayer& actor, const ChartTimeline& tl) {
    LidCheck lids(rom, *rom.Find(414), tl);
    Check(actor.Sample(1119 / 60.), "PV414 automatic blink");
    lids.Expect(actor, 1119 / 60., 1, 1, "PV414 EDIT_EYELID blink");
    Check(actor.Sample(5), "PV414 closed expression");
    lids.Expect(actor, 5, 1, 1, "PV414 closed expression");
  });
  sample(12, [&](MotionPlayer& actor, const ChartTimeline& tl) {
    LidCheck lids(rom, *rom.Find(12), tl);
    Check(actor.Sample(10.7), "PV012 old wink");
    lids.Expect(actor, 10.7, 1, 0, "PV012 left wink");
    Check(actor.Sample(10.5), "PV012 before wink");
    lids.Expect(actor, 10.5, 0, 0, "PV012 rewind");
  });
  sample(439, [&](MotionPlayer& actor, const ChartTimeline& tl) {
    Check(actor.Sample(181.25), "PV439 right wink");
    LidCheck(rom, *rom.Find(439), tl)
        .Expect(actor, 181.25, 0, 1, "PV439 right wink");
  });
  std::cout
      << "ROM face checks passed (PV008/012/039/215/238/413/414/436/439/442)\n";
}

// 抽查或遍历全部默认阵容，验证绑定点、可见姿态、矩阵有限性以及随机跳转的可重复性。
void Play(const Rom& rom, bool full) {
  int actors = 0, samples = 0;
  for (const auto& song : rom.songs) {
    if (!full && song.id != 43 && song.id != 832 && song.id != 243 &&
        song.id != 600)
      continue;
    if (song.MusicOnly() || !song.Choose())
      continue;
    auto timeline = ChartTimeline::Load(song.Choose()->path);
    for (auto& [slot, character] : song.cast) {
      if (!song.parts.contains(slot))
        continue;
      MotionPlayer actor(rom, song, timeline, slot, character);
      Check(actor.Find("unknown") == -1 && actor.Find("J_KAO_WJ") == 13 &&
                actor.Name(13) == "j_kao_wj",
            "Bone name lookup");
      if (character == "MIK") {
        auto anchor = [&](int node, Vec target) {
          Near(rig::Length(rig::Pos(actor.rest[node]) - target), 0, 1e-5f,
               "Bind anchor");
        };
        anchor(13, {0, 1.389f, -.04f});
        anchor(110, {.472016f, 1.08776f, -.05944f});
        anchor(177, {0, 1.055f, 0});
      }
      int frames = 0;
      for (double t = 0; t < timeline.end_time; t += 1.2845) {
        if (!actor.Sample(t))
          continue;
        Check(!actor.layers.empty(), "Missing motion layer");
        for (auto& matrix : actor.world)
          for (float v : matrix)
            if (!std::isfinite(v))
              throw std::runtime_error("Nonfinite matrix in PV" +
                                       std::to_string(song.id));
        for (float v : actor.model)
          Check(std::isfinite(v), "Nonfinite placement");
        if (!frames) {
          auto pose = actor.world;
          auto model = actor.model;
          actor.Sample(t + 2);
          Check(actor.Sample(t) && actor.world == pose && actor.model == model,
                "Seek drift");
        }
        ++frames;
      }
      Check(frames > 0, "No sampled frames for PV" + std::to_string(song.id) +
                            " " + character);
      samples += frames;
      ++actors;
    }
  }
  std::cout << actors << " actors, " << samples << " sampled poses\n";
  Check(actors > 0 && samples > 0, "No visible actors");
}
}  // namespace

// 无参只运行合成测试。可按顺序附加 ROM 根目录、逆向骨架目录与 --all 全库检查。
int main(int argc, char** argv) {
  try {
    Synthetic();
    EyeProfiles();
    if (argc >= 2) {
      auto rom = Rom::Open(argv[1]);
      bool full = false;
      for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--all")
          full = true;
        else
          Compare(rom, argv[i]);
      }
      PhysicsClip(rom);
      OuterPlacement(rom);
      ArmReach(rom);
      MotionDispatch(rom);
      BodyMotionClock(rom);
      TransitionWrists(rom, full);
      if (full)
        ArmSweep(rom);
      Partial(rom);
      MouthTransitions(rom);
      InterruptedFaces(rom);
      AuthoredLids(rom);
      IndependentLids(rom);
      FaceMotionBindings();
      PairedFaceMotions(rom);
      LaughTiming(rom);
      ExpressionBlink(rom);
      CameraHistory(rom);
      FaceTracks(rom);
      Play(rom, full);
    }
    std::cout << "motion tests passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
