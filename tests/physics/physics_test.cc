#include "physics/physics.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "actors/assets.h"
#include "actors/model.h"
#include "animation/motion.h"
#include "debug/rig_debug.h"
#include "physics/hair_constraints.h"
#include "physics/hair_stage.h"
#include "physics/osage_rotation.h"
#include "physics/physics_collision.h"
#include "physics/physics_skin.h"
#include "physics/solver_common.h"
#include "physics/wind.h"
#include "resources/archive.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva::rig;
using physics_detail::Collider;
namespace fs = std::filesystem;

void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 对象表与地面独立。缺一个地面键也不能提交半套参数或丢掉碰撞体。
void StageParameters() {
  using namespace anydiva::rig::solver;
  Parameters p;
  p.data = {{"ring.rect.x", "-2"},     {"ring.rect.y", "-3"},
            {"ring.rect.width", "4"},  {"ring.rect.height", "6"},
            {"ring.ring_height", "0"}, {"ring.out_height", "-1000"}};
  const auto ring = p.data;
  p.data.insert({{"object.length", "4"}, {"object.0.type", "1"},
                 {"object.0.radius", "0"}, {"object.1.type", "1"},
                 {"object.1.bone.0.name", "root"}, {"object.1.radius", ".25"},
                 {"object.2.type", "2"}, {"object.3.type", "1"},
                 {"object.3.radius", ".5"}});
  for (const auto& [key, value] : ring) {
    p.data.erase(key);
    Stage stage;
    stage.Parse(p);
    Check(!stage.has_ring && stage.x == 0 && stage.width == 0 &&
              stage.inside == -1000 && stage.outside == -1000,
          "Partial ring used: " + key);
    Check(stage.solids.size() == 1 && stage.solids.front().radius == 0 &&
              stage.attached.bodies.size() == 1,
          "Stage object lost or parsed beyond a missing radius");
    p.data[key] = value;
  }
  Stage stage;
  stage.Parse(p);
  Check(stage.has_ring && stage.Floor({}, 0) == 0 &&
            stage.Floor({3, 0, 0}, 0) == -1000,
        "Complete ring with zero height rejected");
}

// 一个沿 X 轴的 10 cm 发节。先测球与胶囊，再用角色碰撞体挡住最短退出路径，
// 此时必须沿两接触面的交线退出，单独推出任何一边都会穿入另一侧。
void RoundStageContact() {
  using namespace anydiva::rig::solver;
  const Mat base = Identity();
  Node node{};
  node.radius = .005f;
  node.limits = kFreeHinge;
  Scratch start{};
  start.world = base;
  start.span = .1f;
  Chain chain{};
  chain.head = true;
  chain.nodes.push_back(node);
  const auto end = [](const Scratch& s) {
    return Pos(Shifted(s.world, s.span));
  };
  for (int type : {1, 2}) {
    Stage stage;
    stage.solids.emplace_back(type, Vec{.1f, .018f, type == 1 ? 0.f : -.1f},
                              Vec{.1f, .018f, .1f}, .020f, 1.f, false);
    Scratch link = start;
    Settings cfg{};
    Check(OverlapsRoundStage(&stage, chain, std::span(&link, 1)),
          "Missed stage contact");
    Check(FitRoundStage(stage, base, cfg, node, link) && link.hit &&
              std::abs(Length(end(link)) - link.span) < .000001f &&
              std::abs(end(link).y + .007f) < .00001f &&
              !OverlapsRoundStage(&stage, chain, std::span(&link, 1)),
          "Static sphere or capsule changed span or remained in contact");
    if (type != 1)
      continue;
    cfg.shapes.emplace_back(1, Vec{.1f, -.028f, 0}, Vec{}, .020f);
    Check(Length(DeepestContact(cfg, end(link), node.radius)) > .003f,
          "Test geometry did not block the shortest exit");
    link = start;
    Check(FitRoundStage(stage, base, cfg, node, link) &&
              std::abs(Length(end(link)) - link.span) < .000001f &&
              Length(DeepestContact(cfg, end(link), node.radius)) < .00001f &&
              std::abs(Length(end(link) - stage.solids.front().a) - .025f) <
                  .00001f,
          "Combined stage and body contact did not preserve both clearances");
  }
  // 父端在大球中心，任何满足段长的解都在内部。拒绝时不得写入方向或命中标记。
  Stage blocked;
  blocked.solids.emplace_back(1, Vec{}, Vec{}, .2f);
  Scratch link = start;
  Check(!FitRoundStage(blocked, base, Settings{}, node, link) && !link.hit &&
            link.world == base,
        "Infeasible sphere contact changed the strand");
}

// 静态盒的 B 是尺寸。定长后再求台面接触，必须保留原节长和受保护方向。
void HairBox() {
  using namespace anydiva::rig::solver;
  Stage stage;
  stage.solids.emplace_back(5, Vec{-1, -1, -1}, Vec{2, 1, 2}, .1f, 1.f, false);
  Settings cfg{};
  Node node{};
  node.radius = .012f;
  node.limits = kFreeHinge;
  Mat base = Translate({0, .035f, 0});
  Scratch link{};
  link.span = .06f;
  link.world = Mul(base, RotZ(-.72f));
  const auto old = link;
  Check(FitTailBox(stage, base, cfg, node, Axis(old.world), link),
        "Missing stage box contact");
  const Vec end = Pos(Shifted(link.world, link.span));
  Check(link.hit && std::abs(end.y - node.radius) < .00001f &&
            std::abs(Length(end - Pos(base)) - old.span) < .00001f,
        "Invalid stage contact or span");

  // 薄盒中点以下，最近的下表面离父点超过一节。应该从父点所在的上表面退出。
  Stage thin;
  thin.solids.emplace_back(5, Vec{-1, -.08f, -1}, Vec{2, .08f, 2}, .1f, 1.f,
                           false);
  link = old;
  link.world = Mul(base, RotZ(-1.17f));
  link.span = .09f;
  Check(Pos(Shifted(link.world, link.span)).y < -.04f &&
            FitTailBox(thin, base, cfg, node, Axis(link.world), link) &&
            std::abs(Pos(Shifted(link.world, link.span)).y - node.radius) <
                .00001f,
        "Unreachable nearest box face blocked the feasible one");

  // 整个可达球都在盒内。不能提交不可行的方向或修改接触标志。
  base = Translate({0, -.5f, 0});
  link = old;
  link.world = base;
  Check(!FitTailBox(stage, base, cfg, node, Axis(base), link) && !link.hit &&
            link.world == base,
        "Impossible stage contact changed the strand");
}

// 47FFAB 只用本节点的约束后位移反馈，另一节点发生强接触不应覆盖它。
void HairImpulse() {
  const auto rebound = OsageVelocity({-.19f, 0, 0}, {}, 1.f, 1.f);
  const auto projected = OsageVelocity({.4f, 0, 0}, {}, 1.f, .75f);
  Check(std::abs(rebound.limited.x + .19f) < 1.e-6f &&
            std::abs(projected.limited.x - .2f) < 1.e-6f,
        "Expected independent constrained velocity feedback");
}

void Finite(const PhysicsPose& pose) {
  for (const auto& [name, m] : pose) {
    for (float v : m)
      Check(std::isfinite(v) && std::abs(v) < 1000,
            "Invalid matrix on " + name);
    Check(std::abs(m[15] - 1) < .001f,
          "Invalid homogeneous coordinate on " + name);
  }
}

