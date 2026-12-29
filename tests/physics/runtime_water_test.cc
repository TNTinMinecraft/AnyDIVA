#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "physics/hair_constraints.h"
#include "physics/osage_rotation.h"
#include "physics/solver_internal.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::rig {
namespace {
constexpr std::array<int, 7> kCuts = {4724, 6738, 6762, 6808, 6830, 7040, 7180};
constexpr std::array<std::string_view, 2> kTails = {"c_tail_l_osg",
                                                    "c_tail_r_osg"};
// ft_live 的两段采样中主骨 +X 端点与粒子的最大差为 0.01681 mm。
// 复用原始模式的 0.05 mm 容差，涵盖蒙皮逆绑定与模型空间往返的浮点误差。
constexpr float kTipToleranceMm = .05f;

// 不能因发布构建关闭 assert 而跳过 ROM 或实机路径检查。
void Check(bool ok, const char* detail) {
  if (!ok)
    throw std::runtime_error(detail);
}

struct Sample {
  std::array<Vec, 2> display, particle;
  std::array<std::array<Vec, 20>, 2> local{};
  float overlap_mm = 0;
  float incoming_mm = 0;
  float speed_mm = 0;
  float skin_error_mm = 0;
};

// 脚本换段时角色会平移并转头。比较头部局部端点，单位毫米。
float TipDelta(const std::array<Vec, 2>& a, const std::array<Vec, 2>& b) {
  return 1000.f * std::max(Length(a[0] - b[0]), Length(a[1] - b[1]));
}
}  // namespace

struct OsageFixture {
  // 取 ft_live/run219b/trees-105.013.json 的 3022/4724000 局部粒子。
  // 五条依附链都从父裙片预测姿态出发。若提前使用父链碰撞后的姿态，
  // 第二片第三节会偏约 9.6 mm，第四片末端会偏约 6.5 mm。
  static void CheckSkirtChildren(const ActorRig& actor) {
    struct Reference {
      std::string_view chain;
      std::size_t node;
      Vec point;
    };

    constexpr Reference kReference[] = {
        {"c_cloth_01_osg", 3, {.337864161f, -.154282063f, -.127407283f}},
        {"c_cloth_02_osg", 3, {.033071615f, -.172338799f, -.195054829f}},
        {"c_cloth_03_osg", 4, {-.092790246f, -.194109991f, -.081856683f}},
        {"c_cloth_04_osg", 3, {-.050823387f, -.259190500f, -.018587768f}},
        {"c_cloth_05_osg", 2, {.041958500f, -.152561307f, .031239536f}},
    };
    const auto& sim = *actor.Physics().impl_;
    const auto key = physics_detail::MakeOsageKey(3022, 4724.f);
    float total = 0, peak = 0;
    for (const auto& expected : kReference) {
      const auto it = std::find_if(
          sim.chains.begin(), sim.chains.end(),
          [&](const auto& c) { return c.external == expected.chain; });
      Check(it != sim.chains.end() && it->parent >= 0 &&
                it->nodes.size() >= expected.node,
            "Missing dependent skirt chain");
      const auto index = it - sim.chains.begin();
      Check(sim.chains.at(sim.hair_roots.at(index)).has_children,
            "Parent chain lost its early-pose flag");
      auto snapshots = sim.prepared_hair.at(index);
      std::vector<physics_detail::OsageLocal> local(it->nodes.size());
      using Table = physics_detail::OsageSnapshots;
      Check(
          key &&
              snapshots.Request(*key, local.size()) == Table::Lookup::kMatch &&
              snapshots.Consume(local) == Table::Result::kSnapshot,
          "Missing dependent skirt snapshot");
      const float error =
          Length(local.at(expected.node - 1).point - expected.point) * 1000;
      total += error;
      peak = std::max(peak, error);
    }
    std::cout << "Dependent skirt snapshot mean/peak (mm) "
              << total / std::size(kReference) << "/" << peak << '\n';
    Check(total / std::size(kReference) < .8f && peak < 1.8f,
          "Dependent skirt anchor order differs from FT snapshots");
  }

