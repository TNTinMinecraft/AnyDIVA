#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "debug/rig_debug.h"
#include "physics/physics_skin.h"
#include "physics/solver_internal.h"
#include "physics/wind.h"
#include "resources/archive.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::rig {
namespace {
// 发布构建同样保留所有断言。
void Check(bool passed, const char* message) {
  if (!passed)
    throw std::runtime_error(message);
}

// 不能只检查发梢。OPD 切换后衣料骨或布点发生非有限值也应失败。
void CheckFinite(const PhysicsPose& skin) {
  Check(!skin.empty(), "Missing physical pose");
  for (const auto& bone : skin)
    for (float value : bone.second)
      Check(std::isfinite(value), "Non-finite skin matrix");
}
}  // namespace

struct OsageFixture {
  Physics physics;

  // 无脚本跟随、换位或快照恢复的独立链，预测输入必须原样继承上一拍终点。
  // 除了检查最后写出的端点，还要检查进入约束之前是否人为注入过身体位移。
  static void CheckInputs(const ActorRig& actor, std::vector<Vec>& previous,
                          int nodes) {
    const auto& sim = *actor.Physics().impl_;
    Check(sim.runtime_step, "Expected a live step");
    std::vector<Vec> next;
    for (const auto& chain : sim.chains) {
      if (chain.external != "c_fhair_l_osg" &&
          chain.external != "c_fhair_r_osg")
        continue;
      Check(!chain.settings.route.Combined() && !chain.recorded,
            "Expected a staged strand");
      for (std::size_t j = 0; j < chain.nodes.size(); ++j) {
        const auto i = chain.first + j;
        const Vec input = sim.scratch.at(i).input_tip;
        const auto& particle = sim.current.particles.at(i);
        if (!previous.empty())
          Check(Length2(input - previous.at(next.size())) == 0.f,
                "Staged solver moved the previous endpoint");
        Check(Length(particle.tip - input - particle.velocity) < 1.e-6f,
              "Staged velocity is not the one-step position difference");
        next.push_back(particle.tip);
      }
    }
    Check(next.size() == static_cast<std::size_t>(2 * nodes),
          "Missing staged strand endpoints");
    previous.swap(next);
  }

  // 读取首组外力的波形时钟。每次提交后该值是留给下一步的相位。
  static float ForceAge(const Physics& physics) {
    const auto& channel = physics.impl_->current.external.channels.front();
    Check(channel.current.active, "Missing first force channel");
    return channel.phase_age;
  }

  // 单节、无碰撞合并槽。用公开采样接口推进，只读取内部时钟与缓存作断言。
  OsageFixture() {
    physics.impl_ = std::make_unique<Physics::Impl>();
    auto& sim = *physics.impl_;
    sim.objects.resize(1);
    sim.levels = {{0}};
    sim.hair_levels = sim.levels;
    sim.hair_roots = {0};
    auto& c = sim.chains.emplace_back();
    c.head = true;
    c.anchor = "j_kao_wj";
    c.follow_group = OsageMotion::Follow::kHair;
    c.reference = c.frame = c.local = Identity();
    c.settings.air = .6f;
    c.settings.cancel = -1.f;
    c.settings.friction = 1.f;
    c.settings.force = .03f;
    auto& node = c.nodes.emplace_back();
    node.rotation = node.inv = Identity();
    node.name = "strand";
    node.span = .06f;
    node.mass = node.weight = 1.f;
    node.radius = .01f;
    node.limits = solver::kFreeHinge;
    sim.scratch.resize(1);
    sim.ClearState();
  }

  // frame 以 60 Hz 动作帧计，ratio 是引擎提供的本次倍率。两者不能相互代替。
  PhysicsPose Sample(double frame, float ratio, float x = 0.f) {
    PhysicsPose skin;
    physics.Sample(frame / 60., skin, Translate({x, 0, 0}), {}, {}, nullptr, {},
                   ratio);
    CheckFinite(skin);
    return skin;
  }