void Shapes() {
  Vec p{.1f, 0, 0};
  Check(Collider(1, {}, {}, .2f).Push(p, .1f) && std::abs(p.x - .3f) < 1.e-5f,
        "Sphere");
  p = {.1f, .5f, 0};
  Check(Collider(2, {}, {0, 1, 0}, .2f).Push(p, .1f) &&
            std::abs(p.x - .3f) < 1.e-5f,
        "Capsule");
  p = {.1f, -.5f, 0};
  Check(Collider(3, {}, {0, 1, 0}, 0).Push(p, .1f) &&
            std::abs(p.y - .1f) < 1.e-5f,
        "Plane");
  p = {.1f, .5f, 0};
  Check(Collider(4, {}, {0, 1, 0}, .2f).Push(p, .1f) &&
            std::abs(p.x - .3f) < 1.e-5f,
        "Ellipsoid");
  p = {.1f, .5f, .5f};
  Check(Collider(5, {}, {1, 1, 1}, 0).Push(p, .1f) &&
            std::abs(p.x + .1f) < 1.e-5f,
        "Box");
  // A large timestep can put a particle exactly at a sphere center. It must
  // leave the collider through a deterministic normal instead of sticking.
  p = {0, 0, 0};
  Check(Collider(1, {}, {}, .2f).Push(p, .1f) && std::abs(p.x - .3f) < 1.e-5f,
        "Sphere center");
  // Plane normals from stage_param are not guaranteed to be normalized.
  p = {0, -.5f, 0};
  Check(Collider(3, {}, {0, 2, 0}, 0).Push(p, .1f) &&
            std::abs(p.y - .1f) < 1.e-5f,
        "Non-unit plane");
  Vec a{-.5f, .1f, 0}, b{.5f, .1f, 0};
  Check(Collider(1, {}, {}, .2f).Segment(a, b, .1f) &&
            std::abs(a.y - .3f) < 1.e-5f && a.y == b.y,
        "Span crossed a body");
}

// 无 ROM 的两节水平链。默认挂在头部，指定 l/r 时生成两件骨名互不冲突的袖口。
std::vector<std::uint8_t> Fixture(char sleeve = 0) {
  std::vector<std::uint8_t> raw(600);
  auto u = [&](int p, std::uint32_t value) {
    std::memcpy(raw.data() + p, &value, 4);
  };
  auto f = [&](int p, float value) {
    u(p, std::bit_cast<std::uint32_t>(value));
  };
  auto str = [&](int p, std::string_view s) {
    std::memcpy(raw.data() + p, s.data(), s.size());
  };
  auto matrix = [&](int p, Mat m) {
    for (int i = 0; i < 16; ++i)
      f(p + i * 4, m[(i % 4) * 4 + i / 4]);
  };
  u(0, 0x05062500);
  u(4, 1);
  u(12, 40);
  u(16, 44);
  u(20, 48);
  u(40, 52);
  u(44, 96);
  u(48, 500);
  const std::string suffix = sleeve ? std::string("_") + sleeve : "";
  str(500, sleeve ? "test_outer" + suffix : "test_atam_object");
  u(100, 144);
  u(104, 272);
  u(108, 280);
  u(112, 2);
  matrix(144, Translate({0, -1, 0}));
  matrix(208, Translate({-.2f, -1, 0}));
  u(272, 524);
  u(276, 532);
  str(524, "root" + suffix);
  str(532, "tip" + suffix);
  u(284, 2);
  u(292, 320);
  u(300, 344);
  u(304, 4);
  u(308, 360);
  u(320, 32768);
  f(324, .2f);
  u(332, 32769);
  f(336, .2f);
  u(344, 540);
  u(348, 384);
  str(540, "OSG");
  u(360, 524);
  u(364, 532);
  u(368, 548);
  u(372, 560);
  str(548, "chain");
  str(560, "strand");
  u(384, 572);
  str(572, sleeve ? "j_wrist" + suffix : "j_kao_wj");
  f(392, 1.f);
  u(428, 2);
  u(432, 32770);
  u(436, 32771);
  return raw;
}

std::string RawModel(const anydiva::Rom& rom, Physics& sim,
                     const std::string& set) {
  auto bytes = anydiva::ArchiveRead(rom.Local("objset/" + set + ".farc"),
                                    set + "_obj.bin");
  physics_detail::SkinReader member({"", bytes, 0});
  std::vector<SkinSource> sources;
  for (unsigned i = 0; i < member.U32(4); ++i)
    sources.push_back({member.Name(member.U32(20) + 4 * i), bytes, i});
  sim.Load(rom, sources);
  return sources.front().name;
}

bool Animate(double t, PhysicsFrame& frame) {
  float u = float(t);
  frame.skin["j_kao_wj"] =
      Mul(Translate({.04f * std::sin(u * 4), .02f * std::cos(u), 0}),
          RotY(.2f * std::sin(u * 3)));
  frame.model = Translate({t >= 2.7 ? 5.f : 0.f, 0, 0});
  frame.wind = {.01f, 0, .05f * std::sin(u * 2)};
  return t < 1.5 || t >= 1.75;
}

PhysicsPose PoseAt(Physics& sim, double seconds) {
  PhysicsFrame frame;
  Animate(seconds, frame);
  sim.Sample(seconds, frame.skin, frame.model, frame.wind, Animate,
             &frame.joints);
  Finite(frame.skin);
  return frame.skin;
}

// Rigid carrier motion is measured at the animation root. Pelvis sway must
// not drag an unrelated head strand, even during sustained fast travel.
void StrandTransport(Physics& sim) {
  auto ride = [&](bool sway) {
    sim.Reset();
    PhysicsPose pose;
    for (int tick = 0; tick <= 30; ++tick) {
      PhysicsPose joints;
      joints["n_hara_cp"] = Translate({0, 1, 0});
      joints["kl_kosi_etc_wj"] =
          Translate({0, 1, sway ? .055f * std::sin(tick * .5f) : 0.f});
      joints["j_kao_wj"] = Identity();
      pose.clear();
      sim.Sample(tick / 60., pose, Translate({.14f * tick, 0, 0}),
                 {0, 0, .025f}, {}, &joints);
    }
    return TransformPoint(pose.at("tip"), {.2f, 1, 0});
  };
  float drift = Length(ride(true) - ride(false));
  // Both heads have identical live joint poses. A different bind-space head
  // height must not affect the discontinuity test or erase swing velocity.
  auto tilt = [&](float bind_y) {
    sim.Reset();
    PhysicsPose pose;
    for (int tick = 0; tick <= 2; ++tick) {
      PhysicsPose joints;
      auto head = RotZ(tick == 2 ? .5f : 0.f);
      joints["j_kao_wj"] = head;
      pose.clear();
      pose["j_kao_wj"] = Mul(head, Translate({0, -bind_y, .04f}));
      sim.Sample(tick / 60., pose, Identity(), {}, {}, &joints);
    }
    return TransformPoint(pose.at("tip"), {.2f, 1, 0});
  };
  float pivot_error = Length(tilt(1.389f) - tilt(1.f));
  std::cout << "OSG carrier drift " << drift << " m, bind-dependent tilt "
            << pivot_error << " m\n";
  Check(drift < .00001f, "Pelvis sway leaked into strand transport");
  Check(pivot_error < .00001f, "Head bind offset caused a spurious cut");
  sim.Reset();
}

