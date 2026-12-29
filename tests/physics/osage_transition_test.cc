#include "physics/osage_transition.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "physics/osage_rotation.h"
#include "physics/solver_internal.h"
#include "resources/dsc.h"

namespace anydiva::rig {
namespace {
using physics_detail::MakeOsageKey;
using physics_detail::OsageKey;
using physics_detail::OsageLocal;
using namespace solver;

void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 两份表只含数值。保留 double 参照值，负帧的无符号 32 位键不能先转为 float。
template <size_t N>
std::vector<std::array<double, N>> Read(const std::filesystem::path& path) {
  std::ifstream input(path);
  std::string line;
  Check(bool(std::getline(input, line)), "Missing reference " + path.string());
  std::vector<std::array<double, N>> result;
  while (std::getline(input, line)) {
    std::istringstream row(line);
    for (double& value : result.emplace_back()) {
      std::string field;
      Check(bool(std::getline(row, field, ',')), "Missing transition column");
      value = std::stod(field);
      Check(std::isfinite(value), "Nonfinite reference");
    }
    Check(row.eof(), "Extra transition column");
  }
  return result;
}

// 不依赖参考文件即可检查半值舍入、越界拒绝、转置投影和带位移的向量变换。
void CheckPrimitives() {
  Check(MakeOsageKey(7, .00049f) == OsageKey{7, 0} &&
            MakeOsageKey(7, .0005f) == OsageKey{7, 1} &&
            MakeOsageKey(7, -.0005f) == OsageKey{7, 0xffffffffu},
        "Wrong signed half-frame key");
  for (float f : {std::numeric_limits<float>::quiet_NaN(),
                  std::numeric_limits<float>::infinity(), 3.e6f, -3.e6f})
    Check(!MakeOsageKey(7, f), "Invalid frame became a valid cache key");
  const auto parent = Mul(Translate({4, 8, 2}), Scale({.5f, 2, 1}));
  const auto local = OsageLocal::Capture(parent, {5, 9, 2}, {2, 3, 0}, {}, .2f);
  Check(local.point.x == .5f && local.point.y == 2 && local.velocity.x == 1 &&
            local.velocity.y == 6,
        "Expected transpose, not affine inverse");
  Vec p{}, v{};
  local.Restore(parent, p, v);
  Check(p.x == 4.25f && p.y == 12 && v.x == .5f && v.y == 12,
        "Translation leaked into velocity");
}

// 250845 使用脚本起点的纳秒差，不应将播放速率乘入配置和快照的查询帧。
void LookupClock() {
  std::vector<std::uint8_t> bytes;
  // 同一槽的动作先以 0.5 倍速启动，再以 2 倍速启动，均使用零时刻的 SET_PLAYDATA。
  for (const int word : {0x15122517, 1, 0,      8, 0, 1, 1, 100000, 7, 0, 1, 0,
                         500,        1, 166666, 7, 0, 1, 0, 2000,   0})
    for (int bit = 0; bit < 32; bit += 8)
      bytes.push_back(static_cast<std::uint8_t>(word >> bit));
  const auto timeline = ChartTimeline::Project(DscScript::Decode(bytes), 1);
  Check(timeline.motions.size() == 2, "Missing scripted motion");
  const auto& slow = timeline.motions[0];
  const auto& fast = timeline.motions[1];
  Check(slow.SkinFrame() == 60 && fast.SkinFrame() == 100 &&
            std::abs(slow.frame - 30.f) < .001f &&
            std::abs(fast.frame - 200.f) < .001f,
        "Playback rate leaked into the fixed lookup key");
}

// 位于 X=100 米时相邻 float 相隔约 7.6 微米。差分误差会被 1/h 放大，
// 位置和速度分别按当前绝对坐标的精度判定，近原点的样例仍用亚微米容差。
float Resolution(float translation) {
  const float x = std::abs(translation) + .12f;
  return std::max(1.e-7f, std::nextafter(x, x + 1) - x);
}
}  // namespace

// 独立测试只使用 Physics 已有的测试入口。默认每链一节、各有一个独立物件。
struct OsageFixture {
  Physics::Impl sim;