  // ft_live/run219b/trees-105.013.json 的前裙链局部末点。只读取快照副本，
  // 保证预演与播放都使用 EXP 辅助挂点，不能把缺失的挂点静默回退到腰部。
  static void CheckSkirtAnchor(const ActorRig& actor) {
    const auto& sim = *actor.Physics().impl_;
    const auto key = physics_detail::MakeOsageKey(3022, 4724.f);
    for (std::size_t i = 0; i < sim.chains.size(); ++i) {
      const auto& c = sim.chains[i];
      if (c.external != "c_skirt_f_osg")
        continue;
      auto snapshots = sim.prepared_hair[i];
      std::array<physics_detail::OsageLocal, 2> local;
      using Table = physics_detail::OsageSnapshots;
      Check(
          key && c.nodes.size() == local.size() &&
              snapshots.Request(*key, local.size()) == Table::Lookup::kMatch &&
              snapshots.Consume(local) == Table::Result::kSnapshot,
          "Missing skirt snapshot");
      const Vec expected{-.081441335f, -.154509246f, -.011899918f};
      const float error_mm = Length(local.back().point - expected) * 1000;
      Check(error_mm < .05f, "Skirt anchor disagrees with FT capture");
      std::cout << "Skirt snapshot local error (mm) " << error_mm << '\n';
      return;
    }
    throw std::runtime_error("Missing skirt chain");
  }

  // 0x42 只调积分步长，不能改变 0x4B 的波形时钟。快照必须在进入新动作段时恢复。
  static float CheckSignals(const Physics::Impl& sim,
                            const solver::Frame& input, double frame,
                            float ratio) {
    const auto& state = sim.current;
    const auto& force = state.external;
    const auto& gravity = force.gravity_override.current;
    const float scale = frame >= 6634 && frame < 7180 ? 1.f : .3f;
    Check(std::abs(sim.StepScale(input) - scale) < 1.e-5f,
          "Unexpected 0x42 step multiplier");
    Check(gravity.active == (frame < 6634 || frame >= 7304),
          "Lost 0x4B enable transition");
    if (frame >= 618 && frame <= 768) {
      const double wave =
          std::sin((frame - 618) * .3 * (2. * std::numbers::pi) / 60.);
      Check(gravity.space == 0 &&
                std::abs(gravity.force.y + .005f * (1.f + wave)) < 1.e-6f,
            "Incorrect animated world gravity");
      Check(std::abs(force.gravity_override.phase_age - (frame - 618 + ratio)) <
                1.e-3,
            "Gravity phase used equipment time");
    }
    if (std::find(kCuts.begin(), kCuts.end(), frame) != kCuts.end())
      Check(state.snapshot && sim.entry_tick == frame,
            "Live cut missed its prepared snapshot");
    if (frame == 7304)
      Check(gravity.space == 0 && std::abs(gravity.force.y + .002f) < 1.e-6f,
            "0x4B did not resume independently of 0x42");
    return ratio * scale;
  }

  // 由真实起点和反馈速度核验步长。接触摩擦、速度限幅及首次装配预演均不可逆。
  static void CheckStep(const solver::Particle& p, const solver::Scratch& s,
                        float h) {
    if (s.hit || Length(p.velocity) >= OsageSpeedLimit(h) - 1.e-5f)
      return;
    Check(Length(p.tip - s.input_tip - p.velocity * h) < 1.e-6f,
          "Merged hair step did not apply 0x42 and actual frame ratio");
  }

  // 以当前躯干和舞台形状测量任一点的最大穿入，包含水下场景的盒体。
  static float Overlap(const solver::Chain& chain, const solver::Stage* stage,
                       Vec end, float radius) {
    float gap = Length(solver::DeepestContact(chain.settings, end, radius));
    if (stage) {
      gap = std::max(
          gap, Length(solver::DeepestContact(stage->attached, end, radius)));
      for (const auto& shape : stage->solids) {
        Vec delta{};
        if (shape.Correction(end, radius, delta))
          gap = std::max(gap, Length(delta));
      }
    }
    return gap * 1000.f;
  }