// 在有横向速度时只换左腕的世界坐标。偏航不改变重力，因而从换位开始，左袖端点
// 必须是对照组的刚体变换。前半帧仍读旧挂点，右腕的小幅位移和连续舞蹈不应被抵消。
void GarmentTransport() {
  anydiva::Rom rom;
  anydiva::Song song;
  auto left = Fixture('l'), right = Fixture('r');
  Physics sim;
  sim.Load(rom,
           {{"test_outer_l", left, 0, 10}, {"test_outer_r", right, 0, 10}});
  const Mat delta = Mul(Translate({.32f, 0, -.12f}), RotY(1.35f));
  constexpr double cut = 4. / 60.;
  auto run = [&](bool jump, double blend, bool with_layer = false) {
    anydiva::ChartTimeline timeline;
    // 每组均切场、切镜并启用普通跟随，负值组刻意不发动作指令。
    // 恢复时若再次叠加普通跟随或单凭切镜就恢复，左右对照将不再重合。
    timeline.fields = {{cut, 2}};
    timeline.cameras = {{cut, 1, 0, 0}};
    timeline.osage_follow = {{cut, 0, 0, .35f}};
    timeline.motions = {{0., 0, 1, 1.f}};
    if (blend >= 0)
      timeline.motions.push_back({cut, 0, 1, 1.f, 4.f, 0, 0, blend, 0});
    sim.LoadStage(rom, song, timeline);
    auto animate_sleeves = [&](double t, PhysicsFrame& f) {
      if (with_layer) {
        const auto& cue =
            t < cut ? timeline.motions.front() : timeline.motions.back();
        f.layers.push_back({.name = "SLEEVE",
                            .frame = cue.FrameAt(t, 16),
                            .frames = 16,
                            .motion_id = cue.index,
                            .skin_frame = cue.SkinFrame()});
      }
      f.joints["j_wrist_l"] = jump && t >= cut ? delta : Identity();
      f.joints["j_wrist_r"] = Translate({0, 0, t >= cut ? .012f : 0.f});
      f.wind = t > 0 && t < cut ? Vec{0, 0, .4f} : Vec{};
      return true;
    };
    auto sample = [&](double tick) {
      PhysicsFrame frame;
      animate_sleeves(tick / 60., frame);
      sim.Sample(tick / 60., frame.skin, frame.model, frame.wind,
                 animate_sleeves, &frame.joints, frame.layers);
      return frame.skin;
    };
    std::vector<PhysicsPose> poses;
    for (double tick : {3.5, 4., 5., 8.})
      poses.push_back(sample(tick));
    Check(poses.back() == sample(8.) && poses[1] == sample(4.),
          "Sleeve pause or rewind drift");
    sim.Reset();
    Check(poses.back() == sample(8.), "Sleeve seek lost the motion change");
    return poses;
  };
  const auto reference = run(false, -1), moved = run(true, 0);
  const auto ordinary = run(true, -1), blended = run(true, .15);
  float peak = 0;
  for (std::size_t i = 0; i < moved.size(); ++i) {
    const Vec tip{.4f, 1, 0};
    Vec expected = TransformPoint(reference[i].at("tip_l"), tip);
    if (i)
      expected = TransformPoint(delta, expected);
    peak = std::max(
        peak, Length(TransformPoint(moved[i].at("tip_l"), tip) - expected));
    Check(moved[i].at("tip_r") == reference[i].at("tip_r"),
          "Left wrist transported the right sleeve");
  }
  std::cout << "OSG sleeve local carry error " << peak << " m\n";
  Check(peak < .00001f,
        "Sleeve retained the old anchor or injected its motion into velocity");
  Check(ordinary == blended && moved != ordinary,
        "Sleeve change ignored motion blend or missing event");

  // 即使有真实动作层，纯衣料也没有待恢复的发链。左袖在第 4 步换位时，
  // 不应把右袖第 3.5 步的插值冻结到第 3 步，之后各整步也不能串动。
  const auto layer_reference = run(false, -1, true);
  const auto layer_moved = run(true, 0, true);
  for (std::size_t i = 0; i < layer_moved.size(); ++i)
    Check(layer_moved[i].at("tip_r") == layer_reference[i].at("tip_r"),
          "Motion layer interrupted the independent right sleeve");
}

// 头部载体突然换位时，未移动挂点的袖口仍应沿自身惯性积分。这个回归
// 保护 ChainRebased 不再把全局 carrier_change.replaced 误传给所有衣料链。
void GarmentCarrierIsolation() {
  anydiva::Rom rom;
  anydiva::Song song;
  auto head = Fixture(), left = Fixture('l');
  Physics sim;
  sim.Load(rom, {{"test_atam_object", head, 0, 10},
                 {"test_outer_l", left, 0, 10}});
  PhysicsPose baseline, moved;
  PhysicsFrame first;
  first.joints["j_kao_wj"] = Identity();
  first.joints["j_wrist_l"] = Identity();
  sim.Sample(0, first.skin, first.model, {}, {}, &first.joints);
  sim.Sample(1. / 60., first.skin, first.model, {}, {}, &first.joints);
  baseline = first.skin;
  sim.Reset();
  first = {};
  first.joints["j_kao_wj"] = Identity();
  first.joints["j_wrist_l"] = Identity();
  sim.Sample(0, first.skin, first.model, {}, {}, &first.joints);
  PhysicsFrame second;
  second.joints["j_kao_wj"] = Translate({.5f, 0, 0});
  second.joints["j_wrist_l"] = Identity();
  sim.Sample(1. / 60., second.skin, second.model, {}, {}, &second.joints);
  moved = second.skin;
  const Vec tip{.2f, 1, 0};
  Check(Length2(TransformPoint(moved.at("tip_l"), tip) -
                TransformPoint(baseline.at("tip_l"), tip)) == 0,
        "Head carrier moved an unrelated sleeve");
}

// 无 ROM 的两段链用同一阵横风测第一步。0 倍保留原位，0.1 倍近似产生一成位移。
// 载入后清空外部轨道，确认槽位选择和轨道副本独立于调用方生命周期。
void StepScaleCheck() {
  anydiva::Rom rom;
  anydiva::Song song;
  Physics sim;
  auto data = Fixture();
  sim.Load(rom, {{"test_atam_object", data, 0}});
  auto first = [&](int slot) {
    anydiva::ChartTimeline tl;
    tl.osage_steps = {{1. / 60., 0, .1f}, {1. / 60., 1, 0}, {2. / 60., 0, 1}};
    sim.LoadStage(rom, song, tl, slot);
    tl.osage_steps.clear();
    PhysicsFrame frame;
    sim.Sample(0, frame.skin, frame.model, {});
    frame.skin.clear();
    frame.wind = {0, 0, 1};
    sim.Sample(1. / 60., frame.skin, frame.model, frame.wind);
    PhysicsReport report;
    sim.Inspect(frame, report);
    return report.links.at(0).b.z;
  };
  float slow = first(0), stopped = first(1), full = first(2);
  Check(full > .007f && slow > full * .09f && slow < full * .12f &&
            std::abs(stopped) < 1.e-7f,
        "OSAGE_STEP wind response or actor isolation");
}

// 无外部资源时也运行重力、风、切场搬移和回跳检查。
void Synthetic() {
  GarmentTransport();
  GarmentCarrierIsolation();
  StepScaleCheck();
  Physics sim;
  auto data = Fixture();
  anydiva::Rom rom;
  sim.Load(rom, {{"test_atam_object", data, 0}});
  Check(sim.ChainCount() == 1 && sim.NodeCount() == 2 && !sim.SheetCount(),
        "Physics model counts");
  StrandTransport(sim);
  PhysicsPose rest;
  sim.Sample(0, rest, Identity(), {});
  Vec down = TransformPoint(rest.at("tip"), {.2f, 1, 0});
  Check(down.y < .99f && std::abs(Length(down - Vec{0, 1, 0}) - .2f) < 1.e-4f,
        "Gravity or length constraints");
  sim.Reset();
  PhysicsPose wind;
  sim.Sample(0, wind, Identity(), {0, 0, .2f});
  Check(TransformPoint(wind.at("tip"), {.2f, 1, 0}).z > .01f,
        "No wind response");

  sim.Reset();
  constexpr double target = 3.125;
  auto result = PoseAt(sim, target);
  Check(result == PoseAt(sim, target), "Paused pose drift");
  Check(result != PoseAt(sim, 1.1), "Pose did not change");
  Check(result == PoseAt(sim, target), "Checkpoint rewind changed the pose");
  sim.Reset();
  for (int i = 0; i < 180; i += 2) {
    double t = i / 60.;
    if (t < 1.5 || t >= 1.75)
      PoseAt(sim, t);
  }
  Check(result == PoseAt(sim, target),
        "Display refresh changed the simulation");
  bool rejected = false;
  try {
    sim.Load(rom, {{"test_atam_object", std::span(data).first(40), 0}});
  } catch (const std::runtime_error&) {
    rejected = true;
  }
  Check(rejected && sim.NodeCount() == 2,
        "Truncated physics replaced a valid model");
}