  explicit OsageFixture(int count = 1) {
    sim.raw_osage = true;
    sim.objects.resize(count);
    sim.scratch.resize(count);
    sim.hair_levels.resize(1);
    for (int i = 0; i < count; ++i) {
      auto& c = sim.chains.emplace_back();
      c.first = i;
      c.source = i;
      c.head = true;
      c.reference = c.frame = c.local = Identity();
      // 下方显式执行 ConstrainChain，必须按分阶段装配，避免在 FinishHair
      // 的合并槽再乘一次 h。合并槽的独立半步由 osage_solver_test 核对。
      c.settings.route.full = true;
      c.settings.air = .7f;
      c.settings.friction = .5f;
      c.settings.cancel = 1;
      auto& node = c.nodes.emplace_back();
      node.span = .12f;
      node.weight = node.mass = 1;
      node.limits = kFreeHinge;
      node.rotation = Identity();
      sim.hair_levels[0].push_back(i);
      sim.hair_roots.push_back(i);
    }
    sim.levels = sim.hair_levels;
    sim.ClearState();
    sim.current.tick = 17;
  }

  // 表中同一动作的两个小数帧可能量化到同一棵树的同一键，必须原位替换载荷。
  void KeyReference(const std::filesystem::path& path) {
    const auto rows = Read<7>(path / "cache" / "key-tests.csv");
    Check(rows.size() == 7, "Incomplete key tests");
    for (const auto& row : rows) {
      const auto motion = static_cast<std::uint32_t>(row[0]);
      const auto frame = static_cast<float>(row[1]);
      const auto key = MakeOsageKey(static_cast<int>(motion), frame);
      Check(frame * 1000.f == row[2] &&
                key == OsageKey{motion, static_cast<std::uint32_t>(row[3])},
            "Cache key quantization mismatch");
      Check(sim.prepared_hair[0].Contains(*key) == (row[4] != 0),
            "Cache key collision mismatch");
      auto& local = sim.current.local[0];
      local.point.x = static_cast<float>(row[6]);
      sim.current.has_local[0] = 1;
      sim.SavePreparedHair(*key);
      local = {};
      sim.RequestHair(*key);
      Check(sim.prepared_hair[0].Size() == static_cast<size_t>(row[5]) &&
                sim.ConsumeHair() && local.point.x == row[6],
            "Cache replacement mismatch");
    }
    std::cout << "OSG keys=" << rows.size()
              << " distinct=" << sim.prepared_hair[0].Size() << '\n';
  }

  // 170D0540 逐链查询。一个物件从 OPD 转回实时，不影响另一个物件的命中。
  void Prepared() {
    constexpr OsageKey key{42, 17000};
    auto& state = sim.current;
    const Opd clip{};
    state.local[0] = {{1, 2, 3}, {4, 5, 6}, {.1f, .2f, .3f}, .4f};
    state.has_local[0] = 1;
    sim.chains[1].recorded = true;
    sim.objects[1].clips = {&clip};
    sim.SavePreparedHair(key);
    state.local[0].point.x = 7;
    sim.SavePreparedHair(key);
    Check(sim.prepared_hair[0].Size() == 1, "Duplicate entry for one key");
    sim.ClearState();
    state.tick = 18;
    sim.RequestHair(key);
    Check(sim.ConsumeHair() && state.local[0].point.x == 7,
          "Absolute playback tick incorrectly included in the key");
    state.tick = 17;
    state.local[0].point.x = 0;
    sim.objects[1].clips.clear();
    sim.RequestHair(key);
    sim.RequestHair(OsageKey{42, 17001});
    Check(sim.ConsumeHair() && state.has_local[0] &&
              state.local[0].point.x == 7 && !state.has_local[1],
          "Unmatched request cancelled a valid chain snapshot");
    sim.objects[1].clips = {&clip};
    state.local[1].span = .6f;
    sim.RequestHair(key);
    Check(sim.ConsumeHair() && state.has_local[0] && !state.has_local[1] &&
              state.local[1].span == .6f,
          "Restored an OPD-only slot");
    const auto& local = state.local[0];
    Check(local.point.x == 7 && local.velocity.y == 5 &&
              local.angles.z == .3f && local.span == .4f,
          "Wrong payload after replacement or rewind");
    sim.objects[1].clips.clear();
    sim.Reset();
    state.tick = 17;
    sim.RequestHair(key);
    Check(sim.prepared_hair[0].Size() == 0 && !sim.ConsumeHair() &&
              !state.has_local[0],
          "Reset retained an old actor's hair");
  }