  // 同一整数帧内要响应新的跟随值。一次跨过两次换段只取最后一次，不重复提交。
  void StepEvents() {
    auto& sim = *physics.impl_;
    sim.hair_entries.emplace(3, Physics::Impl::HairEntry{2.5 / 60.});
    sim.hair_entries.emplace(7, Physics::Impl::HairEntry{6.5 / 60.});
    sim.hair_entries.emplace(8, Physics::Impl::HairEntry{8. / 60.});
    sim.follow_cues[2.5 / 60.] = {1.f, .5f};
    Sample(2.25, .25f);
    const auto follows = [&] {
      return sim.current.follow.values[OsageMotion::Follow::kHair];
    };
    Check(sim.runtime_step && sim.current.tick == 2 && sim.entry_tick < 0 &&
              follows() == 0,
          "Early fractional event");
    const auto old_tip = sim.current.particles.front().tip;
    Sample(2.75, .5f, .05f);
    Check(sim.current.tick == 2 && sim.entry_tick == 3 && follows() == 1 &&
              !sim.HairRebased() && sim.ClockSeconds() == 2.75 / 60.,
          "Lost sub-frame follow or motion entry");
    Check(sim.current.particles.front().tip.x - old_tip.x > .04f,
          "Follow did not move the particle with the anchor");
    Sample(2.875, .125f, .05f);
    Check(sim.entry_tick < 0 && !sim.HairRebased(), "Repeated sub-frame event");
    Sample(8.25, 1.5f, .05f);
    Check(sim.entry_tick == 8 && sim.current.tick == 8 && !sim.HairRebased(),
          "Skipped entries or false reappearance on a slow update");
    physics.HideRuntime();
    Sample(9.25, 1.f, .05f);
    Check(sim.HairRebased(), "Lost recovery after unavailable pose");
    Sample(9.5, .25f, .05f);
    Check(!sim.HairRebased(), "Recovery repeated on next sub-frame");
    Check(sim.saved.empty(), "Real-time update saved a fixed checkpoint");
  }

  // 先建立固定检查点，再让实时时钟跨过下一处检查点。回跳和主动切回
  // 固定步各重演一次，必须与未进入实时模式时的结果完全相同。
  void Checkpoints() {
    const auto fixed = Sample(125, 0);
    auto& sim = *physics.impl_;
    Check(sim.saved.contains(120), "Missing fixed-step checkpoint");
    const auto previous = sim.saved.at(120).particles.front().tip;
    Sample(240.25, 1.75f, .03f);
    Check(!sim.saved.contains(240) &&
              Length2(sim.saved.at(120).particles.front().tip - previous) == 0,
          "Real-time update changed the fixed checkpoints");
    Check(Sample(125, 1.25f) == fixed && !sim.runtime_step,
          "Backward seek inherited the previous real-time state");
    Sample(125.25, .25f, .03f);
    Check(Sample(126, 0) == OsageFixture{}.Sample(126, 0) && !sim.runtime_step,
          "Fixed playback continued from a real-time particle");
  }

  // 连续播放中允许亚毫秒时钟回退，但超过窗口必须清除实时状态，
  // 这样可以同时覆盖 OSG 和 CLS 的公共 Physics 入口。
  void ClockJitter() {
    Sample(30., 1.f);
    auto& sim = *physics.impl_;
    const auto state = sim.current.particles.front();
    Sample(30. - .0005 * 60., 1.f);
    Check(sim.runtime_step && sim.current.tick == 30 &&
              Length2(sim.current.particles.front().tip - state.tip) == 0,
          "Sub-millisecond clock rewind reset runtime cloth");
    Sample(30. - .002 * 60., 1.f);
    Check(!sim.runtime_step, "Large clock rewind kept runtime state");
  }

  // 两列挂点、一行自由点。显式打开风系数，避免依赖某件装备的 SKP 参数。
  solver::Grid& AddSheet() {
    auto& sheet = physics.impl_->sheets.emplace_back();
    sheet.width = 2;
    sheet.drawn = {{-.1f, 1, 0}, {.1f, 1, 0}, {-.1f, .8f, 0}, {.1f, .8f, 0}};
    sheet.anchors = {{{"left", 1, Identity()}}, {{"right", 1, Identity()}}};
    sheet.settings.hinge_y = sheet.settings.hinge_z = solver::kPi;
    sheet.settings.wind = 1.f;
    sheet.Prepare("wind/");
    return sheet;
  }