template <class Inspect>
void ResolveCostume(const anydiva::Rom& rom, int pv, int slot,
                    const std::string& outfit, const std::string& set,
                    Inspect inspect) {
  const auto* song = rom.Find(pv);
  Check(song && song->Choose(), "Missing physics test chart");
  auto tl = anydiva::ChartTimeline::Load(song->Choose()->path);
  anydiva::MotionPlayer player(rom, *song, tl, slot, outfit.substr(0, 3));
  Physics sim;
  auto uid = RawModel(rom, sim, set);
  sim.LoadStage(rom, *song, tl, slot);
  WindTrack wind(rom, *song, tl);
  std::array<std::string, 201> names;
  std::array<Mat, 201> inverses;
  for (int i = 0; i < 201; ++i) {
    names[i] = player.Name(i);
    for (auto& c : names[i])
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    inverses[i] = Inverse(player.rest[i]);
  }
  auto history = [&](double seconds, PhysicsFrame& f) {
    if (!player.Sample(seconds))
      return false;
    f.wind = wind.Sample(tl, seconds);
    f.wind_scale = tl.WindScale(slot, seconds);
    f.layers = player.layers;
    f.model = player.model;
    for (int i = 0; i < 201; ++i) {
      f.joints[names[i]] = player.world[i];
      f.skin[names[i]] = Mul(player.world[i], inverses[i]);
    }
    return true;
  };
  inspect(sim, uid,
          [&](double t, PhysicsReport* report = nullptr,
              Mat* head_local = nullptr) {
            PhysicsFrame frame;
            Check(history(t, frame), "Missing actor at physics test time");
            sim.Sample(t, frame, history);
            Finite(frame.skin);
            if (report)
              sim.Inspect(frame, *report);
            if (head_local)
              *head_local =
                  Inverse(Mul(frame.model, frame.skin.at("j_kao_wj")));
            return frame.skin;
          });
}

// 动作内步长与等值 DSC 指令应给出相同姿态。再用不同步长覆盖，验证脚本键既可接管，
// 也不会在回跳时污染更早的姿态。实际采样经过主动作、60 Hz 求解和显示插值。
void MotionStepCheck(const anydiva::Rom& rom) {
  const auto* song = rom.Find(219);
  Check(song && song->Choose(), "Missing MOTHEAD step fixture");
  auto timeline = anydiva::ChartTimeline::Load(song->Choose()->path);
  ResolveCostume(rom, 219, 0, "MIK", "mikitm595",
                 [&](Physics& sim, const auto&, auto sample) {
                   constexpr double time = 22.196516;
                   const auto reference = sample(time);
                   sample(24.);
                   Check(reference == sample(time),
                         "Motion step changed on rewind");
                   timeline.osage_steps = {{1., 0, .3f}};
                   sim.LoadStage(rom, *song, timeline, 0);
                   Check(reference == sample(time),
                         "Motion step differs from equivalent DSC override");
                   timeline.osage_steps = {{1., 0, 1.f}};
                   sim.LoadStage(rom, *song, timeline, 0);
                   Check(reference != sample(time), "Later DSC step ignored");
                   timeline.osage_steps.clear();
                   sim.LoadStage(rom, *song, timeline, 0);
                   Check(reference == sample(time),
                         "Previous step leaked across a reload");
                 });
}

// PV732 一号位的步长在 110.63333 到 111.63333 秒间为 0.1。对比同一姿态的原始槽位、
// 未指定变速的槽位及无指令轨，确保跳转路径和演出位置不会改变步长选择。
void ChartStepCheck(const anydiva::Rom& rom) {
  const auto* song = rom.Find(732);
  Check(song && song->Choose(), "Missing PV732 physics chart");
  auto timeline = anydiva::ChartTimeline::Load(song->Choose()->path);
  ResolveCostume(
      rom, 732, 0, "MIK", "mikitm140",
      [&](Physics& sim, const auto&, auto sample) {
        auto before = sample(6637 / 60.);
        auto slow = sample(111.);
        sample(112.);
        Check(slow == sample(111.), "OSAGE_STEP rewind changed the pose");
        sim.Reset();
        Check(slow == sample(111.), "OSAGE_STEP skipped when seeking directly");
        sim.LoadStage(rom, *song, timeline, 1);
        Check(before == sample(6637 / 60.), "OSAGE_STEP affected a prior tick");
        auto normal = sample(111.);
        Check(slow != normal, "PV732 live costume ignored OSAGE_STEP");
        timeline.osage_steps.clear();
        sim.LoadStage(rom, *song, timeline, 0);
        Check(normal == sample(111.),
              "OSAGE_STEP leaked into another slot or timeline");
      });
  // 把同一位置换成带和服网格的 RIN。0.1 倍时速度并非两步间的真实位移，
  // 若插值忘记乘回倍率，半帧的竖边会比两侧整帧的平均边长明显更长。
  ResolveCostume(
      rom, 732, 0, "RIN", "rinitm026", [](Physics&, const auto&, auto sample) {
        PhysicsReport first, half, last;
        sample(111., &first);
        auto pose = sample(111. + .5 / 60., &half);
        sample(111. + 1. / 60., &last);
        Check(half.sheets.size() == 1 && !half.sheets.front().recorded &&
                  half.points.size() == 448,
              "Missing PV732 live kimono");
        int width = half.sheets.front().width;
        float error = 0;
        for (int i = width; i < int(half.points.size()); ++i) {
          auto edge = [&](const PhysicsReport& frame) {
            return Length(frame.points.at(i) - frame.points.at(i - width));
          };
          error = std::max(
              error, std::abs(edge(half) - .5f * (edge(first) + edge(last))));
        }
        Check(error < .00001f, "OSAGE_STEP caused subframe stretching");
        Check(pose == sample(111. + .5 / 60.),
              "OSAGE_STEP changed subframe cloth on rewind");
      });
}

// 使用显示时刻的实际链段，返回引用只在下一次采样前有效。
const PhysicsReport::Link& LiveLink(const PhysicsReport& report,
                                    std::string_view name, int node,
                                    bool hair = true) {
  auto strand = std::find_if(report.strands.begin(), report.strands.end(),
                             [&](const auto& s) { return s.name == name; });
  Check(strand != report.strands.end() && strand->hair == hair &&
            !strand->recorded && node >= 0 && node < strand->count,
        "Missing live OSG segment");
  return report.links.at(strand->start + node);
}

// 同一关节上的胶囊轴长固定，跨胸腹两关节的轴长会随姿态变化，用长度区间识别。
struct Capsules {
  float radius, min_span, max_span;
  int count;
};

// 报告内的碰撞体已去重。数量不符应报告缺失，避免误判为零穿入。
float CapsuleOverlap(const PhysicsReport& report, Vec tip, float radius,
                     Capsules expected) {
  float peak = 0;
  int count = 0;
  for (const auto& body : report.bodies) {
    if (body.stage || body.type != 2 || body.radius != expected.radius)
      continue;
    float span = Length(body.b - body.a);
    if (span < expected.min_span || span > expected.max_span)
      continue;
    float distance = Length(tip - Collider::Closest(body.a, body.b, tip));
    peak = std::max(peak, body.radius + radius - distance);
    ++count;
  }
  Check(count == expected.count, "Unexpected collision capsule count");
  return peak;
}

// 两个发型都使用半径 39.063 毫米、轴长 187.5 毫米的左右上臂胶囊。
float UpperArmOverlap(const PhysicsReport& report, std::string_view name,
                      int node, float radius) {
  return CapsuleOverlap(report, LiveLink(report, name, node).b, radius,
                        {.039063f, .1874f, .1876f, 2});
}