  // 混合装备中头发、身体和衣料各自保存自由点。一个衣料物件的两条链
  // 共享动作键，仍必须能一条命中、一条未命中，OPD 物件不参与恢复。
  void MixedEquipment() {
    constexpr OsageKey full{8, 0}, partial{8, 3000};
    sim.hair_levels = {{0}};
    for (int i : {1, 2, 3, 4})
      sim.chains[i].head = false;
    sim.chains[1].external = "c_opai_l_osg";
    sim.chains[2].external = "c_strap_l_osg";
    sim.chains[3].source = sim.chains[2].source;
    const Opd recorded{};
    sim.objects[4].clips = {&recorded};
    sim.chains[4].recorded = true;
    auto& state = sim.current;
    for (int i = 0; i < 5; ++i) {
      state.parents[i] = Identity();
      state.particles[i] = {
          {.12f, 0, 0}, {0, .01f * (i + 1), 0}, {1, 0, 0}, .12f};
    }
    sim.CaptureHair(1);
    sim.SavePreparedHair(full);
    Check(sim.HasPreparedHair(full) && !sim.prepared_hair[4].Contains(full),
          "Realtime snapshot included OPD or omitted equipment");
    for (int i : {0, 1, 2, 3})
      Check(sim.prepared_hair[i].Contains(full),
            "Unprepared equipment chain " + std::to_string(i));

    state.has_local[3] = 0;
    sim.SavePreparedHair(partial);
    Check(!sim.HasPreparedHair(partial),
          "A missing sibling was counted as a prepared snapshot");
    sim.ClearState();
    state.has_local[3] = 1;
    state.local[3].point.x = 7;
    state.particles[3].tip.x = 8;
    state.particles[4].tip.x = 9;
    sim.RequestHair(partial);
    Check(
        sim.ConsumeHair() && state.snapshot &&
            sim.restored_chains == std::vector<unsigned char>{1, 1, 1, 0, 0} &&
            sim.ChainRebased(1) && sim.ChainRebased(2) && !sim.ChainRebased(3),
        "Partial hit was expanded to the object or the whole actor");
    const PhysicsPose skin;
    const Mat root = Mul(Translate({1, 2, 3}), RotZ(kPi * .5f));
    sim.RestoreSnapshots({skin, root, {}, nullptr, {}});
    for (int i : {0, 1, 2}) {
      const auto& p = state.particles[i];
      Check(Length(p.tip - Vec{1, 2.12f, 3}) < 1.e-6f &&
                Length(p.velocity - Vec{-.01f * (i + 1), 0, 0}) < 1.e-6f,
            "Local point or velocity was lost during equipment restore");
    }
    Check(state.local[3].point.x == 7 && state.particles[3].tip.x == 8 &&
              state.particles[4].tip.x == 9 && !sim.ConsumeHair(),
          "Snapshot overwrote an unmatched sibling or replayed twice");
    sim.ClearState();
    Check(!state.snapshot &&
              std::ranges::all_of(sim.restored_chains,
                                  [](unsigned char hit) { return hit == 0; }) &&
              sim.HasPreparedHair(full),
          "Resetting playback leaked hit flags or cleared prepared equipment");
  }