  // 角色风为零时发链应与无风一致。布片从初始化松弛阶段起始终取舞台风。
  void WindChannels() {
    auto& sim = *physics.impl_;
    AddSheet();
    sim.chains.front().settings.wind = 1.f;
    struct Result {
      float initial, cloth, hair;
    };
    const auto play = [&](float speed, float scale, float ratio) {
      sim.Reset();
      PhysicsFrame frame;
      frame.wind = {0, 0, speed};
      frame.wind_scale = scale;
      physics.Sample(0., frame, {}, ratio);
      const float initial = sim.current.grids.front().p.back().z;
      frame.skin.clear();
      physics.Sample(1. / 60., frame, {}, ratio);
      return Result{initial, sim.current.grids.front().p.back().z,
                    sim.current.particles.front().tip.z};
    };
    for (float ratio : {0.f, 1.f}) {
      const auto calm = play(0.f, 1.f, ratio);
      const auto muted = play(.6f, 0.f, ratio);
      const auto full = play(.6f, 1.f, ratio);
      Check(muted.initial == full.initial && full.initial > calm.initial &&
                muted.cloth == full.cloth && full.cloth > calm.cloth,
            "Actor WIND affected cloth settling or ordinary updates");
      Check(muted.hair == calm.hair && full.hair > calm.hair,
            "Actor WIND was not isolated from ordinary cloth updates");
    }
    // 跨过两个历史步，角色倍率和舞台风都应取当时的值。
    play(.6f, 0.f, 0.f);
    PhysicsFrame pose;
    pose.wind = {0, 0, .2f};
    physics.Sample(2. / 60., pose);
    const auto expected = pose.skin;
    sim.Reset();
    pose.skin.clear();
    physics.Sample(2. / 60., pose, [](double, PhysicsFrame& history) {
      history.wind = {0, 0, .6f};
      history.wind_scale = 0.f;
      return true;
    });
    Check(pose.skin == expected, "Wind changed after seeking through two steps");
  }

  // 零步长只观察挂点补偿。两个通道独立，外衣倍率允许大于 1，其他槽保持广播值。
  void ClothFollow() {
    using Follow = OsageMotion::Follow;
    auto& sim = *physics.impl_;
    auto& sheet = AddSheet();
    sim.follow_cues[0.] = {.25f, 1.5f};
    sim.step_cues[0.] = 0.f;
    const auto delta = [&](Follow::Group group) {
      sheet.follow_group = group;
      sim.Reset();
      Sample(0., 1.f);
      const float x = sim.current.grids.front().p.back().x;
      Sample(1., 1.f, .08f);
      return sim.current.grids.front().p.back().x - x;
    };
    Check(std::abs(delta(Follow::kHair) - .02f) < 1.e-6f &&
              std::abs(delta(Follow::kOuter) - .12f) < 1.e-6f &&
              delta(Follow::kOther) == 0,
          "OSAGE_MV_CCL ignored the cloth's equipment group");
  }