// LUK 刘海的首节同时接触胸部与上臂。常规投影曾使其卡住 14 帧，然后在一帧内翻转约 82°。
// 验证两种接触、连续方向、原始长度及从后续帧回跳时的确定性。
void TrappedHairCheck(auto& sample) {
  PhysicsReport report;
  PhysicsPose trapped;
  Vec previous{};
  float peak = 0;
  for (int tick = 1192; tick <= 1207; ++tick) {
    auto pose = sample(tick / 60., &report);
    if (tick == 1198)
      trapped = pose;
    const auto& link = LiveLink(report, "c_fhair_osg", 0);
    Vec direction = Unit(link.b - link.a);
    float span = Length(link.b - link.a);
    Check(span >= .04499f && span <= .04951f, "Trapped strand changed length");
    if (tick > 1192)
      Check(Dot(previous, direction) > .84f, "Trapped strand turned abruptly");
    previous = direction;
    peak = std::max(
        {peak, UpperArmOverlap(report, "c_fhair_osg", 0, .010f),
         CapsuleOverlap(report, link.b, .010f, {.078125f, .0624f, .0626f, 1})});
  }
  std::cout << "PV 208  peak fringe overlap " << peak << " m\n";
  Check(peak < .001f, "Fringe trapped between upper arm and chest");
  Check(trapped == sample(1198 / 60.),
        "Fringe changed when seeking back to a contact");

  // 三面挤压时独立旋转末节会把其子链甩向身体另一侧。允许短暂浅穿入，禁止牵连翻折。
  for (int tick = 2339; tick <= 2358; ++tick) {
    sample(tick / 60., &report);
    const auto& parent = LiveLink(report, "c_level_02_center_02_osg", 2);
    const auto& tip = LiveLink(report, "c_level_02_center_02_osg", 3);
    Vec direction = Unit(tip.b - tip.a);
    Check(Dot(parent.b - parent.a, direction) > 0,
          "Trapped hair folded through its parent");
    if (tick > 2339)
      Check(Dot(previous, direction) > .84f, "Trapped hair branch flipped");
    previous = direction;
  }
}

// RIN 右鬓角与头部胶囊同挂。额外的定长投影一旦反复写回速度，近景中发梢会跨过眼睛。
// 在头部绑定空间与原固定步方向比较，同时验证暂停、回跳和独立重采样。
void PinnedStrandCheck(const anydiva::Rom& rom) {
  ResolveCostume(
      rom, 85, 0, "RIN", "rinitm509",
      [](Physics& sim, const auto&, auto sample) {
        auto tip = [&](double time) {
          PhysicsReport report;
          Mat local;
          sample(time, &report, &local);
          const auto& link = LiveLink(report, "c_hair_r_04_osg", 0);
          return TransformPoint(local, link.b);
        };
        Vec close = tip(55.);
        Vec paused = tip(55.);
        Vec later = tip(92.);
        Vec rewind = tip(55.);
        sim.Reset();
        auto first = tip(21.);
        auto half = tip(55. - .5 / 60.);
        Vec jumped = tip(55.);
        // 基准保留 ROM 的碰撞和关节约束，关闭限长后的额外投影。单位米。
        float drift =
            std::max({Length(first - Vec{-.054781f, 1.37695f, .047082f}),
                      Length(close - Vec{-.075952f, 1.35466f, .008947f}),
                      Length(later - Vec{-.075926f, 1.35542f, .009924f})});
        std::cout << "PV 85  pinned hair peak drift " << drift << " m\n";
        Check(drift < .005f, "Pinned hair curled across the face");
        Check(std::max({Length(paused - close), Length(rewind - close),
                        Length(jumped - close)}) < .00001f,
              "Pinned hair changed while paused or seeking");
        Check(Length(half - close) < .02f,
              "Pinned hair jumped across a display half-step");
      });
}

// 以实机 ROM 的短发、长马尾和子链分别验证接触、切场与回跳。
void HairCheck(const anydiva::Rom& rom) {
  PinnedStrandCheck(rom);
  ResolveCostume(
      rom, 45, 0, "MIK", "mikitm500",
      [](Physics& sim, const auto&, auto sample) {
        Check(sim.ChainCount() == 19 && sim.NodeCount() == 115,
              "Missing MIK hair chains");
        PhysicsReport report;
        auto first = sample(10);
        PhysicsPose display;
        int contacts = 0;
        float gap = 0;
        for (int tick = 600; tick < 720; ++tick) {
          display = sample(tick / 60., &report);
          Check(!report.recorded && report.links.size() == 115,
                "Expected live MIK hair");
          contacts += report.contacts;
          for (const auto& strand : report.strands)
            for (int i = strand.start + 1; i < strand.start + strand.count; ++i)
              gap = std::max(gap,
                             Length(report.links[i].a - report.links[i - 1].b));
        }
        std::cout << "mikitm500  PV 45  contacts " << contacts
                  << "  peak joint gap " << gap << " m\n";
        Check(contacts > 0 && gap < .00001f,
              "Missing hair contacts or disconnected hair links");
        Check(first.at("j_tail_l_019_wj") != display.at("j_tail_l_019_wj"),
              "Static hair tip");
        sample(6.25);
        Check(first == sample(10), "Hair changed after seeking");
        Check(first == sample(10), "Hair changed while paused");
      });
  ResolveCostume(
      rom, 269, 0, "MIK", "mikitm500",
      [](Physics& sim, const auto&, auto sample) {
        // EXTREME, regular branch. The left upper arm rises through the
        // tail's path at ticks 655-668. It must release the tail so its
        // middle and tip return behind the arm in the following close-up.
        auto close_up = [&] {
          Mat local;
          PhysicsReport report;
          sample(11.817, &report, &local);
          auto strand = std::find_if(
              report.strands.begin(), report.strands.end(),
              [](const auto& s) { return s.name == "c_tail_l_osg"; });
          Check(strand != report.strands.end() && !strand->recorded &&
                    strand->count == 20,
                "Missing live left tail");
          std::array<Vec, 20> ends;
          for (int j = 0; j < strand->count; ++j)
            ends[j] = TransformPoint(local, report.links[strand->start + j].b);
          return ends;
        };
        auto first = close_up();
        sim.Reset();
        sample(7.6);
        auto jumped = close_up();
        sim.Reset();
        float arm_depth = 0;
        PhysicsReport report;
        for (int tick = 0; tick <= 709; ++tick) {
          bool raised = tick >= 655 && tick <= 668;
          sample(tick / 60., raised ? &report : nullptr);
          if (raised) {
            arm_depth = std::max(
                arm_depth, UpperArmOverlap(report, "c_tail_l_osg", 5, .039f));
            arm_depth = std::max(
                arm_depth, UpperArmOverlap(report, "c_tail_l_osg", 6, .040f));
          }
        }
        auto continuous = close_up();
        float drift = 0;
        for (std::size_t j = 0; j < first.size(); ++j)
          drift = std::max({drift, Length(jumped[j] - first[j]),
                            Length(continuous[j] - first[j])});
        // 0.8 trajectory, transformed back into head bind space.
        float error =
            std::max(Length(first[8] - Vec{.17884f, 1.06062f, -.30321f}),
                     Length(first[19] - Vec{.22824f, .40683f, -.37745f}));
        std::cout << "mikitm500  PV 269  tail error " << error
                  << " m  seek drift " << drift << " m\n";
        std::cout << "PV 269  peak upper-arm overlap " << arm_depth << " m\n";
        Check(arm_depth < .001f, "Tail caught in a raised upper arm");
        Check(drift < .00001f, "Tail trajectory changed with sampling order");
        Check(error < .005f, "Left tail hooked over the raised arm");
      });
  ResolveCostume(
      rom, 208, 0, "LUK", "lukitm500", [](Physics&, const auto&, auto sample) {
        TrappedHairCheck(sample);
        // At 66.4 s the right forearm sweeps across three child strands.
        // Two downstream strands then contact the forearm and head together.
        // Use the final displayed endpoints, including the parent's motion.
        PhysicsReport report;
        // 左上臂和胸部同时挤压短分支。场景内的摆位切换会改变父节点参考系。
        float arm_depth = 0;
        for (int tick = 3348; tick <= 3353; ++tick) {
          sample(tick / 60., &report);
          arm_depth = std::max(
              arm_depth,
              UpperArmOverlap(report, "c_level_02_l_02_osg", 0, .030f));
        }
        std::cout << "PV 208  peak upper-arm overlap " << arm_depth << " m\n";
        Check(arm_depth < .001f,
              "LUK child strand trapped between the chest and upper arm");
        PhysicsPose crossing;
        int contacts = 0;
        float penetration = 0, stretch = 0;
        for (int tick = 3900; tick <= 4050; ++tick) {
          auto pose = sample(tick / 60., &report);
          if (tick == 3985)
            crossing = pose;
          Check(!report.recorded && report.links.size() == 68,
                "Expected live LUK hair");
          // In ext_skp_lukitm500 these nodes have 3 cm radius and
          // share forearm capsules 3/4 and head capsule 6.
          std::vector<Collider> bodies;
          for (const auto& body : report.bodies) {
            if (body.stage || body.type != 2)
              continue;
            float span = Length(body.b - body.a);
            if ((body.radius == .042969f &&
                 std::abs(span - .105468f) < .0001f) ||
                (body.radius == .113281f && std::abs(span - .058594f) < .0001f))
              bodies.emplace_back(2, body.a, body.b, body.radius);
          }
          Check(bodies.size() == 3, "Missing LUK forearm or head capsule");
          int tested = 0;
          for (const auto& strand : report.strands) {
            constexpr float mid[]{.086f, .100f, .109f, .110f, .085f};
            constexpr float side[]{.080f, .090f, .085f, .078f, .080f};
            constexpr float inner[]{.075f, .070f}, outer[]{.100f, .110f};
            std::span<const float> rest;
            if (strand.name == "c_level_02_center_01_osg")
              rest = mid;
            else if (strand.name == "c_level_02_r_02_osg" ||
                     strand.name == "c_level_02_l_02_osg")
              rest = side;
            else if (strand.name == "c_level_03_r_03_osg")
              rest = inner;
            else if (strand.name == "c_level_03_r_04_osg")
              rest = outer;
            else
              continue;
            Check(strand.count == int(rest.size()),
                  "Unexpected LUK strand length");
            for (int j = 0; j < strand.count; ++j) {
              const auto& link = report.links[strand.start + j];
              stretch = std::max(stretch, Length(link.b - link.a) / rest[j]);
              for (const auto& body : bodies) {
                float distance =
                    Length(link.b - Collider::Closest(body.a, body.b, link.b));
                float depth = body.radius + .03f - distance;
                penetration = std::max(penetration, depth);
                if (body.radius == .042969f && depth > -.0001f)
                  ++contacts;
              }
              ++tested;
            }
          }
          Check(tested == 19, "Missing LUK child strands");
        }
        std::cout << "lukitm500  PV 208  forearm contacts " << contacts
                  << "  peak penetration " << penetration << " m  length ratio "
                  << stretch << '\n';
        Check(contacts > 0 && penetration < .001f,
              "Constrained hair tips penetrated a body");
        Check(stretch <= 1.1001f,
              "Hair stretched beyond the contact allowance");
        sample(65);
        Check(crossing == sample(3985 / 60.),
              "Hair changed after seeking to a contact");
      });
}