  // 子链在数组中排在父链之前。分阶段入口冻结恢复时的父骨，合并入口
  // 使用父骨完成接触后的矩阵。同一局部快照只能变换一次。
  void SnapshotParent(bool combined) {
    for (auto& chain : sim.chains)
      chain.settings.route.full = !combined;
    constexpr OsageKey key{19, 5000};
    sim.chains[0].head = sim.chains[1].head = false;
    sim.chains[0].parent = 1;
    sim.chains[0].end_parent = true;
    sim.chains[0].depth = 1;
    sim.hair_levels.clear();
    sim.hair_roots = {1, 1};
    sim.levels = {{1}, {0}};
    auto& state = sim.current;
    state.local[1] = {{0, .12f, 0}, {}, {0, 0, kPi * .5f}, .12f};
    state.local[0] = {{.12f, 0, 0}, {.006f, -.002f, .001f}, {}, .12f};
    state.has_local = {1, 1};
    sim.SavePreparedHair(key);
    sim.ClearState();
    sim.runtime_step = true;
    sim.precomputed = true;
    sim.entry_tick = 5;
    sim.hair_entries[5].frame = 5;
    MotionLayer layer;
    layer.motion_id = 19;
    layer.frame = layer.skin_frame = 5;
    const PhysicsPose skin;
    const Mat root = Translate({2, 1, -4});
    const Frame input{skin, root, {}, nullptr, {&layer, 1}};
    sim.PrepareHairEntry(input, 1, false, root);
    Check(state.snapshot && sim.restored_chains[0] && sim.restored_chains[1],
          "Actor without hair skipped the skirt snapshot");
    sim.RestoreSnapshots(input);
    const Vec tip{2, combined ? .76f : 1.24f, -4};
    const Vec speed =
        combined ? Vec{-.002f, -.006f, .001f} : Vec{.002f, .006f, .001f};
    auto unchanged = [&] {
      const auto& p = state.particles[0];
      return Length(p.tip - tip) < 1.e-6f &&
             Length(p.velocity - speed) < 1.e-6f;
    };
    if (combined)
      Check(Length2(state.particles[0].tip) == 0,
            "Merged child restored before its parent finished");
    else
      Check(unchanged(), "Child did not use the restored parent end");

    // 模拟父链碰撞后转到反向。两条路径都从新挂点求力，但恢复参考不同。
    sim.scratch[1].world = Mul(root, RotZ(-kPi * .5f));
    state.parents[0] = Identity();
    sim.PredictChain(0, input, false);
    Check(unchanged() &&
              Length(Pos(state.parents[0]) - Vec{2, .88f, -4}) < 1.e-6f,
          "Child restored with the wrong parent phase");
  }

  // 父裙链旋转且动画根平移。子链以 90% 跟随根的平移，父段旋转只改变
  // 约束起点，不能把同一旋转再次叠加到积分前的自由点或速度。
  void ChildFollowsRoot() {
    sim.runtime_step = true;
    sim.levels = {{1}, {0}};
    sim.hair_levels.clear();
    sim.hair_roots = {1, 1};
    auto& child = sim.chains[0];
    child.head = sim.chains[1].head = false;
    child.parent = 1;
    child.end_parent = true;
    child.depth = 1;
    child.settings.cancel = .9f;
    auto& state = sim.current;
    state.parents[0] = Translate({.12f, 0, 0});
    state.parents[1] = Identity();
    state.particles[1] = {{0, .12f, 0}, {}, {0, 1, 0}, .12f};
    state.particles[0] = {{.24f, 0, 0}, {.001f, 0, 0}, {1, 0, 0}, .12f};
    const PhysicsPose skin;
    const Mat root = Translate({.05f, 0, 0});
    sim.SolveChains({skin, root, {}, nullptr, {}}, {});
    const auto& step = sim.scratch[0];
    Check(Length(step.input_tip - Vec{.285f, 0, 0}) < 1.e-6f &&
              Length(step.input_velocity - Vec{.001f, 0, 0}) < 1.e-6f &&
              Pos(state.parents[0]).y > .1f,
          "Child followed its swinging segment instead of the animation root");
  }

