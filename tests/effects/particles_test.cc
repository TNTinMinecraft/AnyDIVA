#include "effects/particles.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>

#include "effects/effects.h"
#include "effects/particle_random.h"
#include "pipeline/mip_chain.h"
#include "pipeline/particle_upload.h"
#include "resources/dsc.h"
#include "resources/rom.h"

using namespace anydiva;

namespace {
void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

void Validate(const FxFrame& frame) {
  size_t vertices = 0;
  for (auto& batch : frame.batches) {
    Require(!batch.leaf, "Weather shading leaked into a glitter batch");
    Require(!batch.vertices.empty() && batch.vertices.size() % 4 == 0,
            "Incomplete particle quad");
    for (auto& tex : {batch.image, batch.second})
      if (tex)
        Require(tex->width > 0 && tex->height > 0 &&
                    tex->rgba.size() == size_t(tex->width) * tex->height * 4,
                "Invalid particle texture");
    for (auto& v : batch.vertices) {
      Require(std::isfinite(rig::Length2(v.pos) + v.u + v.v + v.u2 + v.v2),
              "Non-finite particle vertex");
      for (auto x : v.color)
        Require(std::isfinite(x), "Non-finite particle color");
      Require(v.color[3] >= 0 && v.color[3] <= 1, "Invalid particle opacity");
    }
    vertices += batch.vertices.size();
  }
  Require(vertices >= size_t(frame.emitted) * 4, "Missing particle vertices");
}

void Equal(const FxFrame& a, const FxFrame& b, bool shared_textures = true) {
  auto same_texture = [&](const auto& x, const auto& y) {
    return x == y ||
           (!shared_textures && x && y && x->width == y->width &&
            x->height == y->height && x->name == y->name && x->rgba == y->rgba);
  };
  Require(a.active == b.active && a.emitted == b.emitted &&
              a.label == b.label && a.skipped == b.skipped &&
              a.batches.size() == b.batches.size(),
          "Particle state changed after seek");
  for (size_t i = 0; i < a.batches.size(); ++i) {
    auto& x = a.batches[i];
    auto& y = b.batches[i];
    Require(
        same_texture(x.image, y.image) && same_texture(x.second, y.second) &&
            x.blend == y.blend && x.depth_test == y.depth_test &&
            x.depth_write == y.depth_write && x.screen == y.screen &&
            x.cutoff == y.cutoff && x.combine == y.combine && x.fog == y.fog &&
            x.indices == y.indices && x.vertices.size() == y.vertices.size(),
        "Particle batches changed after seek");
    for (size_t j = 0; j < x.vertices.size(); ++j) {
      auto& u = x.vertices[j];
      auto& v = y.vertices[j];
      Require(rig::Length2(u.pos - v.pos) == 0 && u.u == v.u && u.v == v.v &&
                  u.color == v.color && u.u2 == v.u2 && u.v2 == v.v2,
              "Particle trajectory changed after seek");
    }
  }
}

using Bytes = std::vector<std::uint8_t>;

void Put(Bytes& data, size_t offset, std::uint32_t word) {
  for (int i = 0; i < 4; i++)
    data.at(offset + i) = std::uint8_t(word >> (8 * i));
}

void Real(Bytes& data, size_t offset, float value) {
  Put(data, offset, std::bit_cast<std::uint32_t>(value));
}

Bytes Chunk(std::string_view tag, unsigned version, const Bytes& data,
            const Bytes& child = {}) {
  Bytes out(32);
  std::copy_n(tag.begin(), 4, out.begin());
  Put(out, 4, unsigned(data.size() + child.size()));
  Put(out, 8, 32);
  Put(out, 20, unsigned(data.size()));
  Put(out, 24, version);
  out.insert(out.end(), data.begin(), data.end());
  out.insert(out.end(), child.begin(), child.end());
  return out;
}

void Fixture() {
  // A 1x1 RGBA mip and a single burst with a two-key opacity ramp.
  Bytes texture(60);
  Put(texture, 0, 0x03505854);
  Put(texture, 4, 1);
  Put(texture, 12, 16);
  Put(texture, 16, 0x04505854);
  Put(texture, 20, 1);
  Put(texture, 28, 16);
  Put(texture, 32, 0x02505854);
  Put(texture, 36, 1);
  Put(texture, 40, 1);
  Put(texture, 44, 2);
  Put(texture, 52, 4);
  Put(texture, 56, 0xffabcdef);
  auto drs = Chunk("DVRS", 1, {}, Chunk("TXPC", 0, texture));
  Bytes keys(16), curve(32), particle(272), emitter(112), effect(64), ids(16);
  Put(keys, 0, 1);
  Real(keys, 4, 0);
  Put(keys, 8, (30u << 16) | 1);
  Real(keys, 12, 1);
  Put(curve, 0, 13);
  Put(curve, 16, 2);
  Put(curve, 20, 30);
  auto anim =
      Chunk("ANIM", 0, {}, Chunk("CURV", 1, curve, Chunk("KEYS", 2, keys)));
  Put(particle, 0, 120);
  Real(particle, 60, .4f);
  Real(particle, 64, .2f);
  Put(particle, 88, 4);
  Put(particle, 212, 42);
  Put(particle, 220, 0xffffffff);
  Put(particle, 224, 2);
  Put(particle, 232, 1);
  Put(particle, 236, 1);
  Put(emitter, 0, 3);
  Put(emitter, 4, 120);
  Real(emitter, 28, 1);
  Real(emitter, 36, 2);
  for (int i = 60; i <= 68; i += 4)
    Real(emitter, i, 1);
  Put(effect, 12, 120);
  Put(effect, 20, 0xffffffff);
  Real(effect, 32, 1);
  auto ef = Chunk("EFCT", 7, effect,
                  Chunk("EMIT", 2, emitter, Chunk("PTCL", 3, particle, anim)));
  Put(ids, 0, 1);
  Put(ids, 8, 42);
  auto table = Chunk("DVRS", 0, ids);
  ef.insert(ef.end(), table.begin(), table.end());
  ShowEffects fx;
  fx.particle_banks = 1;
  fx.index = {{"test", "test.drs", drs},
              {"test", "test.dve", Chunk("DVEF", 9, {}, ef)}};
  fx.particles["spark"] = {{"test", 0}};
  fx.events = {{1, true, 0, "Spark"}, {1, false, 0, "spark"}};
  ChartTimeline timeline;
  timeline.fields = {{.5, 1}, {1.5, 2}};
  timeline.end_time = 4;
  Rom rom;
  Particles sim(rom, Song{}, timeline, fx);
  Require(sim.GetStats().curves == 1 && sim.GetStats().images == 1,
          "Particle fixture parse");
  FxCamera camera;
  FxFrame frame;
  sim.Sample(.52, camera, frame);
  Require(!frame.emitted, "Premature emitter");
  frame.Clear();
  sim.Sample(.8, camera, frame);
  Require(frame.emitted == 1 && frame.batches.size() == 1, "Burst missing");
  auto& batch = frame.batches.front();
  Require(batch.blend == FxBlend::kAdd && batch.image &&
              batch.image->rgba.at(0) == 0xef,
          "Particle binding");
  // 密集烘焙曲线按整数下标查值。显式使用线性键，防止误走普通插值。
  {
    Bytes dense_keys(24);
    auto dense_curve = curve;
    Put(dense_curve, 8, 0x40);
    Put(dense_curve, 16, 3);
    Put(dense_curve, 20, 2);
    for (unsigned i = 0; i < 3; ++i) {
      Put(dense_keys, 8 * i, (i << 16) | 1);
      Real(dense_keys, 8 * i + 4, .25f * (i + 1));
    }
    auto dense_anim =
        Chunk("ANIM", 0, {},
              Chunk("CURV", 1, dense_curve, Chunk("KEYS", 2, dense_keys)));
    auto effect_data = Chunk(
        "EFCT", 7, effect,
        Chunk("EMIT", 2, emitter, Chunk("PTCL", 3, particle, dense_anim)));
    effect_data.insert(effect_data.end(), table.begin(), table.end());
    auto dense_fx = fx;
    dense_fx.index = {{"test", "test.drs", drs},
                      {"test", "test.dve", Chunk("DVEF", 9, {}, effect_data)}};
    Particles baked(rom, Song{}, timeline, dense_fx);
    auto alpha = [&](double age) {
      FxFrame result;
      baked.Sample(.5 + (3 + age) / 60., camera, result);
      Validate(result);
      return result.batches.at(0).vertices.at(0).color[3];
    };
    Require(alpha(.75) == .25f && alpha(1.) == .5f && alpha(1.75) == .5f &&
                alpha(2.) == .75f,
            "Baked Glitter keys interpolated inside a frame");
  }
  // 同一张贴图改为带裁剪的自发光粒子。MM 只调节自发光增量，不修改透明度或出生时刻。
  {
    Put(particle, 224, 5);
    Real(particle, 208, 8.f);
    auto effect_data =
        Chunk("EFCT", 7, effect,
              Chunk("EMIT", 2, emitter, Chunk("PTCL", 3, particle, anim)));
    effect_data.insert(effect_data.end(), table.begin(), table.end());
    ShowEffects cut = fx;
    cut.index = {{"test", "test.drs", drs},
                 {"test", "test.dve", Chunk("DVEF", 9, {}, effect_data)}};
    Particles sparks(rom, Song{}, timeline, cut);
    FxFrame opaque;
    auto mm = camera;
    mm.emission_scale = .8f;
    sparks.Sample(.8, mm, opaque);
    Require(opaque.batches.size() == 1 && opaque.emitted == frame.emitted,
            "Missing cutout particles");
    const auto& group = opaque.batches.front();
    Require(group.depth_write && group.blend == FxBlend::kOpaque &&
                group.cutoff == .5f,
            "Cutout depth state");
    const auto& old = batch.vertices.at(0).color;
    const auto& now = group.vertices.at(0).color;
    Require(std::abs(now[0] - old[0] * 6.6f) < .0001f && now[3] == old[3],
            "NPR emission affected alpha");
  }
  // 第三帧才触发。只读发射表，预取不能推进模拟或消耗原图。
  ParticleUpload preload(sim);
  auto upcoming = preload.Upcoming(.5, .1);
  Require(upcoming.size() == 1 && upcoming[0].image == batch.image &&
              std::abs(upcoming[0].time - .55) < 1.e-8 &&
              preload.Upcoming(.6, 1).empty() &&
              preload.Upcoming(0, .49).empty() &&
              preload.Upcoming(.5, .1).size() == 1,
          "Particle preload timing or seek");
  auto* mip = preload.Buffer(*batch.image);
  Require(mip && *mip == batch.image->rgba,
          "Prepared particle mip differs from sprite");
  mip->clear();
  std::atomic_bool stop{true};
  Require(
      !preload.Buffer(*batch.image) &&
          !ParticleUpload(sim, nullptr, 3).Buffer(*batch.image) &&
          !ParticleUpload(sim, &stop).Buffer(*batch.image) &&
          batch.image->rgba.size() == 4,
      "Consumed, cancelled or over-budget texture should fall back to source");
  auto v = batch.vertices[0];
  Require(
      std::abs(v.pos.x - 1.8f) < 1.e-5f && std::abs(v.pos.y - 1.1f) < 1.e-5f,
      "Particle dimensions");
  Require(std::abs(v.color[3] - .5f) < 1.e-5f, "Particle curve");
  FxFrame replay;
  sim.Sample(1.5, camera, replay);
  Require(!replay.emitted && !replay.active, "Expired field still active");
  sim.Sample(.8, camera, replay);
  Equal(frame, replay);

  fx.particles["eff_pv001_c002_spark"] = {{"test", 0}};
  fx.particles["eff_pv001_c003_spark"] = {{"test", 0}};
  fx.events = {{1, true, 0, "eff_pv001_c002_spark"},
               {1, false, 0, "EFF_PV001_C001_SPARK"}};
  auto check_stop = [&](int remapped, int active) {
    Particles test(rom, Song{}, timeline, fx);
    FxFrame after;
    test.Sample(1.5, camera, after);
    Require(test.GetStats().remapped_stops == remapped &&
                after.active == active && after.emitted == active,
            "Unexpected cut-number fallback");
  };
  check_stop(1, 0);
  fx.events[1].name = "eff_pv002_c001_spark";
  check_stop(0, 1);  // different song
  fx.events[1].name = "eff_pv001_c003_spark";
  check_stop(0, 1);  // exists in the bank but inactive
  fx.events[1].name = "eff_pv001_c001_spark";
  fx.events.push_back({2, false, 0, "eff_pv001_c002_spark"});
  check_stop(0, 1);  // exact stop in a later field
  fx.events.back() = {1, true, 1, "eff_pv001_c003_spark"};
  check_stop(0, 2);  // ambiguous
}

enum class EmitterCase { kRegular, kFlat, kRepeating, kCapacity };

// 构造带一条横移随机曲线的 EFCT。两个世界发射器和一个局部发射器共享同一份父变换。
static Particles RandomEffect(const Rom& rom, unsigned flags,
                              EmitterCase fixture = EmitterCase::kRegular) {
  const bool flat = fixture == EmitterCase::kFlat;
  Bytes keys(8), curve(32), particle(272), emitter(112), effect(64), ids(4),
      textures(8);
  Real(keys, 4, -3.f);
  Put(curve, 8, flags);
  Real(curve, 12, 3.f);
  Put(curve, 16, 1);
  auto children =
      Chunk("ANIM", 0, {}, Chunk("CURV", 1, curve, Chunk("KEYS", 2, keys)));
  Put(particle, 0, 30);
  Real(particle, 60, .1f);
  Real(particle, 64, .1f);
  Put(particle, 88, 4);
  Put(particle, 220, 0xffffffff);
  Put(particle, 232, 1);
  Put(particle, 236, 1);
  Put(emitter, 4, 4);
  Real(emitter, 24, 2);
  Real(emitter, 28, 1);
  if (fixture == EmitterCase::kCapacity) {
    Real(emitter, 24, 1);
    Put(particle, 0, 1);
    Put(particle, 200, 1);
  }
  for (int i = 60; i <= 68; i += 4)
    Real(emitter, i, 1);
  if (flat)
    Real(emitter, 64, 0.f);
  for (int i = 0; i < 3; ++i) {
    if (fixture == EmitterCase::kRepeating) {
      // 三个发射器只在首次派发时发射，最后一个不回绕。
      Put(particle, 0, 3);
      Put(particle, 92, 1);
      Put(emitter, 16, i < 2 ? 3 : 2);
      Real(emitter, 24, 0);
    } else {
      Put(particle, 92, i == 2 ? (flat ? 0x84 : 4) : 0);
    }
    auto node = Chunk("EMIT", 2, emitter, Chunk("PTCL", 3, particle));
    children.insert(children.end(), node.begin(), node.end());
  }
  Put(effect, 12, 4);
  Put(effect, 20, 0xffffffff);
  Put(effect, 24, 1);
  auto ef = Chunk("EFCT", 7, effect, children);
  auto table = Chunk("DVRS", 0, ids);
  ef.insert(ef.end(), table.begin(), table.end());
  Put(textures, 0, 0x03505854);
  ShowEffects fx;
  fx.particle_banks = 1;
  fx.index = {
      {"spark", "spark.drs", Chunk("DVRS", 1, {}, Chunk("TXPC", 0, textures))},
      {"spark", "spark.dve", Chunk("DVEF", 9, {}, ef)}};
  fx.particles["spark"] = {{"spark", 0}};
  fx.events = {{1, true, 0, "spark"}};
  ChartTimeline tl;
  tl.fields = {{0., 1}};
  tl.end_time = 1;
  return Particles(rom, Song{}, tl, fx);
}

// 单槽粒子在本拍分配之后才释放。再次激活和原表可选路径都要保持同刻刷新幂等。
static void CheckDualCursor(const Rom& rom) {
  auto sim = RandomEffect(rom, 13, EmitterCase::kCapacity);
  const auto table = glitter::ParticleRandomTable::Find(rom.root);
  auto advance = [&](int tick) {
    const double t = tick / 60.;
    sim.AdvancePlayback(t, 1);
    FxFrame output;
    sim.Sample(t, FxCamera{}, output);
    Validate(output);
    return output;
  };
  const auto first = advance(0);
  Require(first.emitted == 3 && !advance(1).emitted,
          "Expired slot freed before dispatch");
  const auto next = advance(2);
  Require(next.emitted == 3, "Expired slot never released");
  Equal(next, advance(2));
  if (table) {
    auto x = [](const FxFrame& frame) {
      const auto& v = frame.batches.at(0).vertices;
      return (v[0].pos.x + v[3].pos.x) * .5f;
    };
    // 3 个发射器初始化 B=3。末颗 A=3，17 次属性与尾增量，下一拍只过
    // 一条 EFCT 曲线，故第三次派发时以 3+17+1+1 作为横移随机槽。
    Require(std::abs(x(first) - (table->fractions[4] * 6 - 6)) < .00001f &&
                std::abs(x(next) - (table->fractions[22] * 6 - 6)) < .00001f,
            "Birth ordinal and shared curve cursor diverged");
  }
  sim.ResetPlayback();
  Equal(first, advance(0));
  advance(1);
  Equal(next, advance(2));
}

// 直接定位没有已执行的游标轨迹，检查回退路径的复现性。
static void CheckRandomEffect(const Rom& rom) {
  for (unsigned flags : {0x05u, 0x0du}) {
    auto sim = RandomEffect(rom, flags);
    auto sample = [&](double frame) {
      FxFrame output;
      sim.Sample(frame / 60., FxCamera{}, output);
      Validate(output);
      return output;
    };
    const auto shot = sample(4);
    Require(shot.emitted == 9 && shot.batches.size() == 3,
            "Missing effect bursts across loop");
    auto x = [&](int emitter, int burst) {
      const auto& v = shot.batches.at(emitter).vertices;
      return (v.at(burst * 4).pos.x + v.at(burst * 4 + 3).pos.x) * .5f;
    };
    for (int i = 0; i < 3; ++i) {
      Require(x(0, i) >= -6 && x(0, i) <= 0 && x(0, i) == x(1, i),
              "Random parent differs across emitters");
      Require(x(2, i) == x(0, 2), "Local particle lost its parent");
    }
    if (flags & 8)
      Require(x(0, 0) != x(0, 1) && x(0, 0) != x(0, 2),
              "Random parent frozen or repeated on loop");
    else
      Require(x(0, 0) == x(0, 1) && x(0, 0) == x(0, 2),
              "Static effect curve changed per frame");
    Equal(shot, sample(4.5));
    const auto first = sample(0);
    Require(first.batches.at(0).vertices[0].pos.x ==
                shot.batches[0].vertices[0].pos.x,
            "World particle changed after birth");
    Equal(shot, sample(4));
  }
}

// 使用与实际 DVE 同形的合成发射器。零厚度发射器可发射可见的世界粒子，
// 只有第三组显式继承了局部尺度。长步只扣一次计时器，不补发整数步。
static void CheckDispatch(const Rom& rom) {
  auto sim = RandomEffect(rom, 5, EmitterCase::kFlat);
  auto sample = [&](double t) {
    FxFrame output;
    sim.Sample(t, FxCamera{}, output);
    Validate(output);
    return output;
  };
  const double target = 3. / 60.;
  const auto absolute = sample(target);
  Require(absolute.batches.size() == 2 && absolute.emitted == 4,
          "Emitter volume collapsed world particles");
  sim.AdvancePlayback(0., 1.f);
  const auto birth = sample(0.);
  Require(birth.emitted == 2, "Missing first emission");
  sim.AdvancePlayback(0., 7.f);
  Equal(birth, sample(0.));
  sim.AdvancePlayback(target, 7.f);
  const auto second = sample(target);
  Require(second.emitted == 4, "A long dispatch created phantom bursts");
  sim.AdvancePlayback(target, 1.f);
  Equal(second, sample(target));
  // 历史取景只读静态轨，不能更改当前发射计时器。
  Equal(birth, sample(0.));
  Equal(second, sample(target));
  sim.AdvancePlayback(0., 1.f);
  Equal(birth, sample(0.));
  // 实测的短步与同样的脚本秒差可以对应不同的发射计数。
  sim.AdvancePlayback(target, .25f);
  Require(sample(target).emitted == 2, "Measured interval ignored");
  sim.ResetPlayback();
  sim.AdvancePlayback(target);
  Equal(absolute, sample(target));

  // 粒子每三帧回绕，发射器每四帧回绕。只有不循环的发射器应在第四帧清场。
  auto repeating = RandomEffect(rom, 5, EmitterCase::kRepeating);
  for (int frame = 0; frame <= 12; ++frame) {
    FxFrame output;
    repeating.AdvancePlayback(frame / 60.);
    repeating.Sample(frame / 60., FxCamera{}, output);
    Validate(output);
    Require(output.emitted == (frame < 4 ? 3 : 2),
            "Emitter loop destroyed live particles");
  }
}

// 19296 主镜头的舞台首次派发和前一拍由矩阵估计。其余间隔分别按
// 30、60 Hz 补全。136 个第二组碎片中有 8 个零面积，保留可见的 128 个。
static void CheckParticleClock(Particles& sim, const FxCamera& camera,
                               const Rom& rom) {
  const auto table = glitter::ParticleRandomTable::Find(rom.root);
  constexpr double first = 11.0345451, previous = 13.714829557;
  constexpr double shot = 13.865877;
  auto sample = [&](double seconds) {
    FxFrame frame;
    sim.Sample(seconds, camera, frame);
    Validate(frame);
    return frame;
  };
  const auto absolute = sample(shot);
  for (const int hz : {30, 60}) {
    sim.ResetPlayback();
    auto fill = [&](double start, double stop) {
      for (int i = 0; start + i / double(hz) < stop - .0001; ++i)
        sim.AdvancePlayback(start + i / double(hz));
    };
    fill(9., 11.01666 - 1. / 60);
    sim.AdvancePlayback(11.01666 - 1. / 60);
    fill(first, previous);
    sim.AdvancePlayback(previous);
    sim.AdvancePlayback(shot);
    const auto result = sample(shot);
    std::vector<size_t> counts;
    for (const auto& b : result.batches)
      counts.push_back(b.vertices.size() / 4);
    // 0x40 烘焙尺寸/透明度的首个整键为零，丢弃退化且不可见的新生四边形。
    // 194 的末键接近 0.01，使用不同随机源会改变该颗粒子的裁剪结果。
    const size_t smoke = table ? 29 : 30;
    const std::vector<size_t> expected =
        hz == 60 ? std::vector<size_t>{20, 77, 39,    9,  128, 120,
                                       6,  4,  smoke, 50, 40,  10}
                 : std::vector<size_t>{19, 38, 19, 9,  128, 120,
                                       6,  4,  29, 50, 40,  10};
    Require(counts == expected, "Unexpected dispatch order or burst count");
    sim.AdvancePlayback(shot);
    Equal(result, sample(shot));
    sim.AdvancePlayback(shot - .1);
    sim.AdvancePlayback(shot);
    Equal(absolute, sample(shot));
  }
  sim.ResetPlayback();
}

// EID 2443 的火花横向横跨多次发射。按每批的中心测量，排除单粒子飞行产生的散布。
static void CheckBurstCenters(Particles& sim, const FxCamera& camera) {
  FxFrame frame;
  sim.Sample(13.865877, camera, frame);
  const auto it = std::find_if(
      frame.batches.begin(), frame.batches.end(), [](const FxBatch& batch) {
        return batch.image && batch.image->name == "eff_pv272_crackslide/5";
      });
  Require(it != frame.batches.end(), "Missing spark effect");
  constexpr std::size_t burst = 15 * 4;
  const auto& vertices = it->vertices;
  Require(vertices.size() >= 3 * burst && vertices.size() % burst == 0,
          "Incomplete spark bursts");
  std::vector<float> centers;
  for (std::size_t i = 0; i < vertices.size(); i += burst) {
    float x = 0;
    for (std::size_t k = 0; k < burst; ++k)
      x += vertices[i + k].pos.x;
    centers.push_back(x / burst);
  }
  const auto [lo, hi] = std::minmax_element(centers.begin(), centers.end());
  Require(*hi - *lo > 2, "World-space spark origins collapsed onto one line");
}

// 单粒子试验只经过正式的 DVE/DRS 读取和采样入口，重力用世界单位/秒²，初速用世界单位/帧。
struct Drop {
  float height = 1, vertical = 0, gravity = -8, bounce = 1, scatter = 0,
        floor = 0, drag = 0, horizontal = 0;
  bool enabled = true;
  float scale_y = 1;
};

// 构造无纹理的 PTCL v3。中心枢轴和无偏移曲线让顶点对角线中点等于物理位置。
Particles FallingParticle(const Rom& rom, const Drop& drop,
                          bool random_atlas = false, unsigned pre_roll = 0) {
  constexpr unsigned life = 600;
  Bytes particle(272), emitter(112), effect(64), ids(4), textures(8);
  Put(particle, 0, life);
  Real(particle, 60, .1f);
  Real(particle, 64, .1f);
  Put(particle, 88, 4);
  Put(particle, 92, drop.enabled ? 0x20 : 0);
  Real(particle, 96, std::hypot(drop.horizontal, drop.vertical));
  Real(particle, 104, drop.drag);
  Real(particle, 112, drop.horizontal);
  Real(particle, 116, drop.vertical);
  Real(particle, 140, drop.gravity);
  Real(particle, 172, drop.bounce);
  Real(particle, 176, drop.scatter);
  Real(particle, 180, drop.floor);
  Put(particle, 220, 0xffffffff);
  Put(particle, 232, 1);
  Put(particle, 236, 1);
  Put(emitter, 4, life);
  if (pre_roll)
    Real(emitter, 24, 1.f);
  Real(emitter, 28, 1);
  Real(emitter, 40, drop.height);
  for (int i = 60; i <= 68; i += 4)
    Real(emitter, i, 1);
  Real(emitter, 64, drop.scale_y);
  if (random_atlas) {
    // 16 个连续格子抽取一次整数，宽、高、深各为 2 的发射盒随后抽取三次浮点数。
    Put(particle, 232, 16);
    Put(particle, 240, 1);
    Put(particle, 252, 15);
    for (int axis = 96; axis <= 104; axis += 4)
      Real(emitter, axis, 2.f);
  }
  Put(effect, 12, life);
  Put(effect, 16, pre_roll);
  Put(effect, 20, 0xffffffff);
  auto ef = Chunk("EFCT", 7, effect,
                  Chunk("EMIT", 2, emitter, Chunk("PTCL", 3, particle)));
  auto table = Chunk("DVRS", 0, ids);
  ef.insert(ef.end(), table.begin(), table.end());
  Put(textures, 0, 0x03505854);

  ShowEffects fx;
  fx.particle_banks = 1;
  fx.index = {
      {"drop", "drop.drs", Chunk("DVRS", 1, {}, Chunk("TXPC", 0, textures))},
      {"drop", "drop.dve", Chunk("DVEF", 9, {}, ef)}};
  fx.particles["drop"] = {{"drop", 0}};
  fx.events = {{1, true, 0, "drop"}};
  ChartTimeline timeline;
  timeline.fields = {{0., 1}};
  timeline.end_time = life / 60.;
  return Particles(rom, Song{}, timeline, fx);
}

// 四帧预演仅派发两次。正式首拍从缓存继续，暂停和重置都不能重复预演。
void CheckPreRoll(const Rom& rom) {
  auto sim = FallingParticle(rom, Drop{}, false, 4);
  auto sample = [&] {
    sim.AdvancePlayback(0., 1.f);
    FxFrame frame;
    sim.Sample(0., FxCamera{}, frame);
    Validate(frame);
    Require(frame.emitted == 3, "Pre-roll did not dispatch two-frame steps");
    return frame;
  };
  const auto expected = sample();
  Equal(expected, sample());
  sim.ResetPlayback();
  Equal(expected, sample());
}

// 以 60 Hz 帧号读取实际提交给渲染器的精灵中心，允许采样分数帧。
rig::Vec CenterAt(Particles& sim, double frame) {
  FxFrame out;
  sim.Sample(frame / 60., FxCamera{}, out);
  Validate(out);
  Require(out.emitted == 1 && out.batches.size() == 1,
          "Missing collision fixture");
  const auto& v = out.batches.front().vertices;
  return (v[0].pos + v[3].pos) * .5f;
}

// Y 为世界空间竖直轴，直接与 PTCL 水平碰撞面的高度比较。
float HeightAt(Particles& sim, double frame) {
  return CenterAt(sim, frame).y;
}

/// 只写入合成的全零文件，分别覆盖常数区缺失、最后一字节截断、完整但指纹错误。
void CheckRandomFiles() {
  namespace fs = std::filesystem;
  using Table = glitter::ParticleRandomTable;
  const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = fs::temp_directory_path() /
                   ("anydiva-particle-random-" + std::to_string(id));
  Require(fs::create_directory(dir), "Particle fixture directory exists");

  struct Cleanup {
    fs::path file;

    ~Cleanup() {
      std::error_code ec;
      fs::remove(file, ec);
      fs::remove(file.parent_path(), ec);
    }
  } fixture{dir / "invalid.bin"};

  Require(!Table::Find({}) && !Table::Read(dir) && !Table::Read(fixture.file),
          "Missing random file accepted");
  constexpr std::streamoff kEnd = 0xbfcc80 + sizeof(Table);
  for (std::streamoff size : {std::streamoff{16}, kEnd - 1, kEnd}) {
    std::ofstream output(fixture.file, std::ios::binary | std::ios::trunc);
    output.seekp(size - 1).put(0);
    output.close();
    Require(output && fs::file_size(fixture.file) == std::uintmax_t(size),
            "Could not create invalid random file");
    Require(!Table::Read(fixture.file), "Damaged random table accepted");
  }
}

/// 空 ROM 验证确定性回退。检测到已安装版本时，直接从只读表推导发射结果，
/// 不在测试中保存任何原始常数。重绘、重试与重新构造均须复现首次采样。
void CheckRandomSlots(const Rom& rom) {
  const auto table = glitter::ParticleRandomTable::Find(rom.root);
  constexpr Drop kDrop{.height = 0, .gravity = 0, .enabled = false};
  auto sim = FallingParticle(rom, kDrop, true);
  auto sample = [](Particles& source) {
    FxFrame frame;
    source.AdvancePlayback(0., 1.f);
    source.Sample(0., FxCamera{}, frame);
    Validate(frame);
    Require(frame.emitted == 1 && frame.batches.size() == 1,
            "Missing random particle");
    return frame;
  };
  const auto frame = sample(sim);
  const auto& vertices = frame.batches[0].vertices;
  const auto center = (vertices[0].pos + vertices[3].pos) * .5f;
  float left = vertices[0].u;
  for (const auto& vertex : vertices)
    left = std::min(left, vertex.u);
  Require(left >= 0 && left < 1 && std::abs(center.x) <= 1.00001f &&
              std::abs(center.y) <= 1.00001f && std::abs(center.z) <= 1.00001f,
          "Particle random range");
  if (table) {
    // 首颗从槽 1 开始，曲线种子、角度、角速度和两个尺度共消耗五格。
    const auto& f = table->fractions;
    const rig::Vec expected{2 * f[7] - 1, 2 * f[8] - 1, 2 * f[9] - 1};
    Require(left == (table->integers[6] % 16) / 16.f &&
                rig::Length2(center - expected) < 1.e-10f,
            "Particle integer and fractional slots diverged");
  }
  Equal(frame, sample(sim));
  sim.AdvancePlayback(.25, 15);
  sim.ResetPlayback();
  Equal(frame, sample(sim));
  auto fresh = FallingParticle(rom, kDrop, true);
  Equal(frame, sample(fresh), false);
  std::cout << "Particle random slots " << (table ? "native" : "fallback")
            << '\n';
}

// 逐帧参考只用位移累加，独立核对解析采样在首次和后续接触时的整帧位置。
void CheckBounce() {
  Rom rom;
  auto sim = FallingParticle(rom, {});
  auto free = FallingParticle(rom, {.enabled = false});
  for (double frame : {0., .5, 7., 17.25, 29., 29.5})
    Require(HeightAt(sim, frame) == HeightAt(free, frame),
            "Changed trajectory before impact");
  Require(HeightAt(free, 120.) < -1, "Disabled collision was applied");
  constexpr double gravity = -8. / (60 * 60);
  double y = 1, step = .5 * gravity;
  for (int frame = 1; frame <= 180; ++frame) {
    if (y + step <= 1.e-12)
      step = -step + .5 * gravity;
    else {
      y += step;
      step += gravity;
    }
    Require(std::abs(HeightAt(sim, frame) - y) < .0002,
            "Repeated impact differs from 60 Hz reference");
  }
  Require(std::abs(HeightAt(sim, 30.5) - .09805556f) < .00001f,
          "Fractional rebound");

  // 出生在平面下时先按原轨迹飞出，回落才触发碰撞。阻力耗尽后的下降也必须找到。
  auto rising = FallingParticle(rom, {.height = -.5f, .vertical = .1f});
  Require(HeightAt(rising, 0) < 0 && HeightAt(rising, 45) > 1 &&
              HeightAt(rising, 120) > 1,
          "Missed downward crossing after rising from below");
  auto drag =
      FallingParticle(rom, {.height = -.5f, .vertical = .1f, .drag = 12.f});
  Require(HeightAt(drag, 20) > .3f && HeightAt(drag, 40) > 0,
          "Missed crossing after drag");
  auto valley = FallingParticle(rom, {.vertical = -.1f, .gravity = 8});
  Require(HeightAt(valley, 90) > 4,
          "Missed down-crossing followed by upward acceleration");
  auto buried = FallingParticle(rom, {.height = -.5f});
  Require(HeightAt(buried, 60) < -4,
          "A buried particle bounced without crossing the surface");

  // 碰撞面可非零，微小和负反弹系数都应稳定停止，异常大系数不得额外注入能量。
  for (float bounce : {-.5f, 0.f, .001f, .3f}) {
    auto stop = FallingParticle(
        rom, {.height = 1.25f, .bounce = bounce, .floor = .25f});
    for (double frame : {200., 500.25, 210., 599.})
      Require(std::abs(HeightAt(stop, frame) - .25f) < 1.e-6f,
              "Resting particle jitter");
  }
  auto slide = FallingParticle(rom, {.bounce = .3f, .horizontal = .05f});
  Require(CenterAt(slide, 200).x == CenterAt(slide, 500).x,
          "Resting particle slid along the floor");
  auto high = FallingParticle(rom, {.bounce = 100.f});
  Require(HeightAt(high, 120) == HeightAt(sim, 120), "Out-of-range bounce");
  auto jitter = FallingParticle(rom, {.bounce = .7f, .scatter = .25f});
  float replay = HeightAt(jitter, 123.75);
  HeightAt(jitter, 240);
  HeightAt(jitter, 12);
  Require(HeightAt(jitter, 123.75) == replay,
          "Random bounce changed after seek");
}

// 用实际派发检查积分次序。统一的曲线年龄不含本拍，位置和旋转已经含本拍。
// 不同的脚本秒数故意复用相同的实测倍率，避免用脚本差代替墙钟步长。
void CheckMotionDispatch() {
  Rom rom;
  auto flat = FallingParticle(rom, {.vertical = .1f, .scale_y = 0});
  const float steps[]{2.f, 3.5f, .25f, 9.06285f};
  float elapsed = 0, sum_square = 0;
  for (int i = 0; i < 4; ++i) {
    flat.AdvancePlayback(i / 60., steps[i]);
    elapsed += steps[i];
    sum_square += steps[i] * steps[i];
    const float expected =
        1 + elapsed * .1f -
        8.f * (.5f * elapsed * elapsed - sum_square) / 3600.f;
    const float actual = HeightAt(flat, i);
    Require(std::abs(actual - expected) < 2.e-6f,
            "Long particle dispatch or flat emitter direction");
    flat.AdvancePlayback(i / 60., 5.f);
    Require(HeightAt(flat, i) == actual, "Duplicate dispatch moved particle");
  }
  // 连续隐藏数拍再显示，必须依旧按相同次序积分。
  auto hidden = FallingParticle(rom, {.vertical = .1f, .scale_y = 0});
  for (int i = 0; i < 4; ++i)
    hidden.AdvancePlayback(i / 60., steps[i]);
  Require(HeightAt(hidden, 3) == HeightAt(flat, 3),
          "Hidden updates lost particle steps");
  hidden.AdvancePlayback(0., steps[0]);
  Require(std::abs(HeightAt(hidden, 0) - (1.2f + 16.f / 3600.f)) < 2.e-6f,
          "Backwards seek retained particle motion");

  // 原版阻力先换算为每秒尺度，再按本次步长和当前年龄计算。
  auto drag =
      FallingParticle(rom, {.gravity = 0, .drag = 12.f, .horizontal = .1f});
  drag.AdvancePlayback(0., 2.f);
  Require(std::abs(CenterAt(drag, 0).x - .24f) < 2.e-6f, "Particle drag units");
  // 第三拍下穿地面，取上一拍高度，并按本拍实际位移反转方向。
  auto bounce = FallingParticle(
      rom, {.height = .25f, .vertical = -.1f, .gravity = 0, .bounce = .5f});
  for (int i = 0; i < 3; ++i)
    bounce.AdvancePlayback(i / 60., 1.f);
  Require(std::abs(HeightAt(bounce, 2) - .05f) < 2.e-6f,
          "Lost previous impact height");
  bounce.AdvancePlayback(3. / 60., 1.f);
  Require(std::abs(HeightAt(bounce, 3) - .35f) < 2.e-6f,
          "Contact direction must use displacement times 60");
}

// PV266 下落物的发射盒横跨地面。在 123.75 秒核对可见批次，允许从未升出地面的少量粒子。
void CheckRakka(Particles& sim, const FxCamera& camera) {
  auto sample = [&](double t) {
    FxFrame frame;
    sim.Sample(t, camera, frame);
    Validate(frame);
    return frame;
  };
  auto frame = sample(123.75);
  // 同场新用的纹理和遮罩需要提前可用，图像应与同步生成的完整 mip 链一致。
  ParticleUpload preload(sim);
  std::set<const SceneImage*> scheduled;
  for (const auto& cue : preload.Upcoming(160, 1.5)) {
    if (!scheduled.insert(cue.image.get()).second)
      continue;
    std::vector<std::uint8_t> reference(material::MipBytes(*cue.image));
    material::WriteMips(*cue.image, reference);
    auto* bytes = preload.Buffer(*cue.image);
    Require(bytes && *bytes == reference,
            "Unprepared particle image or corrupt mip");
  }
  const auto burst = sample(161.084);
  std::set<const SceneImage*> seen;
  for (const auto& draw : burst.batches)
    for (const auto& image : {draw.image, draw.second})
      if (image && scheduled.contains(image.get()))
        seen.insert(image.get());
  Require(seen.size() >= 5, "Missing particle uploads at field change");
  int count = 0, above = 0, below = 0;
  for (const auto& batch : frame.batches) {
    if (!batch.image || !batch.image->name.starts_with("eff_pv266s02_rakka/"))
      continue;
    const auto& v = batch.vertices;
    for (size_t i = 0; i < v.size(); i += 4) {
      float y = (v[i].pos.y + v[i + 3].pos.y) * .5f;
      ++count;
      above += y > .0001f;
      below += y < -.0001f;
    }
  }
  Require(count == 200 && above >= 160 && below <= 20,
          "PV266 falling particles stuck or below ground");
  sample(124.);
  sample(174.48);
  sample(123.5);
  Equal(frame, sample(123.75));
  std::cout << "PV266 falling=" << count << " above=" << above
            << " below=" << below << '\n';
}

void CheckLocalTrail(Particles& sim, const FxCamera& camera, double t,
                     int steps) {
  // PV604's tail has zero local velocity. A stored point k ticks back
  // must match the centre at the head when sampling that time directly.
  auto sample = [&](double at) {
    FxFrame frame;
    sim.Sample(at, camera, frame);
    Validate(frame);
    std::erase_if(frame.batches, [](const auto& b) {
      return !b.image || !b.image->name.starts_with("eff_pv604_tail/");
    });
    return frame;
  };
  auto frame = sample(t);
  Require(frame.batches.size() == 2, "Missing local ribbon pair");
  float max_error = 0;
  for (int k = 1; k < steps; ++k) {
    auto past = sample(t - k / 60.);
    Require(past.batches.size() == frame.batches.size(),
            "Interrupted local ribbon pair");
    for (size_t j = 0; j < frame.batches.size(); ++j) {
      auto& v = frame.batches[j].vertices;
      auto& old = past.batches[j].vertices;
      Require(v.size() == size_t(steps * 4), "Wrong trail lifetime");
      auto center = (v[k * 4 - 2].pos + v[k * 4 - 1].pos) * .5f;
      auto expected = (old[0].pos + old[1].pos) * .5f;
      float error = rig::Length(center - expected);
      max_error = std::max(max_error, error);
      Require(error < .0001f, "Collapsed or shifted local ribbon history");
      Require(rig::Length2(v[k * 4 - 2].pos - v[k * 4].pos) == 0 &&
                  rig::Length2(v[k * 4 - 1].pos - v[k * 4 + 1].pos) == 0,
              "Ribbon seam");
    }
  }
  for (auto& batch : frame.batches) {
    auto& v = batch.vertices;
    Require(
        rig::Length(Cross(v[1].pos - v[0].pos, v[2].pos - v[0].pos)) > .0001f,
        "Degenerate moving ribbon");
  }
  sample(t + 4);
  Equal(frame, sample(t));
  std::cout << "PV604 t=" << t << " tail history=" << steps
            << " max error=" << max_error << '\n';
}

void CheckFieldExits(const Rom& rom, const Song& song, const ChartTimeline& tl,
                     const ShowEffects& fx, Particles& sim,
                     const FxCamera& camera) {
  // Compare the authored field lists with a separate simulation whose stops
  // explicitly name the corresponding play entries. No ROM files are changed.
  if (song.id != 266 && song.id != 740)
    return;
  ShowEffects exact = fx;
  std::vector<int> fields;
  if (song.id == 266) {
    fields = {132, 136, 139, 155};
    const std::map<std::string, std::string> aliases = {
        {"eff_pv266_c130_thunder01", "eff_pv266_c132_thunder01"},
        {"eff_pv266_c134_thunder01", "eff_pv266_c136_thunder01"},
        {"eff_pv266_c134_thunder02", "eff_pv266_c136_thunder02"},
        {"eff_pv266_c135_osatsustop", "eff_pv266_c136_osatsustop"},
        {"eff_pv266_c134_jewel_stop", "eff_pv266_c136_jewel_stop"},
        {"eff_pv266_c134_hanabira_stop", "eff_pv266_c136_hanabira_stop"},
        {"eff_pv266_c153_cloud01", "eff_pv266_c155_cloud01"}};
    for (auto& e : exact.events)
      if (!e.play && aliases.contains(e.name))
        e.name = aliases.at(e.name);
  } else {
    fields = {74};
    std::erase_if(exact.events, [](auto& e) {
      return !e.play && e.name == "eff_pv740_c066_400";
    });
    Require(sim.GetStats().remapped_stops == 0,
            "PV740 redundant stop was applied");
  }
  Particles expected(rom, song, tl, exact);
  Require(!expected.GetStats().remapped_stops,
          "Explicit stops should not require fallback");
  for (size_t i = 0; i + 1 < tl.fields.size(); ++i) {
    if (std::find(fields.begin(), fields.end(), tl.fields[i].index) ==
        fields.end())
      continue;
    double end = tl.fields[i + 1].time;
    FxFrame at_exit;
    for (double t :
         {end - 1. / 60, end, end + 1. / 60, end + .4, end - .2, end}) {
      FxFrame frame, reference;
      sim.Sample(t, camera, frame);
      expected.Sample(t, camera, reference);
      Validate(frame);
      Equal(frame, reference, false);
      if (t == end) {
        if (at_exit.active)
          Equal(frame, at_exit);
        else
          at_exit = frame;
      }
    }
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Rom empty;
  FxCamera camera;
  camera.eye = {0, 1, 5};
  FxFrame out;
  Particles blank(empty, Song{}, ChartTimeline{}, ShowEffects{});
  blank.Sample(0, camera, out);
  Require(!out.active && !out.emitted, "Empty effects have output");
  Fixture();
  CheckRandomFiles();
  CheckRandomSlots(empty);
  CheckPreRoll(empty);
  CheckDualCursor(empty);
  CheckRandomEffect(empty);
  CheckDispatch(empty);
  CheckBounce();
  CheckMotionDispatch();
  if (argc < 2)
    return 0;
  auto rom = Rom::Open(std::filesystem::path(argv[1]));
  CheckRandomSlots(rom);
  CheckPreRoll(rom);
  CheckDualCursor(rom);
  int songs = 0, errors = 0, peaks = 0, cues = 0;
  Particles::Stats totals{};
  for (auto& base : rom.songs) {
    if (!base.Choose() || (argc > 2 && base.id != std::stoi(argv[2])))
      continue;
    auto song = base.ForChart(*base.Choose());
    auto fx = ShowEffects::Load(rom, song);
    if (!fx.particle_banks)
      continue;
    ++songs;
    auto script = DscScript::Load(base.Choose()->path);
    int first = argc > 4 ? std::stoi(argv[4]) : 1;
    int last = argc <= 3 && script.has_alternates ? 2 : first;
    for (int branch = first; branch <= last; ++branch) {
      auto tl = ChartTimeline::Project(script, branch);
      Particles sim(rom, song, tl, fx);
      CheckFieldExits(rom, song, tl, fx, sim, camera);
      if (song.id == 266)
        CheckRakka(sim, camera);
      if (song.id == 272) {
        CheckBurstCenters(sim, camera);
        CheckParticleClock(sim, camera, rom);
      }
      if (song.id == 604) {
        CheckLocalTrail(sim, camera, 37., 20);
        CheckLocalTrail(sim, camera, 50., 10);
      }
      auto st = sim.GetStats();
      int peak = 0, skips = 0, visible = 0;
      double when = 0;
      auto sample = [&](double t) {
        out.Clear();
        sim.Sample(t, camera, out);
        Validate(out);
        if (out.emitted > peak) {
          peak = out.emitted;
          when = t;
        }
        skips += out.skipped;
        visible += out.emitted > 0;
      };
      if (argc > 3)
        sample(std::stod(argv[3]));
      else
        for (double t = 0; t < tl.end_time; t += .5)
          sample(t);
      if (branch == first) {
        totals.banks += st.banks;
        totals.effects += st.effects;
        totals.emitters += st.emitters;
        totals.particles += st.particles;
        totals.curves += st.curves;
        totals.images += st.images;
      }
      std::cout << "PV" << song.id << " branch=" << branch
                << " banks=" << st.banks << "/" << fx.particle_banks
                << " effects=" << st.effects << " emitters=" << st.emitters
                << " templates=" << st.particles << " curves=" << st.curves
                << " images=" << st.images << " missing=" << st.missing_textures
                << " cues=" << st.cues << " unresolved=" << st.unresolved
                << " remappedStops=" << st.remapped_stops
                << " frames=" << visible << " peak=" << peak << " at " << when
                << " skipped=" << skips;
      sample(when);
      std::cout << " " << out.label << std::endl;
      peaks += peak;
      cues += st.cues;
      FxFrame reference = out;
      // 在指定时刻测试时，跳转经过的帧可能改写峰值时刻，必须回到原始采样时间。
      const double replay_time = when;
      sample(replay_time + 1.3);
      sample(replay_time - 5);
      sample(replay_time);
      Equal(reference, out);
      sample(-100);
      Require(out.active == 0 && out.batches.empty(),
              "Particles before timeline");
      if (st.errors || st.unresolved || st.missing_textures ||
          st.banks != fx.particle_banks)
        ++errors;
    }
  }
  std::cout << "Particle songs " << songs << ", cues " << cues << ", errors "
            << errors << ", banks " << totals.banks << ", effects "
            << totals.effects << ", emitters " << totals.emitters
            << ", particles " << totals.particles << ", curves "
            << totals.curves << ", images " << totals.images << "\n";
  Require(songs > 0 && (argc > 3 || !cues || peaks > 0), "No particle output");
  return errors ? 1 : 0;
} catch (const std::exception& ex) {
  std::cerr << ex.what() << "\n";
  return 1;
}