// 在整步、前一个显示子帧、后续整步之间切换。显示修正不能改变暂停或回跳后的蒙皮。
void CheckContactSeek(auto& sample, int tick, const PhysicsPose& original) {
  sample((tick - .5) / 60.);
  Check(original == sample(tick / 60.),
        "Garment changed after drawing a subframe");
  sample((tick + 4) / 60.);
  Check(original == sample(tick / 60.),
        "Garment contact changed after rewinding");
}

// 按原始 CLS 行优先下标检查显示布点。双侧小腿的碰撞胶囊轴长均为 375 毫米。
void CheckClothContact(auto& sample, int tick, int index, float radius,
                       float shin_radius) {
  PhysicsReport report;
  auto pose = sample(tick / 60., &report);
  Check(report.sheets.size() == 1 && !report.sheets.front().recorded,
        "Missing live cloth");
  float depth = CapsuleOverlap(report, report.points.at(index), radius,
                               {shin_radius, .3749f, .3751f, 2});
  std::cout << "CLS tick " << tick << "  shin overlap " << depth << " m\n";
  Check(depth < .001f, "Cloth projected back into a shin");
  CheckContactSeek(sample, tick, pose);
}

// 按半径和轴长筛选胸腹或腰部胶囊，排除同半径但属于其他衣片的碰撞体。
void CheckSleeveContact(auto& sample, int tick, std::string_view name, int node,
                        float radius, Capsules bodies) {
  PhysicsReport report;
  auto pose = sample(tick / 60., &report);
  Vec tip = LiveLink(report, name, node, false).b;
  float depth = CapsuleOverlap(report, tip, radius, bodies);
  std::cout << "OSG tick " << tick << "  sleeve overlap " << depth << " m\n";
  Check(depth < .001f, "Sleeve projected back into the torso");
  CheckContactSeek(sample, tick, pose);
}

// 同时覆盖 RIN 单段袖、带双向横向约束的宽袖和两种行列数的 CLS 布片。
void GarmentContacts(const anydiva::Rom& rom) {
  ResolveCostume(rom, 619, 0, "RIN", "rinitm026",
                 [](Physics&, const auto&, auto sample) {
                   CheckClothContact(sample, 858, 324, .002f, .09375f);
                   CheckSleeveContact(sample, 5212, "c_sleeve_l_osg", 0, 0,
                                      {.105469f, .12f, .32f, 1});
                 });
  ResolveCostume(rom, 637, 0, "RIN", "rinitm031",
                 [](Physics&, const auto&, auto sample) {
                   CheckSleeveContact(sample, 424, "c_sleeve_r_d_osg", 4, .020f,
                                      {.121094f, .12f, .32f, 1});
                   // 这条袖链同时受左右缝线约束。仅执行原有整链接触时，腰部穿入约 2.85 毫米。
                   CheckSleeveContact(sample, 1008, "c_sleeve_l_b_osg", 4,
                                      .020f, {.15625f, .093f, .095f, 1});
                 });
  ResolveCostume(rom, 208, 0, "LUK", "lukitm001",
                 [](Physics&, const auto&, auto sample) {
                   CheckClothContact(sample, 3348, 97, .010f, .121094f);
                 });
}

// 比较同一绑定点经腰部和裙摆根蒙皮后的坐标。
void Skirt(const anydiva::Rom& rom, int pv, int slot, double t,
           const std::string& outfit, const std::string& key, Vec pivot) {
  ResolveCostume(rom, pv, slot, outfit, pv == 637 ? "rinitm031" : "mikitm047",
                 [&](Physics&, const auto&, auto sample) {
                   auto pose = sample(t);
                   Vec waist = TransformPoint(pose.at("kl_kosi_etc_wj"), pivot);
                   Vec root = TransformPoint(pose.at(key), pivot);
                   Check(Length(root - waist) < .005f,
                         outfit + " skirt separated from waist");
                   std::cout << outfit << "  PV " << pv << "  skirt root error "
                             << Length(root - waist) << " m\n";
                 });
}

struct Sheet {
  std::string prefix;
  std::vector<Vec> rest;

  Sheet(const anydiva::Rom& rom, const std::string& set,
        const std::string& mesh, const Physics& sim, const std::string& uid) {
    auto binding = sim.Cloth(uid, mesh);
    Check(binding, "Missing cloth binding for " + mesh);
    prefix = binding->sheet;
    auto bytes = anydiva::ArchiveRead(rom.Local("objset/" + set + ".farc"),
                                      set + "_obj.bin");
    physics_detail::SkinReader r({"", bytes, 0});
    auto positions = r.object + r.U32(r.Mesh(mesh) + 40);
    rest.resize(binding->points.size());
    for (std::size_t i = 0; i < binding->points.size(); ++i)
      rest.at(binding->points[i]) = r.ReadVector(positions + 12 * i);
  }

  Vec Vertex(const PhysicsPose& pose, int i) const {
    return TransformPoint(pose.at(prefix + std::to_string(i)), rest.at(i));
  }

  float Error(const PhysicsPose& pose, int width) const {
    float peak = 0;
    for (int i = width; i < int(rest.size()); ++i) {
      auto span = Length(Vertex(pose, i) - Vertex(pose, i - width));
      peak = std::max(peak, std::abs(span - Length(rest[i] - rest[i - width])));
    }
    return peak;
  }
};

void ClothCut(const anydiva::Rom& rom, int pv, double t, const std::string& set,
              const std::string& mesh, int width, float tolerance) {
  ResolveCostume(
      rom, pv, 0, pv == 619 ? "RIN" : "LUK", set,
      [&](Physics& sim, const auto& uid, auto sample) {
        Sheet grid(rom, set, mesh, sim, uid);
        // The fixed simulation tick has already crossed the placement cut
        // but the performer is still drawn on the previous side of it.
        auto pose = sample(t);
        float error = grid.Error(pose, width);
        Check(error < tolerance, set + " stretched across a placement cut");
        sample(t + .5);
        sample(t - 2.1);
        Check(pose == sample(t),
              set + " cloth changed after seeking across a cut");
        Check(pose == sample(t), set + " cloth changed while paused");
        std::cout << set << "  PV " << pv << "  t=" << t
                  << "  peak vertical edge error " << error << " m\n";
      });
}