  // 呈现间隔跨过同动作入口时，按脚本键消费一次。随后服装参数仍沿用该起帧，
  // 但没有新的 SET_MOTION，不能每次显示都把实时解重置为静止预演。
  void CrossedEntry() {
    sim.runtime_step = true;
    sim.precomputed = true;
    sim.entry_tick = 17;
    sim.motion_starts = {17};
    auto& entry = sim.hair_entries[17];
    entry.frame = 13;
    entry.time = 16.75 / 60;
    entry.continuing = true;
    auto& state = sim.current;
    state.tick = 18;
    state.local[0] = {{1, 2, 3}, {.01f, 0, 0}, {}, .1f};
    state.has_local[0] = 1;
    sim.SavePreparedHair({42, 13000});
    state.local[0] = {};
    MotionLayer layer;
    layer.motion_id = 42;
    layer.skin_frame = 13;
    layer.frame = 14.25;
    const PhysicsPose skin;
    const Mat root = Translate({3, 0, 1});
    const Frame input{skin, root, {}, nullptr, {&layer, 1}};
    sim.carrier_change.head_cut = true;
    sim.GatherAnchors(input);
    Check(sim.restore_anchors.empty(), "Runtime reprojected restored hair");
    sim.PrepareHairEntry(input, 1.6f, false, root);
    Check(state.snapshot && state.local[0].point.x == 1 &&
              state.local[0].velocity.x == .01f &&
              state.hair_blend.local.empty(),
          "Missed a crossed same-motion entry or applied a display blend");
    sim.entry_tick = -1;
    sim.carrier_change = {};
    state.snapshot = false;
    state.local[0].point.x = 9;
    sim.PrepareHairEntry(input, .25f, false, root);
    Check(!state.snapshot && state.local[0].point.x == 9,
          "Repeated the same snapshot without a new motion request");
  }

  // 分别检查非方形台阶、显式关闭地面、独立文件覆盖、未配置舞台四种输入。
  // 这里不加载模型，直接核对预演与运行时共用的场次解析结果。
  static void StageRings(const Rom& rom) {
    Physics physics;
    physics.impl_ = std::make_unique<Physics::Impl>();
    Song song;
    song.fields = {{1, "STGPV004S01"}, {2, "STGPV269S03"}};
    ChartTimeline timeline;
    timeline.fields = {{0., 1}, {1., 2}, {2., 3}};
    physics.LoadStage(rom, song, timeline);
    const auto& cues = physics.impl_->cues;
    const auto* step = cues.at(0.);
    Check(step && step->x == -1 && std::abs(step->z + .867188f) < 1.e-6f &&
              step->width == 2 && std::abs(step->height - 1.054688f) < 1.e-6f,
          "Unexpected stage_data rectangle");
    Check(step->Floor({-1.125f, 0, 0}, .125f) == .59375f &&
              step->Floor({1.01f, 0, 0}, .125f) == .125f,
          "Bad inner/outer heights or asymmetric radius expansion");
    const auto* disabled = cues.at(1.);
    Check(disabled && disabled->inside == -1000 && disabled->outside == -1000 &&
              !cues.at(2.),
          "Disabled or absent stage introduced a floor");

    // 本记录独立文件明确设置内外地面为 0，覆盖舞台表中的两级台阶。
    const auto* source = rom.Find(44);
    const auto* record = rom.FindStage("STGD2PV044S03");
    Check(source && record && record->ring.inside > .5f &&
              record->ring.outside == .46875f,
          "Missing explicit collision reference");
    timeline.fields = {{0., 38}};
    physics.LoadStage(rom, *source, timeline);
    const auto* explicit_stage = cues.at(0.);
    Check(explicit_stage && explicit_stage->inside == 0 &&
              explicit_stage->outside == 0,
          "stage_data unexpectedly replaced a collision file");
  }

