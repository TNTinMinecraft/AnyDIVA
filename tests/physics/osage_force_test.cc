#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>

#include "physics/solver_force.h"
#include "resources/rom.h"

namespace {
using namespace anydiva::rig;
using namespace anydiva::rig::solver;

// 同时拒绝 NaN 和越界，零容差用例检查单精度表达式的加法顺序。
void Expect(Vec actual, Vec expected, const char* cause,
            float tolerance = 2.e-7f) {
  const Vec error = actual - expected;
  if (!(std::abs(error.x) <= tolerance && std::abs(error.y) <= tolerance &&
        std::abs(error.z) <= tolerance)) {
    std::cerr << cause << " (" << actual.x << ", " << actual.y << ", "
              << actual.z << "), expected (" << expected.x << ", " << expected.y
              << ", " << expected.z << ")\n";
    throw std::runtime_error(cause);
  }
}

// 两个自由点从全局下标 1 开始。第 0 项属于别的链，不能用作本链锚点或速度参考。
struct Fixture {
  Chain chain{};
  std::array<Particle, 3> particles{};
  std::array<Scratch, 3> scratch{};

  Fixture() {
    chain.first = 1;
    chain.head = true;
    chain.nodes.resize(2);
    for (auto& node : chain.nodes) {
      node.span = 1;
      node.weight = 1;
      node.mass = 1;
      node.step = {1, 0, 0};
    }
    particles[0].tip = particles[0].velocity = {5, 6, 7};
    scratch[0].dv = {9, 8, 7};
  }
};

// 4E1844 按组派发。子组没有独立输入时继承整组结果，显式零输入也能覆盖。
void InheritedGroups() {
  OsageMotion::Playback state;
  for (int group : {0, 1, 3})
    state.channels[group].current = {2, {group + 1.f, 0, 0}, .8f, .5f, true};
  constexpr std::array<int, 13> kSource{0, 1,  -1, 3,  0,  1, 0,
                                        1, -1, 3,  -1, -1, -1};
  for (int i = 0; i < int(kSource.size()); ++i) {
    const auto value = state.Get(i);
    if (kSource[i] < 0) {
      if (value.active || value.gain != 1 || value.strength != 1)
        throw std::runtime_error("Unrelated group inherited hair force");
      continue;
    }
    if (!value.active || value.gain != .8f || value.strength != .5f)
      throw std::runtime_error("Inherited group lost a multiplier");
    Expect(value.force, {kSource[i] + 1.f, 0, 0}, "Wrong group source");
  }
  state.channels[4].current.active = true;
  Expect(state.Get(4).force, {}, "Explicit zero failed to override parent");
  Expect(state.Get(6).force, {1, 0, 0}, "Override leaked into sibling");
  if (state.channels[6].current.active || state.Get(-1).active ||
      state.Get(13).active)
    throw std::runtime_error("Temporary group mask changed event state");
}

// 4815F0 的首个自由点先乘 exf 次。零和大于一的 q 都是合法输入。
// 重新派发必须从角色事件重新计算，清除事件后不能沿用链上的旧值。
void DispatchLifetime() {
  Fixture f;
  OsageMotion::Playback state;
  auto& value = state.channels[0].current;
  value = {0, {1, 0, 0}, 0, .5f, true};
  state.gravity_override.current.active = true;
  auto step = [&] {
    DispatchChainForce(f.chain, state);
    AccumulateHairForces(f.chain, Identity(), {},
                         state.gravity_override.current, f.particles,
                         f.scratch);
  };
  f.chain.group = {6, 0};
  step();
  Expect(f.scratch[1].dv, {1, 0, 0}, "Zero q discarded the first node");
  Expect(f.scratch[2].dv, {}, "Zero q retained the second node");
  f.chain.group.start = 2;
  step();
  Expect(f.scratch[1].dv, {}, "Missing exf offset");
  value.gain = 1.5f;
  step();
  step();
  Expect(f.scratch[1].dv, {2.25f, 0, 0}, "Repeated dispatch changed exf");
  Expect(f.scratch[2].dv, {3.375f, 0, 0}, "Amplified q was capped");
  DispatchChainForce(f.chain, {});
  Expect(f.chain.push, {}, "Disabled event left a stale force");
  if (f.chain.gain != 1 || f.chain.strength != 1 || value.strength != .5f)
    throw std::runtime_error("Temporary force and event lifetime mixed");
}

// 以 forces/blend-example.csv 的两键构造独立轨道。第一键是世界空间，
// 第二键取腰骨，矩阵缺失时连同换轴一起跳过。两种倍率共享时间但过渡长度不同。
void BlendAndSpaces() {
  std::array<std::uint8_t, 224> data{};
  auto word = [&](int p, std::uint32_t x) {
    for (int i = 0; i < 4; ++i)
      data.at(p + i) = std::uint8_t(x >> (i * 8));
  };
  auto scalar = [&](int p, float x) {
    word(p, std::bit_cast<std::uint32_t>(x));
  };
  word(12, 16);
  word(16, 32);
  word(56, 64);
  word(64, 0x3e);
  word(72, 96);
  word(76, 0x3e);
  word(80, 1);
  word(84, 160);
  word(88, 0xffffffff);
  scalar(96 + 8, .002f);
  scalar(96 + 52, 1.f);
  scalar(96 + 56, .9f);
  word(160, 10);
  word(160 + 4, 5 << 8);
  scalar(160 + 8, .004f);
  scalar(160 + 52, .5f);
  scalar(160 + 56, .95f);
  word(160 + 60, 4);
  const auto motion = OsageMotion::Decode(data, 0);
  OsageMotion::Playback state;
  OsageMotion::Spaces spaces{};
  motion.Advance(state, 0, spaces);
  for (int age = 0; age <= 10; ++age) {
    motion.Advance(state, age + 1, spaces);
    const auto value = state.Get(4);
    const float t = (age + 1.f) / 11.f;
    const float gain = age < 4 ? .9f + .01f * (age + 1) : .95f;
    Expect({value.force.x, value.strength, value.gain},
           {.002f + .002f * t, 1.f - .5f * t, gain},
           "Inconsistent wave and gain transitions");
  }
  spaces[5] = Translate({1.f, 2.f, 3.f});
  motion.Advance(state, 11, spaces);
  Expect(state.Get(4).force, {0, 0, .004f}, "Incorrect waist transformation");
  // 用零目标检出 1e-6 容差内的微小残值。略早于该区间仍应处于过渡期。
  scalar(160 + 56, 0.f);
  const auto fading = OsageMotion::Decode(data, 0);
  if (!(fading.Sample(4, 4.999998).gain > 0) ||
      fading.Sample(4, 4.9999995).gain != 0)
    throw std::runtime_error("Sub-microframe gain transition did not finish");

  // 第一次装载时一次提交两条已到期事件，不应凭空求出中间帧的姿态。
  state = {};
  motion.Advance(state, 1.5, spaces, .25f);
  const auto& channel = state.channels[0];
  Expect(channel.previous.force, {}, "Unevaluated cue fabricated history");
  Expect(channel.current.force, {0, 0, .004f * 1.5f / 11},
         "Late event did not use fractional start");
  if (channel.phase_age != .75f || channel.blend_age != .75f)
    throw std::runtime_error("Two transitions advanced a shared clock twice");
  motion.Advance(state, 2, spaces, 0.f);
  Expect(channel.current.force, {0, 0, .004f * 1.75f / 11},
         "Age was replaced with the sampled motion frame");
  if (channel.phase_age != .75f || channel.blend_age != .75f)
    throw std::runtime_error("Frozen clock advanced");
}

// 18FB5FA0 的条件逐项验证。只改目标倍率、过渡时长和旧事件帧时保留两个时钟，
// 改动空间、波形、补偿、任一形状浮点值或当前动作时则重新计时。
void SignalWrap() {
  std::array<std::uint8_t, 224> data{};
  auto word = [&](int p, std::uint32_t x) {
    for (int i = 0; i < 4; ++i)
      data.at(p + i) = std::uint8_t(x >> (i * 8));
  };
  word(12, 16);
  word(16, 32);
  word(56, 64);
  word(64, 0x3e);
  word(72, 96);
  word(76, 0x3e);
  word(80, 20);
  word(84, 160);
  word(88, 0xffffffff);
  word(96, 10);
  word(96 + 52, std::bit_cast<std::uint32_t>(.9f));
  word(96 + 56, std::bit_cast<std::uint32_t>(.8f));
  word(96 + 60, 12);
  word(160, 1);
  word(160 + 52, std::bit_cast<std::uint32_t>(.5f));
  word(160 + 56, std::bit_cast<std::uint32_t>(.25f));
  OsageMotion::Spaces axes{};
  auto verify = [&](bool inherit, bool wrapped = true) {
    const auto motion = OsageMotion::Decode(data, 0);
    OsageMotion::Playback state;
    motion.Advance(state, 20, axes, 1.f);
    motion.Advance(state, 21, axes, 2.f);
    const auto& ch = state.channels[0];
    if (ch.blend_age != 1.f || ch.phase_age != 3.f)
      throw std::runtime_error("Completed transition did not stop aging");
    motion.Advance(state, 0, axes, 1.f, wrapped);
    if (ch.phase_age != (inherit ? 4.f : 1.f) ||
        ch.blend_age != (inherit ? 2.f : 1.f) ||
        ch.previous.strength != (wrapped ? .5f : 1.f))
      throw std::runtime_error("Incorrect oscillator wrap conditions");
  };
  verify(true);
  verify(false, false);
  for (int offset : {5, 6, 7}) {
    data[160 + offset] = 1;
    verify(false);
    data[160 + offset] = 0;
  }
  for (int offset = 8; offset <= 48; offset += 4) {
    word(160 + offset, std::bit_cast<std::uint32_t>(.125f));
    verify(false);
    word(160 + offset, 0);
  }

  // 4B 与 3E 使用同一提交机制，但不读取倍率尾部。真实回绕不清历史，
  // 直接换到相同参数的另一动作则必须清掉时钟与旧向量。
  word(64, 0x4b);
  word(76, 0x4b);
  for (int offset : {96, 160})
    word(offset + 8, std::bit_cast<std::uint32_t>(.01f));
  const auto first = OsageMotion::Decode(data, 0);
  OsageMotion::Playback state;
  first.Advance(state, 20, axes, 1.f);
  first.Advance(state, 21, axes, 2.f);
  first.Advance(state, 0, axes, 1.f, true);
  const auto& uniform = state.gravity_override;
  if (uniform.phase_age != 4.f || uniform.blend_age != 2.f ||
      uniform.previous.force.x != .01f || uniform.current.gain != 1.f)
    throw std::runtime_error("Uniform override lost wrap history");
  word(4, 1);
  word(8, 1);
  const auto changed = OsageMotion::Decode(data, 1);
  changed.Advance(state, 0, axes, 1.f, true);
  if (uniform.phase_age != 1.f || uniform.blend_age != 1.f ||
      uniform.previous.force.x != 0)
    throw std::runtime_error("Different motion inherited a uniform clock");
}

// 对照 forces/paired-example.csv。真实 3E 与 4B 同步生效，单位姿态和单位
// 重量下检查六帧、五个分支、每支两个节点。这里只核对离线算例，不假定实机装备。
void PairedEvents(const anydiva::Rom& rom) {
  const auto motion = OsageMotion::Load(rom, "PV219", 3022);
  const OsageGroups groups(rom);
  OsageMotion::Spaces spaces;
  spaces.fill(Identity());
  OsageMotion::Playback state;

  struct Sample {
    int frame;
    float x, gravity;
  };

  constexpr Sample kSamples[] = {{618, .0006f, -.005f},
                                 {619, .00060314161f, -.0051570535f},
                                 {643, .00067764579f, -.0085355341f},
                                 {668, .00075f, -.01f},
                                 {718, .00085980765f, -.0049999994f},
                                 {768, .0009f, 0.f}};

  struct Root {
    const char* name;
    int exf;
  };

  constexpr Root kRoots[] = {{"c_tail_l_osg", 0},
                             {"c_tail_l_b_osg", 18},
                             {"c_tail_l_f2_osg", 12},
                             {"c_tail_l_u2_osg", 12},
                             {"c_tail_l_u_osg", 10}};
  for (auto sample : kSamples) {
    for (int frame = int(state.frame) + 1; frame <= sample.frame; ++frame)
      motion.Advance(state, frame, spaces);
    const auto& gravity = state.gravity_override.current;
    if (!gravity.active)
      throw std::runtime_error("Zero override must replace ordinary gravity");
    for (auto root : kRoots) {
      Fixture f;
      auto& c = f.chain;
      c.group = groups.Resolve("MIKITM3002_ATAM_ATAMA_02__DIVSKN", root.name);
      DispatchChainForce(c, state);
      if (c.group.start != root.exf || c.group.part != 0 || c.strength != .5f ||
          c.gain != .95f)
        throw std::runtime_error("Incorrect long-tail mapping");
      AccumulateHairForces(c, Identity(), {}, gravity, f.particles, f.scratch);
      for (int i = 0; i < 2; ++i) {
        const float q = static_cast<float>(std::pow(.95f, root.exf + i));
        Expect(f.scratch[1 + i].dv, {sample.x * q, sample.gravity, .0005f * q},
               "Paired 3E/4B sample mismatch", 3.e-9f);
      }
    }
  }
  // 独立短发事件在 1570 生效，1608 收到 FF 复位；回跳和直接重建结果一致。
  for (int frame : {1570, 1608, 1607, 1608}) {
    motion.Advance(state, frame, spaces);
    const auto expected =
        frame < 1608 ? Vec{-.003f, -.001f, -.001f} : state.Get(0).force;
    Expect(state.Get(4).force, expected, "Child force reset or rewind");
    Expect(motion.Sample(4, frame).force, expected, "Child force seek");
  }
}

// 47C580 水平段和竖直段分别贡献一份和两份重力。非末端取两段均值，
// 即使下一节点的重量更大，后侧方向仍然按当前节点的重量求力。
void DownwardWeight() {
  Fixture f;
  f.particles[1].tip = {1, 0, 0};
  f.particles[2].tip = {1, -1, 0};
  f.chain.nodes[0].weight = 2;
  f.chain.nodes[1].weight = 3;
  f.chain.nodes[1].mass = 2;
  f.scratch[1].predicted = {8, 7, 6};
  f.scratch[1].hit = true;
  f.scratch[1].friction = .2f;
  AccumulateHairForces(f.chain, Identity(), {}, {}, f.particles, f.scratch);
  Expect(f.scratch[0].dv, {9, 8, 7}, "Adjacent chain overwritten");
  Expect(f.scratch[1].dv, {0, -3 * kGravity, 0}, "Adjacent downward mean");
  Expect(f.scratch[2].dv, {0, -3 * kGravity, 0}, "Weighted vertical segment");
  Expect(f.scratch[1].predicted, {8, 7, 6},
         "Position integrated before shape pass");
  if (f.scratch[1].hit || f.scratch[1].friction != 1)
    throw std::runtime_error(
        "Previous contact leaked into the next force pass");

  f.chain.nodes.resize(1);
  f.chain.nodes[0].weight = 1;
  f.particles[1].tip = {kGravity * .5f, 0, kGravity * .5f};
  AccumulateHairForces(f.chain, Identity(), {}, {}, f.particles, f.scratch);
  Expect(f.scratch[1].dv, {-kGravity / 3, -kGravity * 5 / 3, -kGravity / 3},
         "Near-zero segment lost its horizontal components");
  f.particles[1].tip = {kGravity, 0, 0};
  AccumulateHairForces(f.chain, Identity(), {}, {}, f.particles, f.scratch);
  Expect(f.scratch[1].dv, {-kGravity * .5f, -kGravity * 1.5f, 0},
         "Short segment comparison must include equality");
}

// 47E022 风、组外力、替代重力使用不同重量因子。刚度从零变为极小正数时，
// 相邻速度差项立即生效，不随刚度缩小。外力倍率与轴向恢复力各自衰减。
void ForceTerms() {
  Fixture f;
  auto& c = f.chain;
  c.settings.force = .08f;
  c.settings.gain = .25f;
  c.settings.air = .75f;
  c.settings.wind = .5f;
  c.strength = 1.5f;
  c.push = {.12f, .06f, -.18f};
  c.gain = .5f;
  c.nodes[0].weight = 4;
  c.nodes[0].mass = 2.5f;
  c.nodes[1].weight = 2;
  f.particles[1].velocity = {.05f, -.025f, .0125f};
  f.particles[2].velocity = {-.05f, .0125f, -.025f};
  OsageMotion::Effector force;
  force.active = true;
  force.force = {-.4f, .2f, .08f};
  const Vec wind{.6f, -.3f, 1.2f};
  AccumulateHairForces(c, Identity(), wind, force, f.particles, f.scratch);
  Expect(f.scratch[1].dv, {.197f, .1175f, -.27725f}, "First force balance");
  Expect(f.scratch[2].dv, {-.0325f, .154375f, -.12375f},
         "Second force balance");
  c.settings.stiffness = 1.e-7f;
  AccumulateHairForces(c, Identity(), wind, force, f.particles, f.scratch);
  Expect(f.scratch[1].dv, {.192f, .12f, -.2785f}, "Updated root velocity");
  Expect(f.scratch[2].dv, {-.0075f, .145f, -.114375f}, "Relative damping");
  AccumulateHairForces(c, Identity(), {}, force, f.particles, f.scratch);
  Expect(f.scratch[1].dv, {.19f, .121f, -.2825f},
         "Omitting wind changed other terms");
}

// 47E24D 投影值 1 只用于算差。下一节的临时端点为 1.3，不能使用 0.9。
void ShapeRecovery() {
  Fixture f;
  f.chain.settings.stiffness = .5f;
  f.chain.nodes[0].step = {.8f, 0, 0};
  f.chain.nodes[1].step = {.25f, 0, 0};
  f.particles[1].tip = f.particles[2].tip = {1.4f, 0, 0};
  RestoreHairShape(f.chain, Identity(), f.particles, f.scratch);
  Expect(f.scratch[1].dv, {-.1f, 0, 0},
         "Projection modified the predicted point");
  Expect(f.scratch[2].dv, {.075f, 0, 0},
         "Second target lost the first correction");
  IntegrateHair(f.chain, f.particles, f.scratch);
  Expect(f.scratch[1].predicted, {1.3f, 0, 0}, "Integrated projected point");
  Expect(f.scratch[2].predicted, {1.475f, 0, 0}, "Integrated second target");
  Expect(f.particles[1].tip, {1.4f, 0, 0}, "Original position overwritten");

  // 保留缩放基列时，沿局部 X 轴前进一米与写入临时端点并不等价。
  Mat frame = Identity();
  frame[0] = 2;
  f.scratch = {};
  f.particles[1].tip = {1, 0, 0};
  f.particles[2].tip = {2.3f, 0, 0};
  f.chain.nodes[0].step = f.chain.nodes[1].step = {.5f, 0, 0};
  RestoreHairShape(f.chain, frame, f.particles, f.scratch);
  Expect(f.scratch[2].dv, {.5f, 0, 0},
         "Temporary frame translation lost scale");
}

// 47C690 两种旋转次序的 X 轴相同，Y 轴不同。用第二个参考点检验横轴和无铰链限制。
void ShapeRotation() {
  Fixture f;
  const float a = std::sqrt(.5f);
  f.chain.settings.stiffness = 1;
  f.chain.nodes[0].step = {0, a, a};
  f.chain.nodes[1].step = {0, 1, 0};
  f.particles[1].tip = f.particles[2].tip = {0, a, a};
  for (int order : {0, 1}) {
    f.chain.settings.order = order;
    f.scratch = {};
    RestoreHairShape(f.chain, Identity(), f.particles, f.scratch);
    Expect(f.scratch[2].dv, order ? Vec{0, a, -a} : Vec{-1, 0, 0},
           "Incorrect temporary frame orientation", 6.e-7f);
  }
}

// 47E590、47E62B、47E770 的先后关系。步长只缩放反向限长后的位移，
// 不能改变速度增量、单独放大重力或对已投影的位置再次积分。
void PredictedStep() {
  Fixture f;
  f.particles[1].tip = {1, 0, 0};
  f.particles[1].velocity = f.scratch[1].dv = {0x1p-24f, 0, 0};
  IntegrateHair(f.chain, f.particles, f.scratch);
  Expect(f.scratch[1].predicted, {1 + 0x1p-23f, 0, 0},
         "Velocity must be accumulated first", 0);
  Expect(LimitHairDistance({1.e-8f, 0, 0}, {1, 0, 0}, 1), {1.e-8f, 0, 0},
         "Short point was rewritten", 0);

  f.particles[1].tip = {.2f, 0, 0};
  f.particles[1].velocity = {-.2f, 0, 0};
  f.particles[2].tip = {2, 0, 0};
  f.particles[2].velocity = {1, 0, 0};
  f.scratch = {};
  IntegrateHair(f.chain, f.particles, f.scratch);
  const Vec capped =
      LimitHairDistance(f.scratch[1].predicted, f.scratch[2].predicted, .5f);
  Expect(capped, {2.5f, 0, 0}, "Backward length bound");
  for (float h : {0.f, .125f, .5f, 1.f, 1.125f, 2.5f, 8.f}) {
    Expect(ScaleHairDisplacement(f.particles[1].tip, capped, h),
           {.2f + 2.3f * h, 0, 0}, "Step applied before backward cap", 3.e-6f);
    Expect(ScaleHairDisplacement({1, 2, 3}, {4, 6, 3}, h),
           {1 + 3 * h, 2 + 4 * h, 3}, "Oblique displacement", 3.e-6f);
    Expect(ScaleHairDisplacement(capped, capped, h), capped,
           "Zero displacement", 0);
  }
}
}  // namespace

int main(int argc, char** argv) try {
  InheritedGroups();
  DispatchLifetime();
  BlendAndSpaces();
  SignalWrap();
  if (argc > 1) {
    anydiva::Rom rom;
    rom.root = std::filesystem::absolute(argv[1]);
    PairedEvents(rom);
  }
  DownwardWeight();
  ForceTerms();
  ShapeRecovery();
  ShapeRotation();
  PredictedStep();
  std::cout
      << "OSG force, shape recovery, integration and scaled step checks passed\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