void StageCheck(const anydiva::Rom& rom) {
  // The STGNS098 field has a static box beginning at z=0. Place our
  // horizontal test strand just inside its near face.
  auto song = rom.Find(83);
  Check(song && song->CollisionFile(76, -1) == "coli_pv083_stgns098.txt",
        "Missing PV083 collision profile");
  anydiva::ChartTimeline tl;
  tl.fields.push_back({0, 76});
  Physics sim;
  auto data = Fixture();
  sim.Load(rom, {{"test_atam_object", data, 0}});
  PhysicsPose plain, contact;
  auto model = Translate({2.2f, 0, .025f});
  sim.Sample(0, plain, model, {});
  sim.LoadStage(rom, *song, tl);
  sim.Sample(0, contact, model, {});
  Vec p = TransformPoint(contact.at("tip"), {.2f, 1, 0});
  Check(contact != plain && p.z < -.02f, "Static stage collision was ignored");

  // The same field has a floor from -8 to +8, with no ground outside.
  // Place the skirt low enough to hit the floor and put its last top pin
  // on each side of the boundary. Only the lower edge includes the 1 cm radius.
  auto uid = RawModel(rom, sim, "lukitm001");
  Sheet skirt(rom, "lukitm001", "cloth_skirt", sim, uid);
  sim.LoadStage(rom, *song, tl);
  PhysicsPose base;
  sim.Sample(0, base, Identity(), {});
  Vec pin = skirt.Vertex(base, 15);
  auto hem = [&](float x, float z) {
    sim.Reset();
    PhysicsPose pose;
    sim.Sample(0, pose, Translate({x - pin.x, -.60f, z - pin.z}), {});
    return skirt.Vertex(pose, 175).y - .60f;
  };
  // Probe 5 mm to either side so skinning roundoff cannot flip the result.
  for (float edge : {-8.005f, 7.995f})
    Check(std::abs(hem(edge, 0) - .01f) < .001f &&
              std::abs(hem(0, edge) - .01f) < .001f,
          "PV083 skirt lost contact inside the ring");
  for (float edge : {-8.015f, 8.005f})
    Check(hem(edge, 0) < -.1f && hem(0, edge) < -.1f,
          "PV083 skirt hit a floor outside the ring");

  // PV058 两个场次共用仅含胶囊的文件。舞台表补地面后，胶囊也应继续生效。
  const auto* shared = rom.Find(58);
  Check(shared && shared->CollisionFile(1, -1) == "coli_stgd2pv058s01.txt",
        "Missing PV058 object-only collision profile");
  tl.fields = {{0, 1}};
  sim.LoadStage(rom, *shared, tl);
  Check(std::abs(hem(7.995f, 0) - .01f) < .001f && hem(8.005f, 0) < -.1f,
        "PV058 did not inherit the stage_data floor");
  PhysicsReport report;
  sim.Inspect(PhysicsFrame{}, report);
  Check(std::any_of(report.bodies.begin(), report.bodies.end(),
                    [](const auto& b) {
                      return b.stage && b.type == 2 &&
                             std::abs(b.radius - .335938f) < 1.e-6f;
                    }),
        "PV058 floor fallback lost its static capsule");
}

// 顶点间距可能漏掉穿过面内的边。取每对三角形包围盒间距的最小值，
// 正值可证明两片蒙皮分离，零只表示需要更细的相交检查。
struct TriangleBox {
  Vec low, high;

  TriangleBox(const anydiva::SceneBatch& batch, std::size_t start) {
    for (int i = 0; i < 3; ++i) {
      const auto& v = batch.vertices.at(batch.indices.at(start + i));
      if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
        throw std::runtime_error("Non-finite skin vertex");
      if (!i)
        low = high = {v.x, v.y, v.z};
      else {
        low = {std::min(low.x, v.x), std::min(low.y, v.y),
               std::min(low.z, v.z)};
        high = {std::max(high.x, v.x), std::max(high.y, v.y),
                std::max(high.z, v.z)};
      }
    }
  }

  float Gap2(const TriangleBox& other) const {
    const Vec a = low - other.high, b = other.low - high;
    return Length2({std::max({0.f, a.x, b.x}), std::max({0.f, a.y, b.y}),
                    std::max({0.f, a.z, b.z})});
  }
};

// 第 6 节末端位于第 7 节起点。两骨中任一正权重顶点涉及的整张三角面均须检查。
// 另读绑定数据只为筛选拓扑，坐标全部来自 Actors::Sample 的实际显示网格。
std::vector<std::size_t> TailFaces(const anydiva::Rom& rom,
                                    const anydiva::Song& song,
                                    const anydiva::ChartTimeline& timeline,
                                    const anydiva::SceneBatch& tail) {
  anydiva::StageScene scene;
  anydiva::ModelLoader loader(rom, scene);
  anydiva::MotionPlayer motion(rom, song, timeline, 0, "MIK:001");
  Physics physics;
  std::vector<std::size_t> faces;
  for (const auto& part : loader.Outfit("MIK:001", motion, physics)) {
    const auto& batch = scene.batches.at(part.batch);
    if (batch.name != tail.name)
      continue;
    Check(batch.indices == tail.indices, "PV269 tail topology changed");
    auto bound = [&](std::size_t i) {
      const auto& w = part.weights.at(tail.indices.at(i));
      for (std::size_t j = 0; j < w.amount.size(); ++j) {
        if (w.amount[j] <= 0)
          continue;
        const auto& key = part.bones.at(w.joint[j]).key;
        if (key == "j_tail_r_u2_006_wj" || key == "j_tail_r_u2_007_wj")
          return true;
      }
      return false;
    };
    for (std::size_t i = 0; i < tail.indices.size(); i += 3)
      if (bound(i) || bound(i + 1) || bound(i + 2))
        faces.push_back(i);
  }
  Check(!faces.empty(), "Missing PV269 tail skin weights");
  return faces;
}

// 同一次接触可能在短段恢复到模型长度后重新进入小腿胶囊。测真实蒙皮与
// 下一帧恢复，不要求保留某个精确的胶囊穿入值，也不把它当成实际网格穿插。
void TailShinContact(const anydiva::Rom& rom) {
  const auto* source = rom.Find(269);
  const auto* chart = source ? source->Choose("hard", 0) : nullptr;
  Check(chart, "Missing PV269 HARD");
  const auto song = source->ForChart(*chart);
  const auto timeline = anydiva::ChartTimeline::Load(chart->path);
  anydiva::Actors actors(rom, song, timeline, "MIK:001");
  auto mesh = [&](std::string_view suffix) -> const anydiva::SceneBatch& {
    const auto& batches = actors.scene.batches;
    auto it = std::find_if(batches.begin(), batches.end(), [&](const auto& b) {
      return b.name.ends_with(suffix);
    });
    Check(it != batches.end() && !it->indices.empty(), "Missing PV269 mesh");
    return *it;
  };
  const auto& tail = mesh("/tail_mz");
  const auto& leg = mesh("/tights");
  const auto faces = TailFaces(rom, song, timeline, tail);
  for (int k = 0; k < 2010; ++k)
    actors.AdvanceRigs(k / 60., 1.f);
  for (int k = 2010; k <= 2012; ++k) {
    actors.Sample(k / 60., nullptr, 1.f);
    HairReport hair;
    RigFrame frame;
    Check(actors.InspectHair(0, hair) && hair.tick == k &&
              actors.Inspect(0, frame, true) && !frame.layers.empty() &&
              frame.layers.front().motion_id == 5300 &&
              !tail.transforms.empty() && !leg.transforms.empty(),
          "Missing PV269 live contact pose");
    constexpr auto name = "c_tail_r_u2_osg";
    const auto link = std::find_if(hair.links.begin(), hair.links.end(),
                                   [&](const auto& p) {
                                     return p.strand == name && p.index == 6;
                                   });
    Check(link != hair.links.end() && link->count == 8,
          "Missing PV269 right tail node");
    if (k == 2011) {
      const auto& strands = frame.physics.strands;
      const auto it = std::find_if(strands.begin(), strands.end(),
                                   [&](const auto& s) { return s.name == name; });
      Check(it != strands.end() && !it->recorded &&
                frame.physics.links.at(it->start + 6).contact &&
                (link->body < .0001f || link->body_index == 9),
            "PV269 tail missed the live shin contact");
    }
    std::vector<TriangleBox> patch;
    for (auto i : faces)
      patch.emplace_back(tail, i);
    float gap2 = 1.f;
    for (std::size_t i = 0; i < leg.indices.size(); i += 3) {
      const TriangleBox triangle(leg, i);
      for (const auto& face : patch)
        gap2 = std::min(gap2, triangle.Gap2(face));
    }
    std::cout << "PV269 HARD " << k << " capsule " << link->body * 1000
              << " mm, mesh gap >= " << std::sqrt(gap2) * 1000 << " mm ("
              << faces.size() << " x " << leg.indices.size() / 3 << ")\n";
    Check(gap2 > 0 && gap2 < .1f * .1f,
          "PV269 tail/tights bounds overlap or drifted apart");
    Check(link->body < (k == 2011 ? .030f : .001f),
          "Excessive or persistent PV269 capsule penetration");
  }
}