  // 关节驱动的碰撞体在同一播放时刻也可能发生变化。检查实际用于接触的表，
  // 不能用 Inspect 验证，因为它会从显示姿态重新生成一份调试几何。
  void DisplayInputs() {
    auto& sim = *physics.impl_;
    sim.has_display_chains = true;
    sim.body_joints.emplace("socket", Identity());
    auto& first = sim.stages["first"];
    auto& second = sim.stages["second"];
    first.attached.bodies.push_back({1, "socket", {}, {}, {}, .1f, 1.f});
    second.attached.bodies = first.attached.bodies;
    sim.cues[0.] = &first;
    sim.cues[2. / 60.] = &second;
    auto draw = [&](double frame, float x, float ratio, solver::Stage& expected,
                    const Physics::History& history = {}) {
      PhysicsPose skin, joints{{"socket", Translate({x, 0, 0})}};
      physics.Sample(frame / 60., skin, Identity(), {}, history, &joints, {},
                     ratio);
      Check(sim.stage == &expected && expected.attached.shapes.size() == 1 &&
                expected.attached.shapes.front().a.x == x,
            "Stale display collision pose");
    };
    draw(1, 3, 1, first);
    const auto prior = sim.current.particles.front().tip;
    draw(1, 4, 1, first);
    Check(Length2(sim.current.particles.front().tip - prior) == 0,
          "Same-time redraw advanced a particle");
    draw(3, 5, 2, second);
    const auto history = [](double, PhysicsFrame& pose) {
      pose.joints["socket"] = Translate({9, 0, 0});
      return true;
    };
    draw(.5, 6, 0, first, history);
    // 第 2 步已切场，显示的第 1.5 帧仍属旧舞台。整步重绘随后应重新选择第 2 步。
    draw(1.5, 7, 0, first, history);
    Check(sim.current.tick == 2, "Missing right-hand physics step");
    draw(2, 8, 0, second, history);
  }

  // PV241 的 0x4F 在动作第 481 帧启用 0 号碰撞组，第 686 帧撤销。
  // 同一显示时刻换动作帧时应立即切换，不得把显示选择带到下一次积分。
  void DisplayCollisionKey(const Rom& rom) {
    auto& sim = *physics.impl_;
    auto& base = sim.stages["base"];
    auto& special = sim.stages["special"];
    sim.cues[0.] = &base;
    sim.motion_stages[0] = &special;
    auto& preset = sim.presets["motion"];
    preset.motion = OsageMotion::Load(rom, "PV241", 5133);
    preset.tracks.resize(sim.objects.size());
    preset.ready = true;
    Sample(1, 1);
    const auto redraw = [&](double frame, solver::Stage& expected) {
      const MotionLayer layer{"motion", frame, 1, 700, 5133, "PV241"};
      PhysicsPose skin;
      physics.Sample(1. / 60., skin, Identity(), {}, {}, nullptr, {&layer, 1});
      Check(sim.stage == &expected, "Stale MOTHEAD display collision stage");
    };
    redraw(481, special);
    redraw(686, base);
    redraw(481, special);
    Sample(2, 1);
    Check(sim.stage == &base, "Display collision override escaped into Tick");
  }
};

