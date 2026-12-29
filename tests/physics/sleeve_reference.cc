// 独立 ROM 回归，链接 diva_core 后传入解包的 rom 目录。
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <numbers>
#include <set>
#include <vector>

#include "actors/costume.h"
#include "actors/model.h"
#include "animation/motion_internal.h"
#include "debug/rig_debug.h"
#include "physics/physics_skin.h"
#include "physics/sleeve_contact.h"
#include "resources/archive.h"
#include "resources/rom.h"

namespace {
namespace fs = std::filesystem;
using namespace anydiva;
using rig::physics_detail::SkinReader;

// 在 Release 配置下也保留对姿态和实际网格权重的断言。
void Require(bool valid, const std::string& message) {
  if (!valid)
    throw std::runtime_error(message);
}

// 从单个对象集读取全部驱动，返回后归档字节已释放。
GarmentDrivers DriversFor(const Rom& rom, const MotionPlayer& player,
                          std::string id) {
  auto bytes =
      ArchiveRead(rom.Local("objset/" + id + ".farc"), id + "_obj.bin");
  SkinReader header({"", bytes, 0});
  std::vector<rig::SkinSource> sources;
  for (unsigned i = 0; i < header.U32(4); ++i)
    sources.push_back({header.Name(header.U32(20) + 4 * i), bytes, i});
  GarmentDrivers drivers;
  drivers.Load(player, sources);
  Require(drivers.size() != 0, "No garment formulas in " + id);
  return drivers;
}

// FT run44b 记录 69。两肘位置能排除整条手臂整体平移，前臂第二列能区分
// ZY 顺序和直取最短弧。预演及 SET_MOTION 生效的第一拍都要使用同一修正。
void SleeveContact(const Rom& rom) {
  using namespace rig;
  Require(solver::SleeveRadius(rom, "MIK:059:00+H1") == .08f &&
              solver::SleeveRadius(rom, "LUK:006") == .078f,
          "Sleeve costume key");
  for (auto code : {"MIK", "MIK:095", "MIK:001", "LUK:030", "MIK:59x"}) {
    Require(solver::SleeveRadius(rom, code) == 0, "Unexpected sleeve contact");
  }
  const auto* source = rom.Find(44);
  Require(source, "Missing PV044");
  const auto chart = std::find_if(
      source->charts.begin(), source->charts.end(),
      [](const Chart& c) { return c.exists && c.label == "HARD"; });
  Require(chart != source->charts.end(), "Missing PV044 HARD");
  auto song = source->ForChart(*chart);
  auto timeline = ChartTimeline::Load(chart->path);
  MotionPlayer player(rom, song, timeline, 0, "MIK:059");
  const auto check = [](const auto& joints, const Mat& model) {
    auto forearm = [&](int j, Vec origin, Vec axis, Vec up) {
      const auto m = Mul(model, joints[j]);
      Require(Length(Pos(m) - origin) < .00005f &&
                  Length(Vec{m[0], m[1], m[2]} - axis) < .00005f &&
                  Length(Vec{m[4], m[5], m[6]} - up) < .00005f,
              "Sleeve parent differs from recorded forearm");
      Require(std::abs(Length(Pos(joints[j + 1]) - Pos(joints[j])) - .21f) <
                  .00001f,
              "Sleeve contact changed forearm length");
    };
    forearm(108, {4.348022f, 1.511391f, -1.514216f},
            {.2056606f, -.5762904f, -.7909372f},
            {-.6311206f, -.6957891f, .3428580f});
    forearm(144, {4.608621f, 1.512387f, -1.524080f},
            {-.4971880f, -.8231226f, -.2743379f},
            {.7860977f, -.5611731f, .2590793f});
  };
  std::array<Mat, 201> joints;
  Mat placement;
  Require(player.SamplePhysicsClip(1638, 0, 10.990441, joints, placement),
          "Missing close sleeve preparation");
  check(joints, placement);
  Require(
      player.Sample(10.960382, 1.34838f) && player.Sample(10.990441, 1.80432f),
      "Missing close sleeve pose");
  check(player.world, player.model);

  // 同一动作、同一角色直接查骨架时不隐式启用碰撞。未接触时姿态也不能变化。
  MotionPlayer bare(rom, song, timeline, 0, "MIK");
  Require(bare.SamplePhysicsClip(1638, 0, 10.990441, joints, placement),
          "Missing comparison pose");
  Require(Length(Pos(joints[109]) - Pos(joints[145])) < .12f &&
              Length(Pos(player.world[109]) - Pos(player.world[145])) > .15f,
          "Bare motion unexpectedly got a costume");
  std::array<Mat, 201> local;
  local.fill(Identity());
  const auto unchanged = local;
  joints[109] = joints[145];
  Require(!solver::SeparateSleeves(.08f, joints, local) && local == unchanged,
          "Coincident wrist changed a local matrix");
  joints[109] = Translate(Pos(joints[145]) + Vec{0, .3f, 0});
  Require(!solver::SeparateSleeves(.08f, joints, local) && local == unchanged,
          "Separated wrists were moved");
}

// FT 实测 run219b 第 36、93、168 条，取 c_frill_a_04_osg 的父矩阵。
// 该骨由胸、臂两个不同父空间的位置和距离共同驱动，不能以胸骨或初值替代。
void PositionConstraint(const Rom& rom) {
  using namespace rig;
  const auto* source = rom.Find(219);
  Require(source, "Missing PV219");
  auto chart = std::find_if(
      source->charts.begin(), source->charts.end(),
      [](const Chart& c) { return c.exists && c.label == "HARD"; });
  Require(chart != source->charts.end(), "Missing PV219 HARD");
  auto song = source->ForChart(*chart);
  auto timeline = ChartTimeline::Load(chart->path);
  MotionPlayer player(rom, song, timeline, 0, "MIK");
  auto drivers = DriversFor(rom, player, "mikitm095");

  struct Sample {
    double seconds, frame;
    Vec origin, axis;
  };

  constexpr Sample kSamples[] = {
      {77.804844,
       4668.2724609375,
       {-1.1664257f, -9.8745918f, 13.5803394f},
       {.8931772f, -.0738088f, .4435880f}},
      {78.745357,
       4724.72119140625,
       {-.9607558f, -9.8890724f, 13.3762026f},
       {.8020852f, -.0182109f, .5969168f}},
      {79.985285,
       4799.1123046875,
       {-.9840877f, -9.8958035f, 13.3583450f},
       {.7582206f, .0467084f, .6503088f}},
  };
  constexpr char kAnchor[] = "n_middle_position_wj_ex";
  for (const auto& sample : kSamples) {
    std::array<Mat, 201> joints;
    Mat model;
    Require(player.SamplePhysicsClip(3022, sample.frame, sample.seconds, joints,
                                     model),
            "Missing position constraint motion");
    PhysicsFrame pose;
    drivers.Sample(joints, pose);
    Require(pose.joints.contains(kAnchor),
            "Missing position constraint output");
    auto world = Mul(model, pose.joints.at(kAnchor));
    Require(
        Length(Pos(world) - sample.origin) < .00005f &&
            Length(Vec{world[0], world[1], world[2]} - sample.axis) < .00005f,
        "Frill anchor differs from the recorded parent transform");

    // 同时改变整套骨架的刚体坐标系，表达式的局部位置变量必须保持不变。
    auto transform = Mul(Translate({.1f, .7f, -.9f}), RotY(.74f));
    for (auto& joint : joints)
      joint = Mul(transform, joint);
    PhysicsFrame shifted;
    drivers.Sample(joints, shifted);
    auto expected = Mul(transform, pose.joints.at(kAnchor));
    for (size_t i = 0; i < expected.size(); ++i)
      Require(std::abs(shifted.joints.at(kAnchor)[i] - expected[i]) < .00001f,
              "Position expression evaluated outside the parent space");
  }
}

// MIK001 左右袖口限制方向相反。设置非零父旋转以区分模型空间和局部角。
void Controls(const Rom& rom, MotionPlayer& player) {
  using namespace rig;
  auto saved = player.world;
  player.world.fill(Identity());
  auto arm = Mul(Translate({.3f, .9f, -.1f}), RotX(.4f));
  player.world[108] = player.world[109] = player.world[144] =
      player.world[145] = arm;
  player.world[110] = player.world[146] =
      Mul(arm, Mul(RotZ(.34f), RotY(-.22f)));
  player.world[192] = RotZ(-.5f);
  player.world[195] = RotZ(-.3f);
  auto near = [](float got, float wanted, const char* name) {
    if (!(std::abs(got - wanted) < 1.e-5f))
      throw std::runtime_error(std::string(name) + " got " +
                               std::to_string(got) + ", expected " +
                               std::to_string(wanted));
  };
  auto basic = DriversFor(rom, player, "mikitm001");
  PhysicsFrame frame;
  basic.Sample(player, frame);
  auto wrist = [&](const std::string& name) {
    Require(frame.skin.contains(name), "Missing weighted EXP " + name);
    return mot::Angles(Mul(Inverse(arm), frame.joints.at(name)));
  };
  auto l = wrist("n_sleeve_l_wj_ex"), r = wrist("n_sleeve_r_wj_ex");
  near(l.y, -.22f, "MIK left wrist");
  near(r.y, 0, "MIK right wrist");
  near(l.z, .34f, "MIK wrist roll");
  near(mot::Angles(frame.joints.at("n_skirt_f_wj_ex")).z, -.16f,
       "MIK front skirt");
  auto driven = frame.skin;
  player.world[110] = arm;
  basic.Sample(player, frame);
  Require(frame.skin != driven, "Static sleeve palette");
  player.world[110] = player.world[146];
  basic.Sample(player, frame);
  Require(frame.skin == driven, "Sleeve palette failed to rewind");
  auto layers = DriversFor(rom, player, "hakitm004");
  PhysicsFrame layered;
  layers.Sample(player, layered);
  auto spacer = layered.joints.at("n_skirt_f_null_wj_ex");
  near(
      mot::Angles(Mul(Inverse(spacer), layered.joints.at("n_skirt_f_wj_ex"))).z,
      -.344f, "HAK nested skirt");
  auto fitted = DriversFor(rom, player, "tetitm003");
  PhysicsFrame fitted_frame;
  fitted.Sample(player, fitted_frame);
  near(mot::Angles(fitted_frame.joints.at("n_tightskirt_b_l_wj_ex")).z, -.225f,
       "TET cross-driver angle");
  auto gated = DriversFor(rom, player, "mikitm072");
  PhysicsFrame gated_frame;
  constexpr float degree = std::numbers::pi_v<float> / 180;
  player.world[110] = Mul(arm, RotY(-60 * degree));
  gated.Sample(player, gated_frame);
  near(mot::Angles(
           Mul(Inverse(arm), gated_frame.joints.at("n_itm072_sleeve_l_wj_ex")))
           .y,
       -6 * degree, "MIK072 threshold");
  for (auto id : {"mikitm009", "mikitm010", "mikitm079"}) {
    auto copy = DriversFor(rom, player, id);
    auto original = DriversFor(
        rom, player,
        std::string_view(id) == "mikitm079" ? "mikitm002" : "mikitm004");
    PhysicsFrame a, b;
    player.world[192] = Mul(RotZ(-.5f), RotX(-.3f));
    player.world[195] = Mul(RotZ(-.3f), RotX(.4f));
    copy.Sample(player, a);
    original.Sample(player, b);
    int checked = 0;
    for (const auto& [name, world] : a.joints)
      if (name.starts_with("n_skirt_")) {
        for (int i = 0; i < 12; ++i)
          near(world[i], b.joints.at(name)[i], "Numbered skirt variable");
        ++checked;
      }
    Require(checked == 13, "Missing numbered skirt drivers");
  }
  player.world = saved;
  std::cout << "Wrist, hem, nested and conditional garment formulas passed\n";
}

// 直接由受控旋转计算手套指节和腕部的预期蒙皮，再检查真实顶点和回跳。
void Gloves(const Rom& rom, MotionPlayer& player) {
  using namespace rig;
  auto saved = player.world;
  for (std::string outfit : {"MIK:065", "MIK:066", "MIK:077"}) {
    StageScene scene;
    Physics physics;
    GarmentDrivers drivers;
    auto parts =
        ModelLoader(rom, scene).Outfit(outfit, player, physics, &drivers);
    // Match Performer's former fallback, including the first authored
    // inverse bind for each regular character bone.
    std::map<int, Mat> fallback;
    for (const auto& part : parts)
      for (const auto& bone : part.bones)
        if (bone.id >= 0)
          fallback.try_emplace(bone.id,
                               Mul(saved.at(bone.id), bone.inverse_bind));
    for (int j = 0; j < 201; ++j)
      fallback.try_emplace(j, Mul(saved[j], Inverse(player.rest[j])));
    PhysicsFrame song, pose;
    drivers.Sample(player, song);
    player.world.fill(Identity());
    PhysicsPose expected;
    for (int i = 0; i < 2; ++i) {
      float side = i ? -1.f : 1.f;
      std::string suffix = i ? "r_wj_ex" : "l_wj_ex";
      auto arm = Mul(Translate({.3f * side, 1.f, -.2f}), RotZ(.4f));
      auto wrist = Mul(RotZ(.31f * side), Mul(RotY(-.24f), RotX(.13f)));
      int base = i ? 145 : 109;
      // The wrist control uses the forearm's rotation. Its EXP root
      // is the corresponding end effector with the same orientation.
      player.world[base - 1] = player.world[base] = arm;
      player.world[base + 1] = Mul(arm, wrist);
      if (outfit == "MIK:077") {
        auto origin = Translate({-.0275011f, .000919011f, .000191205f * side});
        expected["n_tte_" + suffix] = Mul(Mul(arm, origin), wrist);
      } else {
        // The 201-node n_naka_* parent takes precedence over the
        // object's same-named EXP block, even if their angles differ.
        auto finger = Mul(player.world[base + 1],
                          Translate({.065f, -.003f, .012f * side}));
        finger = Mul(finger, RotZ(.08f * side));
        player.world[base + 14] = finger;
        player.world[base + 2] = Mul(player.world[base + 1], RotX(.21f));
        for (int j = 0; j < 3; ++j) {
          float angle = side * (.15f + j * .22f);
          auto local = Mul(RotY(angle), RotX(-.26f));
          player.world[base + 3 + j] = Mul(player.world[base + 2 + j], local);
          auto origin = Translate({j == 0   ? 0.f
                                   : j == 1 ? .0329985f
                                            : .0195f,
                                   0, 0});
          finger = Mul(Mul(finger, origin), RotY(angle));
          expected[std::string(j == 0   ? "n_snaka_"
                               : j == 1 ? "n_snaka_b_"
                                        : "n_snaka_c_") +
                   suffix] = finger;
        }
      }
    }
    drivers.Sample(player, pose);
    std::set<std::string> used;
    float peak = 0;
    for (const auto& part : parts)
      for (size_t i = 0; i < part.rest.size(); ++i) {
        auto& v = part.rest[i];
        auto& w = part.weights[i];
        Vec diff{};
        for (int k = 0; k < 4; ++k)
          if (w.amount[k] > 0) {
            auto& bone = part.bones.at(w.joint[k]);
            auto& key = bone.key;
            if (!expected.contains(key))
              continue;
            if (used.insert(key).second) {
              Require(!pose.joints.contains(key) && pose.skin.contains(key),
                      "Glove palette " + key);
              auto reference = Mul(expected.at(key), bone.inverse_bind);
              for (int j = 0; j < 16; ++j)
                Require(std::abs(pose.skin.at(key)[j] - reference[j]) < 1.e-5f,
                        "Glove EXP " + key);
              Require(pose.skin.at(key) != song.skin.at(key),
                      "Static glove " + key);
            }
            Vec p{v.x, v.y, v.z};
            diff += (TransformPoint(song.skin.at(key), p) -
                     TransformPoint(fallback.at(bone.anchor), p)) *
                    w.amount[k];
          }
        peak = std::max(peak, Length(diff));
      }
    Require(used.size() == expected.size() && peak > .001f,
            "Missing glove deformation " + outfit);
    player.world = saved;
    drivers.Sample(player, pose);
    Require(pose.skin == song.skin, "Glove rewind " + outfit);
    std::cout << outfit << " " << used.size()
              << " glove EXP joints, PV045 peak change " << peak << " m\n";
  }
}

// 从实际骨表恢复模型空间姿态，再左乘父骨逆矩阵还原局部变换。
rig::Mat LocalSkin(const SkinReader& r, const rig::PhysicsFrame& frame,
                   const std::string& name, const rig::Mat& parent) {
  using namespace rig;
  for (unsigned i = 0; i < r.U32(r.skin + 16); ++i) {
    if (r.Name(r.U32(r.skin + 8) + 4 * i) != name)
      continue;
    Mat bind = Inverse(r.Matrix(r.U32(r.skin + 4) + 64 * i));
    return Mul(Inverse(parent), Mul(frame.skin.at(name), bind));
  }
  throw std::runtime_error("Missing EXP inverse bind " + name);
}

// 从对象的 EXP 块读取局部平移，用人工转角独立重建足部变换，核验逆绑定方向。
void CheckFootTransform(const std::vector<uint8_t>& bytes,
                        const rig::PhysicsFrame& pose, const std::string& ankle,
                        const std::string& toe, const rig::Mat& end_world,
                        const rig::Mat& turn, const rig::Mat& bend) {
  using namespace rig;

  SkinReader header({"", bytes, 0});

  for (unsigned i = 0; i < header.U32(4); ++i) {
    SkinReader r({"", bytes, i});
    if (!r.extra)
      continue;
    std::map<std::string, unsigned> exp;
    for (auto it = r.U32(r.extra + 20); it && r.U32(it + 4); it += 8) {
      if (r.Name(it) != "exp")
        continue;
      auto block = r.U32(it + 4);
      exp.emplace(r.Name(block + 40), block);
    }
    if (!exp.contains(toe))
      continue;
    Require(exp.contains(ankle) && r.Name(exp.at(toe)) == ankle,
            "Missing ankle dependency " + toe);
    auto ankle_world =
        Mul(end_world, Mul(Translate(r.ReadVector(exp.at(ankle) + 4)), turn));
    auto toe_world =
        Mul(ankle_world, Mul(Translate(r.ReadVector(exp.at(toe) + 4)), bend));
    auto verify = [&](const std::string& name, const Mat& world) {
      auto actual = LocalSkin(r, pose, name, Identity());
      for (int j = 0; j < 16; ++j)
        Require(std::abs(actual[j] - world[j]) < 2.e-5f,
                "Foot EXP mismatch " + name);
    };
    if (pose.skin.contains(ankle))
      verify(ankle, ankle_world);
    verify(toe, toe_world);
    return;
  }

  throw std::runtime_error("Missing EXP pair " + toe);
}

// 用不同的踝、趾局部转角核对原始 EXP 父链，避免用身体骨挂点掩盖鞋型平移。
// MIK 的踝骨只参与内部计算，LUK 同时将它绑定到网格。两者都不能改写身体骨。
void FootBindings(const Rom& rom, const MotionPlayer& player) {
  using namespace rig;
  for (std::string id : {"mikitm001", "lukitm001"}) {
    auto bytes =
        ArchiveRead(rom.Local("objset/" + id + ".farc"), id + "_obj.bin");
    auto drivers = DriversFor(rom, player, id);
    auto joints = player.world;
    PhysicsFrame base;
    drivers.Sample(joints, base);
    for (std::string side : {"l", "r"}) {
      const std::string ankle = "n_asi_" + side + "_wj_ex",
                        toe = "n_toe_" + side + "_wj_ex";
      const int shin = player.Find("j_sune_" + side + "_wj");
      const int end = player.Find("e_sune_" + side + "_cp");
      const int ankle_control = player.Find("kl_asi_" + side + "_wj_co");
      const int toe_control = player.Find("kl_toe_" + side + "_wj");
      Require(shin >= 0 && end >= 0 && ankle_control >= 0 && toe_control >= 0,
              "Missing foot controls");
      const float sign = side == "l" ? 1.f : -1.f;
      const auto turn = Mul(RotZ(.3f * sign), RotX(.2f));
      const auto bend = RotY(-.4f * sign);
      // 紧凑控制以小腿为父，EXP 依赖骨库的末端。端点只含局部平移。
      joints[shin] = Mul(Translate({.15f * sign, .2f, .5f}), RotZ(-.2f));
      joints[end] = Mul(joints[shin], Translate({.413f, 0, 0}));
      joints[ankle_control] = Mul(joints[end], turn);
      joints[toe_control] = Mul(joints[ankle_control], bend);

      PhysicsFrame pose;
      drivers.Sample(joints, pose);
      const bool weighted_ankle = id == "lukitm001";
      Require(pose.skin.contains(toe) &&
                  pose.skin.contains(ankle) == weighted_ankle &&
                  !pose.joints.contains(ankle) && !pose.joints.contains(toe),
              "Unexpected foot exports " + id + " " + side);
      Require(pose.skin.at(toe) != base.skin.at(toe), "Static shoe " + id);

      CheckFootTransform(bytes, pose, ankle, toe, joints[end], turn, bend);
    }
    PhysicsFrame reset;
    drivers.Sample(player, reset);
    Require(base.skin == reset.skin, "Foot palette failed to rewind");
  }
}

// 强制大角度点头、弯肘、屈腕及抬腿，对照原始 EXP 的单侧限制、缩放和级联公式。
void GarmentExtremes(const Rom& rom, MotionPlayer& player) {
  using namespace rig;
  constexpr float deg = std::numbers::pi_v<float> / 180;
  auto saved = player.world;
  auto near = [](float value, float expected, const char* label) {
    Require(std::abs(value - expected) < 2.e-5f,
            std::string(label) + " actual " + std::to_string(value) +
                " expected " + std::to_string(expected));
  };
  for (std::string id : {"rinitm030", "rinitm005", "rinitm032", "lenitm018"}) {
    auto bytes =
        ArchiveRead(rom.Local("objset/" + id + ".farc"), id + "_obj.bin");
    SkinReader reader({"", bytes, 0});
    auto drivers = DriversFor(rom, player, id);
    PhysicsFrame initial, pose;
    drivers.Sample(player, initial);
    for (float sign : {1.f, -1.f}) {
      player.world.fill(Identity());
      Mat chest = Mul(Translate({.25f, .8f, -.11f}), RotY(.6f));
      player.world[9] = chest;
      player.world[10] =
          Mul(chest, Mul(RotZ(sign * 35 * deg), RotX(sign * 50 * deg)));
      player.world[104] = RotY(sign * 65 * deg);
      auto arm = RotZ(sign * 150 * deg);
      player.world[108] = player.world[109] = arm;
      player.world[110] =
          Mul(arm, Mul(RotZ(sign * 45 * deg), RotY(sign * 65 * deg)));
      player.world[192] = Mul(RotZ(sign * 55 * deg), RotX(sign * 80 * deg));
      drivers.Sample(player, pose);
      if (id == "rinitm030") {
        auto front = LocalSkin(reader, pose, "n_collar_f_wj_ex", chest);
        auto back = LocalSkin(reader, pose, "n_collar_b_wj_ex", chest);
        auto right = LocalSkin(reader, pose, "n_collar_r_wj_ex", chest);
        near(mot::Angles(front).x, sign > 0 ? 65 * deg : 0, "Front collar");
        near(mot::Angles(back).x, sign < 0 ? -75 * deg : 0, "Back collar");
        near(mot::Angles(right).z, sign > 0 ? 87.5f * deg : 0, "Side collar");
        Require(!pose.joints.contains("n_collar_r_wj_ex"),
                "Collar changed physics anchor");
      } else if (id == "rinitm005") {
        auto sleeve = LocalSkin(reader, pose, "n_te_l_b_wj_ex", arm);
        auto lower = LocalSkin(reader, pose, "n_te_l_d_wj_ex", arm);
        auto upper = LocalSkin(reader, pose, "n_te_l_u_wj_ex", arm);
        auto shoulder =
            LocalSkin(reader, pose, "n_waki_x_l_wj_ex", player.world[104]);
        near(mot::Angles(sleeve).z, sign > 0 ? 45 * deg : 0, "Back cuff");
        near(mot::Angles(lower).y, sign > 0 ? 52 * deg : 0, "Lower cuff");
        near(mot::Angles(upper).y, sign < 0 ? -65 * deg : 0, "Upper cuff");
        near(Pos(shoulder).z, sign > 0 ? (std::cos(65 * deg) - 1) * .1f : 0,
             "Shoulder slide");
      } else if (id == "rinitm032") {
        auto jacket = mot::Angles(pose.joints.at("n_jacket_l_01_wj_ex"));
        near(jacket.x, sign < 0 ? -16 * deg : 0, "Jacket pitch");
        near(jacket.z, sign < 0 ? -27.5f * deg : 0, "Jacket roll");
      } else {
        auto elbow =
            LocalSkin(reader, pose, "n_hiji_scale_l_wj_ex", player.world[134]);
        near(Pos(elbow).y, std::sin(sign * 18 * deg) * .1f, "Elbow relief");
        auto left = mot::Angles(pose.joints.at("n_long_l_10_wj_ex"));
        near(left.x, sign < 0 ? -52 * deg : 0, "Long hem");
        near(left.z, (sign < 0 ? -55.f : 14.f) * .72f * deg, "Long hem limit");
        // 两个侧片角度平均得到中间片，验证同一帧内的上游依赖顺序。
        auto right = mot::Angles(pose.joints.at("n_long_r_02_wj_ex"));
        auto center = mot::Angles(pose.joints.at("n_long_ff_wj_ex"));
        near(center.x, (left.x + right.x) * .5f, "Linked hem");
      }
    }
    player.world = saved;
    drivers.Sample(player, pose);
    Require(pose.joints == initial.joints && pose.skin == initial.skin,
            "Pose rewind " + id);
  }
  std::cout << "Collar, shoulder, elbow, cuff and linked hem extremes passed\n";
}

// RIN030 头部与外套共享三根领口骨。先验证真实绑定，再只修改内存副本的逆绑定，
// 确认冲突时两个对象都回退，且与加载顺序无关。
void SharedCollar(const Rom& rom, const MotionPlayer& player) {
  using namespace rig;
  auto coat =
      ArchiveRead(rom.Local("objset/rinitm030.farc"), "rinitm030_obj.bin");
  auto head =
      ArchiveRead(rom.Local("objset/rinitm530.farc"), "rinitm530_obj.bin");
  SkinReader outer({"", coat, 0}), hair({"", head, 0});
  std::array<SkinSource, 2> sources{{{outer.Name(outer.U32(20)), coat, 0},
                                     {hair.Name(hair.U32(20)), head, 0}}};
  auto sample = [&] {
    GarmentDrivers drivers;
    drivers.Load(player, sources);
    PhysicsFrame result;
    drivers.Sample(player, result);
    return result.skin;
  };
  auto reference = sample();
  for (auto key : {"n_collar_b_wj_ex", "n_collar_l_wj_ex", "n_collar_r_wj_ex"})
    Require(reference.contains(key), "Identical collar was suppressed");
  std::swap(sources[0], sources[1]);
  Require(sample() == reference, "Shared collar changed with order");
  for (unsigned i = 0; i < hair.U32(hair.skin + 16); ++i)
    if (hair.Name(hair.U32(hair.skin + 8) + 4 * i) == "n_collar_b_wj_ex")
      head.at(hair.U32(hair.skin + 4) + 64 * i) ^= 1;
  reference.erase("n_collar_b_wj_ex");
  Require(sample() == reference, "Conflicting collar exported");
  std::swap(sources[0], sources[1]);
  Require(sample() == reference, "Conflicting collar depended on order");
}

// 以 PV045 真实动作对照 OSG 第一节位置及局部根变换，验证下摆实际进入物理层。
void AnchorCheck(const Rom& rom, const MotionPlayer& player,
                 const std::string& id, const std::string& prefix,
                 int expected_count) {
  using namespace rig;
  auto bytes =
      ArchiveRead(rom.Local("objset/" + id + ".farc"), id + "_obj.bin");
  SkinReader r({"", bytes, 0});
  SkinSource source{r.Name(r.U32(20)), bytes, 0};
  Physics solver;
  solver.Load(rom, {source});
  PhysicsFrame frame;
  for (int i = 0; i < 201; ++i) {
    std::string name(player.Name(i));
    for (auto& c : name)
      if (c >= 'A' && c <= 'Z')
        c += 32;
    frame.joints[name] = player.world[i];
    frame.skin[name] = Mul(player.world[i], Inverse(player.rest[i]));
  }
  auto sample = [&](PhysicsFrame input) {
    solver.Reset();
    solver.Sample(0, input.skin, Identity(), {}, {}, &input.joints);
    PhysicsReport report;
    solver.Inspect(input, report);
    std::map<std::string, PhysicsReport::Link> points;
    for (const auto& strand : report.strands)
      points.emplace(strand.name, report.links.at(strand.start));
    return points;
  };
  auto fallback = sample(frame);
  GarmentDrivers drivers;
  drivers.Load(player, {&source, 1});
  drivers.Sample(player, frame);
  auto result = sample(frame);
  int count = 0;
  float before = 0, after = 0, shift = 0;
  for (auto it = r.U32(r.extra + 20); it && r.U32(it + 4); it += 8) {
    if (r.Name(it) != "osg")
      continue;
    auto block = r.U32(it + 4);
    auto parent = r.Name(block), strand = r.Symbol(block + 48);
    if (!parent.starts_with(prefix) || !result.contains(strand))
      continue;
    auto expected =
        TransformPoint(frame.joints.at(parent), r.ReadVector(block + 4));
    before = std::max(before, Length(fallback.at(strand).a - expected));
    after = std::max(after, Length(result.at(strand).a - expected));
    shift =
        std::max(shift, Length(result.at(strand).b - fallback.at(strand).b));
    ++count;
  }
  std::cout << count << " PV045 " << prefix << " anchors, peak fallback "
            << before << " m, EXP " << after << " m, tip change " << shift
            << " m\n";
  Require(count == expected_count && shift > 1.e-5f && after < 1.e-5f,
          "Incorrect EXP anchors " + id);
}

// 扫描原始对象的 OSG 根和蒙皮，再按完整造型核对同名骨。
void Scan(const Rom& rom, const MotionPlayer& player) {
  const auto& root = rom.root;
  std::map<std::string, std::set<std::string>> object_names;
  std::map<std::string, rig::PhysicsPose> palettes;
  int total = 0, driven = 0, sets = 0, unbound = 0, helpers = 0, weighted = 0,
      anchors = 0, skipped = 0, foot_skins = 0;
  for (const auto& file : fs::directory_iterator(root / "objset")) {
    auto id = file.path().stem().string();
    if (file.path().extension() != ".farc" || id.size() < 6 ||
        id.substr(3, 3) != "itm" || id.starts_with("cmn"))
      continue;
    auto bytes = ArchiveRead(file.path(), id + "_obj.bin");
    ++sets;
    const SkinReader header({"", bytes, 0});
    for (std::size_t i = 0; i < header.U32(4); ++i) {
      const SkinReader r({"", bytes, i});
      if (!r.skin)
        continue;
      std::set<std::string> motion, roots;
      if (r.extra) {
        auto nodes = r.U32(r.extra + 12);
        for (auto it = r.U32(r.extra + 20); it && r.U32(it + 4); it += 8) {
          if (r.Name(it) != "osg")
            continue;
          auto block = r.U32(it + 4);
          if (r.Symbol(block + 48).empty())
            continue;
          roots.insert(r.Name(block));
          auto first = r.U32(block + 40), n = r.U32(block + 44);
          for (unsigned j = 0; j < n; ++j)
            motion.insert(r.Symbol(nodes + 12 * (first + j)));
        }
      }
      auto names = r.U32(r.skin + 8);
      auto uid = r.Name(r.U32(20) + 4 * i);
      rig::SkinSource source{uid, bytes, i};
      GarmentDrivers drivers;
      drivers.Load(player, {&source, 1});
      rig::PhysicsFrame frame;
      drivers.Sample(player, frame);
      helpers += int(frame.joints.size());
      weighted += int(frame.skin.size());
      palettes[uid] = frame.skin;
      for (const auto& [name, skin] : frame.skin) {
        object_names[uid].insert(name);
        if (name.starts_with("n_asi_") || name.starts_with("n_toe_")) {
          Require(!frame.joints.contains(name),
                  "Foot driver shadowed a body joint " + name);
          ++foot_skins;
        }
        for (float value : skin)
          Require(std::isfinite(value), "Invalid EXP skin " + uid + "/" + name);
      }
      for (auto& [name, world] : frame.joints) {
        object_names[uid].insert(name);
        anchors += roots.contains(name);
        for (float value : world)
          Require(std::isfinite(value),
                  "Invalid EXP transform " + uid + "/" + name);
      }
      if (r.extra)
        for (auto it = r.U32(r.extra + 20); it && r.U32(it + 4); it += 8) {
          if (r.Name(it) != "exp")
            continue;
          auto driver = r.Name(r.U32(it + 4) + 40);
          bool hem = driver.starts_with("n_jacket_") ||
                     driver.starts_with("n_long_") ||
                     driver.starts_with("n_suit_") ||
                     driver.starts_with("n_suit2_") ||
                     driver.starts_with("n_jacketvr_") ||
                     driver.starts_with("n_koshi_frill_") ||
                     driver.starts_with("n_outer_");
          if ((driver.find("sleeve") != driver.npos ||
               driver.find("skirt") != driver.npos ||
               (hem && roots.contains(driver))) &&
              !frame.joints.contains(driver)) {
            if (++skipped <= 5)
              std::cout << "Skipped " << uid << "/" << driver << "\n";
          }
        }
      for (unsigned j = 0; j < r.U32(r.skin + 16); ++j) {
        auto name = r.Name(names + 4 * j);
        if (!name.starts_with("j_sleeve_") && !name.starts_with("j_sode_") &&
            !name.starts_with("j_skirt_") && !name.starts_with("j_skirtsub_"))
          continue;
        ++total;
        object_names[r.Name(r.U32(20) + 4 * i)].insert(name);
        if (motion.contains(name)) {
          ++driven;
          continue;
        }
        ++unbound;
        std::cout << r.Name(r.U32(20) + 4 * i) << "," << name << "\n";
      }
    }
  }
  std::cout << sets << " sets, " << total << " garment joints, " << driven
            << " OSG, " << unbound << " others\n";
  std::cout << helpers << " EXP helpers, " << weighted << " in palettes, "
            << anchors << " OSG anchors, " << skipped << " unresolved\n";
  std::cout << foot_skins << " weighted ankle and toe EXP bindings\n";
  Require(foot_skins > 0, "No weighted ankle or toe drivers");
  int dupes = 0, shared = 0, count = 0;
  for (auto& [item, label] : CostumeList(root)) {
    std::map<std::string, std::string> owners;
    for (auto& part : ResolveCostume(rom, item).parts)
      for (auto id : part.objects) {
        for (auto& c : id)
          if (c >= 'A' && c <= 'Z')
            c += 32;
        for (auto& name : object_names[id]) {
          auto [it, inserted] = owners.emplace(name, id);
          if (!inserted && it->second != id) {
            const auto& a = palettes.at(it->second);
            const auto& b = palettes.at(id);
            if (a.contains(name) && b.contains(name) &&
                a.at(name) == b.at(name)) {
              ++shared;
              continue;
            }
            std::cout << item << "," << name << "," << it->second << "," << id
                      << "\n";
            ++dupes;
          }
        }
      }
    if (!owners.empty())
      ++count;
  }
  std::cout << count << " costumes, " << shared << " shared bindings, " << dupes
            << " conflicts\n";
  Require(!dupes && !unbound && !skipped && helpers > 0 && weighted > 0 &&
              anchors > 0,
          "Missing or ambiguous garment bindings");
}

// 先验证可复现的局部姿态和同名冲突，再检查完整原始资源集。
void Run(const Rom& rom) {
  const auto* song = rom.Find(45);
  Require(song && song->Choose(), "Missing PV045");
  auto timeline = ChartTimeline::Load(song->Choose()->path);
  MotionPlayer player(rom, *song, timeline, 0, "MIK");
  Require(player.Sample(10), "Missing PV045 motion");
  Controls(rom, player);
  SleeveContact(rom);
  PositionConstraint(rom);
  Gloves(rom, player);
  FootBindings(rom, player);
  GarmentExtremes(rom, player);
  SharedCollar(rom, player);
  AnchorCheck(rom, player, "mikitm001", "n_skirt_", 13);
  AnchorCheck(rom, player, "rinitm032", "n_jacket_", 12);
  AnchorCheck(rom, player, "lenitm018", "n_long_", 21);
  Scan(rom, player);
}
}  // namespace

// 唯一参数是解包的 ROM 目录，缺失资源或姿态不符时返回失败。
int main(int argc, char** argv) {
  if (argc != 2)
    return 2;
  try {
    Run(Rom::Open(argv[1]));
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