void ModelChecks(const fs::path& rom_path) {
  auto rom = anydiva::Rom::Open(rom_path);
  StageCheck(rom);
  HairCheck(rom);
  TailShinContact(rom);
  GarmentContacts(rom);
  MotionStepCheck(rom);
  ChartStepCheck(rom);
  Skirt(rom, 637, 1, 40, "RIN_031", "j_skirt_f_000_wj", {0, .975f, .065f});
  Skirt(rom, 45, 0, 10, "MIK_047", "j_skirt_f_00_wj", {0, .972f, .048f});
  ClothCut(rom, 619, 5207 / 120., "rinitm026", "cloth_kimono", 28, .00001f);
  // This skirt uses a weighted blend of thigh and pelvis anchor matrices.
  ClothCut(rom, 208, 7951 / 120., "lukitm001", "cloth_skirt", 16, .005f);

  struct Case {
    const char* file;
    int nodes, grid;
    const char* front;
    const char* back;
  };

  Case cases[] = {{"mikitm001", 78, 0, "", ""},
                  {"mikitm047", 186, 0, "", ""},
                  {"rinitm031", 97, 0, "", ""},
                  {"mikitm022", 4, 84, "CLOTH_nuno", "CLOTH_nuno_ura"},
                  {"lukitm001", 19, 176, "CLOTH_skirt", "CLOTH_skirt_backface"},
                  {"meiitm017", 20, 374, "CLOTH_pareo", "CLOTH_pareo_ura"},
                  {"rinitm026", 38, 448, "CLOTH_kimono", "CLOTH_kimonoura"}};
  for (auto& test : cases) {
    Physics sim;
    auto uid = RawModel(rom, sim, test.file);
    Check(int(sim.NodeCount()) == test.nodes, "Wrong node count for " + uid);
    auto first = PoseAt(sim, 0);
    auto pose = PoseAt(sim, 3.15);
    PoseAt(sim, .25);
    Check(pose == PoseAt(sim, 3.15), "Non-repeatable seek on " + uid);
    if (test.grid) {
      auto a = sim.Cloth(uid, test.front), b = sim.Cloth(uid, test.back);
      Check(a && b && a->sheet == b->sheet, "Front/back cloth mismatch");
      Check(int(a->points.size()) == test.grid &&
                int(b->points.size()) == test.grid,
            "Mapping size mismatch");
      int moved = 0;
      for (int i = 0; i < test.grid; ++i) {
        auto key = a->sheet + std::to_string(i);
        auto& m = pose.at(key);
        if (first.at(key) != m)
          ++moved;
        Check(std::abs(Length(TransformVector(m, {1, 0, 0})) - 1) < .001f,
              "Stretched cloth tangent");
      }
      Check(moved > 0, "Static cloth point matrices");
    }
    if (std::string_view(test.file) == "lukitm001") {
      Sheet grid(rom, test.file, "cloth_skirt", sim, uid);
      Check(grid.Error(PoseAt(sim, 2.7 - 1. / 120.), 16) < .00001f,
            "Cloth disconnected during teleport");
      auto cut = [&](float angle) {
        sim.Reset();
        auto history = [&](double t, PhysicsFrame& f) {
          f.model =
              t < 1 ? Identity() : Mul(Translate({4, 0, -3}), RotY(angle));
          return true;
        };
        PhysicsPose pose;
        sim.Sample(1 - 1. / 120., pose, Identity(), {}, history);
        return pose;
      };
      // Yaw after the cut must not rotate an earlier frame's hem.
      auto straight = cut(0), turned = cut(.65f);
      for (int i = 160; i < 176; ++i)
        Check(
            Length(grid.Vertex(straight, i) - grid.Vertex(turned, i)) < .0001f,
            "Garment turned before a placement cut");
      sim.Reset();
      PhysicsPose calm, breeze;
      sim.Sample(0, calm, Identity(), {});
      sim.Reset();
      sim.Sample(0, breeze, Identity(), {.12f, 0, 0});
      Vec delta{};
      for (int i = 160; i < 176; ++i)
        delta += grid.Vertex(breeze, i) - grid.Vertex(calm, i);
      Check(delta.x / 16 > .001f, "Skirt hem did not follow the wind");
      Check(grid.Error(breeze, 16) < .00001f, "Wind stretched skirt links");
      // The 19 strand and 160 free cloth channels share one recording.
      std::vector<MotionLayer> layers{
          {"CMN_MCA00_50_10", 4.5, 1, 23, 123, "CMN"}};
      PhysicsPose recorded;
      sim.Reset();
      sim.Sample(0, recorded, Identity(), {}, {}, nullptr, layers);
      Check(sim.RecordedCount() == sim.ChainCount() + sim.SheetCount(),
            "Incomplete recording");
      Finite(recorded);
      auto old = recorded;
      layers[0].frame = 8.5;
      sim.Sample(0, recorded, Identity(), {}, {}, nullptr, layers);
      Check(old != recorded, "Recording did not advance");
      layers[0].frame = 4.5;
      sim.Sample(0, recorded, Identity(), {}, {}, nullptr, layers);
      Check(old == recorded, "Recording did not rewind");
      // A fixed reference point on row 7, column 14 reconstructed
      // from channel 129 of motion 123, with identity anchor transforms.
      layers[0].frame = 10.25;
      sim.Sample(0, recorded, Identity(), {}, {}, nullptr, layers);
      Check(Length(grid.Vertex(recorded, 126) -
                   Vec{.17558357f, .57486773f, -.18198875f}) < .00002f,
            "Incorrect recorded garment position");
      PhysicsFrame display;
      display.skin = recorded;
      display.layers = layers;
      PhysicsReport report;
      sim.Inspect(display, report);
      Check(report.sheets.size() == 1 && report.sheets.front().recorded &&
                report.recorded == int(sim.RecordedCount()) && !report.contacts,
            "Missing OPD diagnostics");
      Check(report.links.size() == sim.NodeCount() && !report.bodies.empty() &&
                std::all_of(report.strands.begin(), report.strands.end(),
                            [](auto& s) { return s.recorded; }),
            "Incorrect strand diagnostics");
      Check(
          report.points.size() == 176 &&
              Length(report.points[126] - grid.Vertex(recorded, 126)) < .00001f,
          "Overlay cloth does not match the rendered OPD frame");
    }
    std::cout << uid << "  nodes " << sim.NodeCount() << "  cloth points "
              << test.grid << '\n';
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Shapes();
  StageParameters();
  HairBox();
  RoundStageContact();
  HairImpulse();
  Synthetic();
  if (argc > 1)
    ModelChecks(argv[1]);
  std::cout << "Physics tests passed\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