  // 从送给蒙皮的每节矩阵去掉绑定逆矩阵，沿局部 +X 走本帧段长重建显示端点。
  static Sample Capture(ActorRig& actor, double frame, float ratio,
                        const Sample* prior = nullptr) {
    Check(actor.Sample(frame / 60., ratio), "Actor hidden at tested frame");
    const auto& pose = actor.Pose();
    const auto& sim = *actor.Physics().impl_;
    const auto& state = sim.current;
    Check(actor.PoseValid() && sim.runtime_step && pose.layers.size() == 1,
          "Missing live PV219 layer");
    solver::Frame input{pose.skin, pose.model, pose.wind, &pose.joints,
                        pose.layers};
    const float h = CheckSignals(sim, input, frame, ratio);
    const auto anchor = sim.HeadFrame(input);
    const auto head = Inverse(anchor);
    Sample sample{};
    std::array<bool, 2> found{};
    for (const auto& c : sim.chains) {
      auto tail = std::find(kTails.begin(), kTails.end(), c.external);
      if (tail == kTails.end())
        continue;
      const auto side = tail - kTails.begin();
      found[side] = true;
      Check(!c.recorded && c.head && c.nodes.size() == 20 &&
                c.settings.route.Combined(),
            "Expected two real-time main tails");
      const auto& group = state.external.channels[side].current;
      Check(group.active && Length2(c.push - group.force) < 1.e-12f,
            "0x3E group did not reach its tail");
      if (frame >= 618 && frame <= 768)
        Check(group.space == 4 && c.gain == .95f && c.strength == .5f &&
                  Length2(c.push) > 0,
              "Wrong face-space force");
      if (frame == 6632 || frame == 6634 || frame == 7304) {
        const float expected = frame == 6632 ? .6f : frame == 7304 ? .8f : 0.f;
        Check(
            state.follow.Resolve(c.follow_group, c.settings.cancel) == expected,
            "Lost follow change on transfer");
      }
      const auto end = c.first + c.nodes.size() - 1;
      for (std::size_t k = c.first; k <= end; ++k) {
        if (sim.previous_runtime_seconds >= 0.)
          CheckStep(state.particles[k], sim.scratch[k], h);
        const auto j = k - c.first;
        const auto& link = sim.scratch[k];
        const auto& node = c.nodes[j];
        const float radius = node.radius;
        const auto bone =
            Mul(pose.model, Mul(pose.skin.at(node.name), Inverse(node.inv)));
        const Vec world = Pos(solver::Shifted(bone, link.span));
        const float error = 1000.f * Length(world - state.particles[k].tip);
        Check(error < kTipToleranceMm, "Skinning delayed a runtime hair node");
        sample.skin_error_mm = std::max(sample.skin_error_mm, error);
        sample.local[side][j] = TransformPoint(head, world);
        sample.overlap_mm =
            std::max(sample.overlap_mm, Overlap(c, sim.stage, world, radius));
        if (prior && state.snapshot) {
          const Vec held = TransformPoint(anchor, prior->local[side][j]);
          sample.incoming_mm =
              std::max(sample.incoming_mm, Overlap(c, sim.stage, held, radius));
        }
        const float speed = 1000.f * Length(state.particles[k].velocity);
        Check(std::isfinite(speed), "Non-finite hair velocity");
        sample.speed_mm = std::max(speed, sample.speed_mm);
      }
      sample.display[side] = sample.local[side].back();
      sample.particle[side] = TransformPoint(head, state.particles[end].tip);
    }
    Check(found[0] && found[1], "Missing main tail");
    Check(TipDelta(sample.display, sample.particle) < kTipToleranceMm,
          "Local pose diverged from simulated tail");
    return sample;
  }
};

namespace {
// 衔接期间同时看蒙皮矩阵和模拟数据，防止画面平滑掩盖真实粒子速度异常。
// 切段当步是快照重建，位移不除以时间。随后每次变化折算到 1/60 秒。
struct Window {
  float overlap_mm = 0;
  float incoming_mm = 0;
  float jump_mm = 0;
  float particle_mm = 0;
  float peak_12 = 0;
  float peak_36 = 0;
  float speed_mm = 0;
  float skin_error_mm = 0;
  int count = 0;