namespace {
// 使用真实演员测低帧率跨换段与高帧率同帧再推进。物理时刻不靠截图帧率推测。
void CheckActor(const Rom& rom) {
  const auto* source = rom.Find(266);
  const auto* chart = source ? source->Choose() : nullptr;
  Check(chart, "Missing PV266 chart");
  const auto song = source->ForChart(*chart);
  const auto timeline = ChartTimeline::Load(chart->path);
  const auto outfit = ResolveCast(song, LoadWardrobe({}, rom.root), "").at(0);
  WindTrack wind(rom, song, timeline);
  StageScene stage;
  ModelLoader loader(rom, stage);
  std::vector<Part> parts;
  ActorRig actor(0, outfit, loader, parts, rom, song, timeline, wind);
  auto sample = [&](double frame, float ratio) {
    actor.Sample(frame / 60., ratio);
    Check(actor.PoseValid(), "Missing motion pose");
    CheckFinite(actor.Pose().skin);
    HairReport hair;
    actor.Physics().InspectHair(hair);
    Check(!hair.links.empty(), "Missing non-recorded hair");
    for (const auto& link : hair.links)
      Check(std::isfinite(Length2(link.end)) && std::isfinite(link.speed),
            "Non-finite runtime hair state");
    return hair;
  };

  // 第 10、20 帧各重选一次同名动作。让时钟倍率故意不同于脚本间隔，
  // 首组外力自零帧生效，换段时以当前动作帧重装，其余时间逐次累加 M。
  struct Step {
    double frame;
    float ratio;
    bool restore;
  };

  constexpr Step kSteps[] = {{0., 1.f, true},      {1., 1.25f, false},
                             {9.25, 1.75f, false}, {11.5, 2.f, true},
                             {11.75, .25f, false}, {19., 1.5f, false},
                             {21.5, 1.875f, true}, {21.875, .375f, false}};
  float age = 0.f;
  float frame = 0.f;
  for (const auto& step : kSteps) {
    const auto hair = sample(step.frame, step.ratio);
    Check(hair.tick == static_cast<int>(step.frame) &&
              hair.snapshot == step.restore && hair.remapped == step.restore,
          "Motion entry lost or restored twice");
    const auto actual = static_cast<float>(actor.Pose().layers.front().frame);
    if (step.restore) {
      frame = age = actual;
    } else {
      frame += step.ratio;
      Check(actual == frame, "Subframe motion did not accumulate clock M");
    }
    // MOT 正累积实测 M 时，暂停重取同一时刻必须同时保留关节、蒙皮和相位。
    const auto skin = actor.Pose().skin;
    sample(step.frame, 0.f);
    Check(actor.Pose().skin == skin &&
              actor.Pose().layers.front().frame == actual,
          "Paused view resampled the live pose on the fixed clock");
    // 音频墙钟在相邻呈现之间可能回退几十微秒。这个微小回退不能把
    // 实时入口切回固定步，否则发束、衣料和相机都会出现一个离散跳变。
    const auto live_skin = actor.Pose().skin;
    const auto live_frame = actor.Pose().layers.front().frame;
    actor.Sample(step.frame / 60. - 5.e-5, step.ratio);
    Check(actor.Pose().skin == live_skin &&
              actor.Pose().layers.front().frame == live_frame,
          "Small runtime clock rewind changed the live pose");
    age += step.ratio;
    Check(OsageFixture::ForceAge(actor.Physics()) == age,
          "Force phase advanced by a script interval or an extra tick");
  }

  // 向前的小于 1 ms 采样仍须重新求值。只允许向后的同帧抖动复用姿态，
  // 否则高刷新率下服装、发束和相机会在下一次较大步进时一起跳动。
  actor.ResetPhysics();
  sample(0., 1.f);
  const auto before_forward = actor.Pose().skin;
  actor.Sample(0.0005, 1.f);
  Check(actor.Pose().skin != before_forward,
        "Forward sub-millisecond sample was swallowed");

  // 音频时钟可能在连续播放中回退一个以上的毫秒。显式定位会先调用
  // ResetPhysics，因此短回退必须继续复用实时姿态而不能重建衣料锚点。
  const auto before_rewind = actor.Pose().skin;
  actor.Sample(0.0005 - 0.010, 0.f);
  Check(actor.Pose().skin == before_rewind,
        "Short runtime rewind rebuilt the garment state");

  // 冷启动固定步、实时接续、携带实时时钟回跳。最终的整套皮肤矩阵必须一致。
  actor.ResetPhysics();
  sample(62., 0);
  const auto pose = actor.Pose().skin;
  sample(62.25, .25f);
  sample(65., 1.75f);
  sample(62., .25f);
  Check(pose == actor.Pose().skin, "Actor rewind mismatch");
}

// 对同一动作做有无指令 62 的双路回放。显示和调试挂点一起平移，求解器保留
// 原始运动根。这两次修正之间没有新动作，不能靠切场恢复来掩盖错误的速度。
void CheckDisplayAdjustment(const Rom& rom) {
  const auto* source = rom.Find(81);
  const auto* chart = source ? source->Choose() : nullptr;
  Check(chart, "Missing position adjustment chart");
  const auto song = source->ForChart(*chart);
  auto script = DscScript::Load(chart->path);
  const auto timeline = ChartTimeline::Project(script);
  std::erase_if(script.commands, [](const auto& cmd) { return cmd.op == 62; });
  const auto plain = ChartTimeline::Project(std::move(script));
  WindTrack wind(rom, song, timeline);
  StageScene scene;
  ModelLoader loader(rom, scene);
  std::vector<Part> parts;
  ActorRig shown(0, "MIK:078", loader, parts, rom, song, timeline, wind);
  ActorRig control(0, "MIK:078", loader, parts, rom, song, plain, wind);
  const auto compare = [&](double dsc, float ratio, float shift) {
    const double seconds = dsc - timeline.music_start;
    shown.Sample(seconds, ratio);
    control.Sample(seconds, ratio);
    Check(shown.PoseValid() && control.PoseValid(), "Missing adjustment pose");
    const Vec offset{shift, 0, 0};
    const auto matches = [&](Vec a, Vec b) {
      return Length(a - b - offset) < .00002f;
    };
    Check(matches(Pos(shown.Pose().model), Pos(control.Pose().model)),
          "Display matrix lost world-space adjustment");
    RigFrame view, base;
    shown.Inspect(view, true);
    control.Inspect(base, true);
    const auto& links = view.physics.links;
    Check(!links.empty() && links.size() == base.physics.links.size(),
          "Missing attachment chains");
    for (std::size_t i = 0; i < links.size(); ++i) {
      const auto& other = base.physics.links[i];
      Check(matches(links[i].a, other.a) && matches(links[i].b, other.b) &&
                links[i].contact == other.contact,
            "Display adjustment changed integration or contact");
    }
    const auto& bodies = view.physics.bodies;
    Check(!bodies.empty() && bodies.size() == base.physics.bodies.size(),
          "Missing collision proxies");
    for (std::size_t i = 0; i < bodies.size(); ++i) {
      if (!bodies[i].stage)
        Check(matches(bodies[i].a, base.physics.bodies[i].a),
              "Body debug overlay lost display offset");
    }
  };
  compare(76.351563, 1.f, 0.f);
  compare(76.367102, .93234f, -.5f);
  compare(76.367102, 0.f, -.5f);  // 暂停重绘不得重复添加偏移。
  for (int i = 1; i <= 39; ++i)
    compare(76.367102 + i / 60., 1.f, -.5f);
  compare(77.032760, .93948f, -.5f);
  compare(77.048868, .96648f, 0.f);
  shown.ResetPhysics();
  control.ResetPhysics();
  compare(76.5, 0.f, -.5f);  // 从冷启动按固定步定位，覆盖历史补算。
}

// 比较连续播放的每基准步位移，消掉呈现间隔本身的长短。
// 只看连续动作内的发尾，不能把正常的整人换位计为发梢抖动。
struct StrandSpeed {
  Vec point{}, velocity{};
  int samples{};
  float sum{}, peak{}, overlap{};