  // transition/one-link.csv 的初始点向下，切场后挂点绕 Z 轴转 90 度。
  // 只注入接触标志，重力、约束、速度回写和局部缓存均走实际解算器。
  std::array<double, 17> OneLink(float h, float x, float y, bool hit) {
    sim.ClearState();
    auto& state = sim.current;
    auto& p = state.particles[0];
    const Vec old{0, -.12f, 0};
    p = {old, {.02f, 0, 0}, {0, -1, 0}, .12f};
    sim.scratch[0].local_angles = {0, 0, -kPi * .5f};
    state.parents[0] = Identity();
    sim.CaptureHair(1);
    auto& gravity = state.external.gravity_override.current;
    gravity.active = true;
    gravity.force = {0, -.005f, 0};
    sim.carrier_change.head_cut = true;
    const Mat anchor = Mul(Translate({x, y, 0}), RotZ(kPi * .5f));
    const PhysicsPose skin;
    sim.PredictChain(0, {skin, anchor, {}, nullptr, {}}, false);
    const auto start = p.tip;
    const float restored_vy = p.velocity.y;
    sim.ConstrainChain(0, h);
    auto& link = sim.scratch[0];
    link.hit = hit;
    sim.FinishHair(0, h);
    sim.CaptureHair(h);
    const auto raw = OsageVelocity(p.tip, start, h, 1).raw;
    const auto& local = state.local[0];
    const Vec wrong = (p.tip - old) / h;
    return {start.x,       start.y,          restored_vy,      gravity.force.y,
            link.dv.y,     p.tip.x,          p.tip.y,          raw.x,
            raw.y,         p.velocity.x,     p.velocity.y,     local.point.x,
            local.point.y, local.velocity.x, local.velocity.y, wrong.x,
            wrong.y};
  }

  // 每个字段独立比较。末两列是错误起点的反例，不能作为实际反馈速度。
  void LinkReference(const std::filesystem::path& path) {
    const auto rows = Read<21>(path / "one-link.csv");
    Check(rows.size() == 18, "Incomplete single-link tests");
    double position_peak = 0, speed_peak = 0;
    for (const auto& row : rows) {
      const float h = static_cast<float>(row[0]);
      const float x = static_cast<float>(row[1]);
      const float y = static_cast<float>(row[2]);
      const auto values = OneLink(h, x, y, row[3] != 0);
      const float eps = 2 * std::max(Resolution(x), Resolution(y));
      for (size_t i = 0; i < values.size(); ++i) {
        const double error = std::abs(values[i] - row[4 + i]);
        const bool speed = (i >= 7 && i <= 10) || i >= 13;
        const double tolerance = (i >= 2 && i <= 4) ? 1.e-7
                                 : speed            ? eps / h
                                                    : eps;
        Check(error <= tolerance,
              "Single-link mismatch h=" + std::to_string(h) + " X=" +
                  std::to_string(x) + " column=" + std::to_string(5 + i));
        if (i < 15 && !(i >= 2 && i <= 4)) {
          double& peak = speed ? speed_peak : position_peak;
          peak = std::max(peak, error);
        }
      }
    }
    std::cout << "OSG single-link=" << rows.size()
              << " peak_m=" << position_peak
              << " peak_m_per_step=" << speed_peak << '\n';
  }
};

// 无参运行只依赖合成数据。可依次传入本机 physics/transition 目录和 ROM 目录。
int TestTransition(int argc, char** argv) {
  CheckPrimitives();
  LookupClock();
  OsageFixture{2}.Prepared();
  OsageFixture{5}.MixedEquipment();
  OsageFixture{2}.SnapshotParent(false);
  OsageFixture{2}.SnapshotParent(true);
  OsageFixture{2}.ChildFollowsRoot();
  OsageFixture{}.CrossedEntry();
  OsageFixture test;
  const auto step = test.OneLink(1, 3, 2, false);
  Check(std::abs(step[9] + .00033608) < 5.e-7 &&
            std::abs(step[10] - .00897479) < 5.e-7,
        "Recovery used the pre-cut position");
  const auto contact = test.OneLink(1, 3, 2, true);
  Check(contact[9] == .5 * step[9] && contact[10] == .5 * step[10],
        "Synthetic contact applied the wrong damping");
  if (argc > 1) {
    OsageFixture{}.KeyReference(argv[1]);
    test.LinkReference(argv[1]);
  }
  if (argc > 2)
    OsageFixture::StageRings(Rom::Open(argv[2]));
  std::cout << "OSG transition passed\n";
  return 0;
}
}  // namespace anydiva::rig

int main(int argc, char** argv) {
  try {
    return anydiva::rig::TestTransition(argc, argv);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