  // 入口可发生大幅快照换位，后续不得再从旧方向逐步补回这段位移。
  void Observe(const Sample& now, const Sample& prior, double age,
               float ratio) {
    const float delta = TipDelta(now.display, prior.display);
    const float motion = TipDelta(now.particle, prior.particle);
    Check(std::abs(delta - motion) < 2.f * kTipToleranceMm,
          "Displayed displacement diverged from the current simulation");
    if (age == 0) {
      incoming_mm = now.incoming_mm;
      jump_mm = delta;
      particle_mm = motion;
    } else {
      if (age <= 12)
        peak_12 = std::max(peak_12, delta / ratio);
      peak_36 = std::max(peak_36, delta / ratio);
    }
    overlap_mm = std::max(overlap_mm, now.overlap_mm);
    speed_mm = std::max(speed_mm, now.speed_mm);
    skin_error_mm = std::max(skin_error_mm, now.skin_error_mm);
    ++count;
  }
};

// 切段前先从上一次换景开始。用整帧或半帧推进，避免累加秒数时跨不过脚本边界。
bool Exercise(ActorRig& actor, int hz, bool raw) {
  actor.SetRawOsage(raw);
  actor.ResetPhysics();
  const float ratio = 60.f / hz;
  for (double t = 616; t <= 768; t += ratio)
    OsageFixture::Capture(actor, t, ratio);
  std::array<Window, kCuts.size()> windows{};
  auto replay = [&](int start, int end) {
    actor.ResetPhysics();
    Sample previous{};
    for (double t = start; t <= end; t += ratio) {
      const auto now = OsageFixture::Capture(actor, t, ratio, &previous);
      for (std::size_t i = 0; i < kCuts.size(); ++i) {
        const double age = t - kCuts[i];
        if (age < 0 || age > 36 || (i + 1 < kCuts.size() && t >= kCuts[i + 1]))
          continue;
        windows[i].Observe(now, previous, age, ratio);
      }
      previous = now;
    }
  };
  replay(4180, 4762);
  replay(6632, 7306);
  bool continuous = true;
  for (std::size_t i = 0; i < kCuts.size(); ++i) {
    const auto& w = windows[i];
    std::cout << "hz=" << hz << " raw=" << raw << " frame=" << kCuts[i]
              << " display_mm=" << w.jump_mm << " particle_mm=" << w.particle_mm
              << " post12_mm=" << w.peak_12 << " post36_mm=" << w.peak_36
              << " incoming_mm=" << w.incoming_mm
              << " overlap_mm=" << w.overlap_mm
              << " skin_error_mm=" << w.skin_error_mm
              << " peak_speed_mm=" << w.speed_mm << " samples=" << w.count
              << '\n';
    // 高速甩头和装备倍率变化的窗口单列，静止段还要检查原始速度。
    Check(w.count > 1, "Untested motion entry");
    // 6738 没有 osage_init，脚本请求也必须实际换位，不能以冻结整链通过一致性检查。
    if (kCuts[i] == 6738)
      Check(w.particle_mm > 20.f, "Script-only snapshot did not move the tail");
    if (kCuts[i] >= 6762 && kCuts[i] <= 6830)
      Check(w.speed_mm < 3.f, "Unstable physical velocity after cut");
    // 保留入口之后的相邻变化和接触检查。入口差由逐节蒙皮、粒子一致性约束。
    if (w.peak_36 >= 90.f || w.overlap_mm > 1.1f)
      continuous = false;
  }
  return continuous;
}

// 复用同一份只读动作和预演缓存，轨迹与实机时钟在每轮重建。
void Run(const Rom& rom, bool raw) {
  const auto* source = rom.Find(219);
  const auto* chart = source ? source->Choose() : nullptr;
  Check(chart, "Missing PV219 chart");
  const auto song = source->ForChart(*chart);
  const auto timeline = ChartTimeline::Load(chart->path);
  const WindTrack wind(rom, song, timeline);
  StageScene scene;
  ModelLoader loader(rom, scene);
  std::vector<Part> parts;
  ActorRig actor(0, "MIK:095", loader, parts, rom, song, timeline, wind);
  OsageFixture::CheckSkirtAnchor(actor);
  OsageFixture::CheckSkirtChildren(actor);
  bool continuous = true;
  for (int hz : {30, 60, 120})
    continuous &= Exercise(actor, hz, raw);
  Check(continuous, "Live cut introduced a visible tail discontinuity");
}
}  // namespace
}  // namespace anydiva::rig

// --raw 关闭本地补偿，和普通模式使用相同的写骨验收条件。
int main(int argc, char** argv) {
  try {
    if (argc != 2 && !(argc == 3 && std::string_view(argv[2]) == "--raw"))
      throw std::runtime_error("Usage: runtime_water_test ROM [--raw]");
    anydiva::rig::Run(anydiva::Rom::Open(argv[1]), argc == 3);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