  void Observe(const HairReport::Link& link, float ratio) {
    const Vec next = (link.end - point) / ratio;
    if (samples >= 2) {
      const float change = Length(next - velocity) * 1000.f;
      Check(std::isfinite(change), "Non-finite strand velocity");
      peak = std::max(peak, change);
      sum += change;
    }
    overlap = std::max(overlap, link.body * 1000.f);
    point = link.end;
    velocity = next;
    ++samples;
  }
};

// 均匀步检查速度稳定性。人为长短交替仅作时序压力测试，不能要求原版本身
// 也满足人造的匀速指标。两种时序都逐节检查积分起点和反馈速度。
void CheckStagedTravel(const Rom& rom, int pv, int first_frame, int last_frame,
                       int nodes, float mean_limit, float peak_limit,
                       bool stress) {
  constexpr std::array<double, 8> kIntervals{.62,  1.48, .87, 1.03,
                                             1.29, .71,  .71, 1.29};
  constexpr std::array<std::string_view, 2> kNames{"c_fhair_l_osg",
                                                   "c_fhair_r_osg"};
  const auto* source = rom.Find(pv);
  const auto* chart = source ? source->Choose() : nullptr;
  Check(chart, "Missing staged travel chart");
  const auto song = source->ForChart(*chart);
  const auto timeline = ChartTimeline::Load(chart->path);
  const auto outfit = ResolveCast(song, LoadWardrobe({}, rom.root), "").at(0);
  WindTrack wind(rom, song, timeline);
  StageScene stage;
  ModelLoader loader(rom, stage);
  std::vector<Part> parts;
  ActorRig actor(0, outfit, loader, parts, rom, song, timeline, wind);
  // 原版末次限长会留下少量真实重叠。用关闭本地修正的独立演算作对照，
  // 检查有无额外的二次投影或碰撞丢失，不能以硬推到 1 mm 内作为通过标准。
  std::vector<Part> reference_parts;
  ActorRig reference(0, outfit, loader, reference_parts, rom, song, timeline,
                     wind);
  reference.SetRawOsage(true);
  HairReport original;
  std::array<StrandSpeed, 2> speeds;
  std::vector<Vec> previous;
  HairReport hair;
  double frame = 0.;
  for (int i = 0; frame <= last_frame; ++i) {
    const float ratio =
        stress ? static_cast<float>(kIntervals[i % kIntervals.size()]) : 1.f;
    actor.Sample(frame / 60., i == 0 ? 0.f : ratio);
    reference.Sample(frame / 60., i == 0 ? 0.f : ratio);
    if (frame >= first_frame) {
      Check(actor.PoseValid(), "Missing staged travel pose");
      actor.Physics().InspectHair(hair);
      Check(!hair.snapshot && !hair.remapped, "Unexpected travel cut");
      OsageFixture::CheckInputs(actor, previous, nodes);
      reference.Physics().InspectHair(original);
      Check(original.links.size() == hair.links.size(),
            "Mismatched live chains");
      for (std::size_t j = 0; j < hair.links.size(); ++j) {
        const auto& point = hair.links[j];
        if (point.strand != kNames[0] && point.strand != kNames[1])
          continue;
        const auto& baseline = original.links[j];
        Check(point.strand == baseline.strand &&
                  point.index == baseline.index &&
                  Length(point.end - baseline.end) < 1.e-6f &&
                  std::abs(point.body - baseline.body) < 1.e-6f,
              "Extra correction after staged contact");
      }
      for (const auto& link : hair.links) {
        if (link.index + 1 != link.count)
          continue;
        for (std::size_t side = 0; side < kNames.size(); ++side) {
          if (link.strand == kNames[side]) {
            Check(link.count == nodes, "Unexpected staged chain length");
            speeds[side].Observe(link, ratio);
          }
        }
      }
    }
    frame += stress ? kIntervals[(i + 1) % kIntervals.size()] : 1.;
  }
  for (const auto& side : speeds) {
    Check(side.samples >= last_frame - first_frame - 1,
          "Missing staged strand samples");
    const float mean = side.sum / (side.samples - 2);
    std::cout << "PV" << pv << (stress ? " stress" : " steady")
              << " staged samples=" << side.samples << " mean_dv_mm=" << mean
              << " peak_dv_mm=" << side.peak << " overlap_mm=" << side.overlap
              << '\n';
    if (!stress)
      Check(mean <= mean_limit && side.peak <= peak_limit,
            "Steady playback shook staged strand");
    Check(std::isfinite(side.overlap), "Invalid staged contact");
  }
}

// LUKITM001 的 19 个 OSG 点和 176 个 CLS 点在同一套录制中。验证切回实时
// 解算时所有矩阵有限，回到同一动作局部帧时记录仍可精确重读。
void CheckCloth(const Rom& rom) {
  const auto data =
      ArchiveRead(rom.Local("objset/lukitm001.farc"), "lukitm001_obj.bin");
  physics_detail::SkinReader member({"", data, 0});
  std::vector<SkinSource> objects;
  for (unsigned i = 0; i < member.U32(4); ++i)
    objects.push_back({member.Name(member.U32(20) + 4 * i), data, i});
  Physics sim;
  sim.Load(rom, objects);
  Check(sim.NodeCount() == 19 && sim.SheetCount() == 1,
        "Missing skirt fixture");
  std::vector<MotionLayer> layers{{"CMN_MCA00_50_10", 4.5, 1, 23, 123, "CMN"}};
  auto sample = [&](double frame, float ratio, bool opd) {
    PhysicsFrame pose;
    if (opd)
      pose.layers = layers;
    sim.Sample(frame / 60., pose.skin, pose.model, {}, {}, nullptr, pose.layers,
               ratio);
    CheckFinite(pose.skin);
    PhysicsReport report;
    sim.Inspect(pose, report);
    Check(report.points.size() == 176, "Incomplete cloth sheet");
    for (Vec point : report.points)
      Check(std::isfinite(Length2(point)), "Non-finite cloth point");
    Check(
        sim.RecordedCount() == (opd ? sim.SheetCount() + sim.ChainCount() : 0),
        "Recorded and real-time chains out of sync");
    return pose.skin;
  };
  const auto reference = sample(0, 1, true);
  layers.front().frame = 8.5;
  Check(sample(.25, .25f, true) != reference, "OPD pose frozen within a frame");
  for (int i = 1; i < 10; ++i)
    sample(i, 1, false);
  layers.front().frame = 4.5;
  Check(sample(12.5, 2.5f, true) == reference,
        "Recorded pose changed after live cloth");
  sample(12.5, 0, false);
  Check(sample(12.5, 0, true) == reference,
        "Same-time redraw did not restore recorded tracks");
}

// CLS 必须使用实际墙钟倍率。用同一 PV 的 60 Hz 和 120 Hz 连续采样，
// 只比较最终布点，不要求两条离散轨迹逐点相同。缺少倍率时误差会达到厘米级。
void CheckClothRate(const Rom& rom) {
  const auto* source = rom.Find(208);
  Check(source && source->Choose(), "Missing PV208 cloth chart");
  const auto chart = source->Choose();
  const auto song = source->ForChart(*chart);
  const auto timeline = ChartTimeline::Load(chart->path);
  const auto outfit = ResolveCast(song, LoadWardrobe({}, rom.root), "").at(0);
  StageScene first_scene, second_scene;
  ModelLoader first_loader(rom, first_scene), second_loader(rom, second_scene);
  std::vector<Part> first_parts, second_parts;
  WindTrack wind(rom, song, timeline);
  ActorRig first(0, outfit, first_loader, first_parts, rom, song, timeline,
                 wind);
  ActorRig second(0, outfit, second_loader, second_parts, rom, song, timeline,
                  wind);
  first.Sample(0, 1.f);
  second.Sample(0, 1.f);
  for (int i = 1; i <= 120; ++i)
    first.Sample(i / 60., 1.f);
  for (int i = 1; i <= 240; ++i)
    second.Sample(i / 120., .5f);
  PhysicsReport a, b;
  first.Physics().Inspect(first.Pose(), a);
  second.Physics().Inspect(second.Pose(), b);
  Check(a.sheets.size() == 1 && a.points.size() == b.points.size(),
        "Missing PV208 live cloth points");
  float peak = 0;
  for (std::size_t i = 0; i < a.points.size(); ++i)
    peak = std::max(peak, Length(a.points[i] - b.points[i]));
  Check(peak < .002f, "CLS frame-rate step diverged");
}

}  // namespace
}  // namespace anydiva::rig

// 无参数仅检查解算时钟，提供 ROM 根目录后检查真实演员与服装。
int main(int argc, char** argv) {
  try {
    using namespace anydiva::rig;
    OsageFixture{}.StepEvents();
    OsageFixture{}.Checkpoints();
    OsageFixture{}.ClockJitter();
    OsageFixture{}.WindChannels();
    OsageFixture{}.ClothFollow();
    OsageFixture{}.DisplayInputs();
    if (argc > 1) {
      const auto rom = anydiva::Rom::Open(argv[1]);
      OsageFixture{}.DisplayCollisionKey(rom);
      CheckActor(rom);
      CheckDisplayAdjustment(rom);
      for (bool stress : {false, true}) {
        CheckStagedTravel(rom, 81, 3450, 3671, 5, .8f, 2.5f, stress);
        CheckStagedTravel(rom, 253, 3240, 3420, 8, 5.f, 20.f, stress);
      }
      CheckCloth(rom);
      CheckClothRate(rom);
    }
    std::cout << "Runtime clock passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
