#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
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
using namespace solver;

// 测试失败时保留首个不一致阶段，便于区分预测、接触和恢复路径。
void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 受控输入只涉及刚体变换，采用与原始轨迹相同的单精度比较上限。
void CheckNear(Vec actual, Vec expected, const char* message) {
  Check(Length(actual - expected) < 1.e-6f, message);
}

// 取原始 CSV 的指定列。数值无效或缺少列时拒绝将空样本算入精度统计。
std::vector<std::vector<std::string>> Read(const std::filesystem::path& path,
                                           size_t count) {
  std::ifstream in(path);
  std::string line;
  Check(bool(std::getline(in, line)), "Missing osage reference");
  std::vector<std::vector<std::string>> rows;
  while (std::getline(in, line)) {
    std::istringstream input(line);
    auto& row = rows.emplace_back();
    std::string column;
    while (std::getline(input, column, ','))
      row.push_back(column);
    Check(row.size() == count, "Unexpected osage reference layout");
  }
  return rows;
}

// CSV 中每组三维量按 X、Y、Z 连续排列，col 指向 X 的从零起始列号。
Vec ReadVector(const std::vector<std::string>& row, int col) {
  return {std::stof(row[col]), std::stof(row[col + 1]),
          std::stof(row[col + 2])};
}

// 将一列向量的单精度回放结果与独立计算的双精度表比较，单位为米或米每步。
void Compare(const std::vector<std::string>& row, int col, Vec actual,
             float& peak) {
  const float error = Length(actual - ReadVector(row, col));
  Check(error < 1.e-6f, "OSG trace differs by more than 1 micrometre");
  peak = std::max(peak, error);
}

// 以 velocity 的独立单精度样例核对计时和速度回写。keep 列包含实验性的非零 b，
// 直接作为已合成系数传给速度函数，不把该样例假设写入实际角色参数。
void CheckVelocityTables(const std::filesystem::path& path) {
  const auto steps = Read(path / "step.csv", 10);
  const auto caps = Read(path / "caps.csv", 4);
  const auto feedback = Read(path / "feedback.csv", 22);
  Check(steps.size() == 13 && caps.size() == 9 && feedback.size() == 13,
        "Incomplete velocity tables");
  for (const auto& row : steps) {
    OsageClock clock;
    clock.base = std::stof(row[2]);
    clock.merged_ratio =
        OsageClock::MergedRatio(std::stof(row[4]), std::stof(row[5]));
    clock.script_delta_s = std::stof(row[6]);
    const float h = clock.Step(std::stof(row[3]), !std::stoi(row[1]),
                               std::stoi(row[7]) != 0);
    Check(clock.merged_ratio == std::stof(row[8]) && h == std::stof(row[9]),
          "Original time correction or merged ratio mismatch");
  }
  for (const auto& row : caps)
    Check(OsageSpeedLimit(std::stof(row[0])) == std::stof(row[1]),
          "Velocity threshold mismatch");
  float peak = 0.f;
  for (const auto& row : feedback) {
    const auto speed = OsageVelocity(ReadVector(row, 2), {}, std::stof(row[1]),
                                     std::stof(row[12]));
    Compare(row, 9, speed.raw, peak);
    Compare(row, 13, speed.damped, peak);
    Compare(row, 18, speed.limited, peak);
  }
  std::cout << "OSG velocity steps=" << steps.size() << " caps=" << caps.size()
            << " feedback=" << feedback.size() << " peak=" << peak << '\n';
}
}  // namespace

// 构造无外力的受控发束，调用与演员固定步相同的阶段调度，不另写一份参考求解器。
struct OsageFixture {
  Physics::Impl sim;
  PhysicsPose skin;
  Mat model = Identity();
  std::vector<MotionLayer> layers;

  // 单位挂点、单节自由链。默认没有 OPD 及舞台输入。
  OsageFixture() {
    sim.objects.resize(1);
    sim.levels = {{0}};
    sim.hair_levels = sim.levels;
    sim.hair_roots = {0};
    auto& c = sim.chains.emplace_back();
    c.head = true;
    c.reference = c.frame = c.local = Identity();
    c.settings.route.full = true;  // 本合成物件默认遍历完整阶段表。
    c.settings.air = .6f;
    c.settings.friction = 1.f;
    c.nodes.resize(1);
    auto& node = c.nodes.front();
    node.rotation = Identity();
    node.span = .04f;
    node.mass = node.weight = 1;
    node.radius = .01f;
    node.limits = kFreeHinge;
  }

  // 初始倾斜只改变节点排布，不改变根矩阵，便于测试首节 Z 角越界。
  void Reset(float tilt) {
    auto& c = sim.chains[0];
    sim.scratch.assign(c.nodes.size(), {});
    sim.ClearState();
    sim.current.parents[0] = Identity();
    const Vec axis = Axis(RotZ(tilt));
    Vec tip{};
    for (size_t j = 0; j < c.nodes.size(); ++j) {
      const auto length = c.nodes[j].span;
      tip += axis * length;
      sim.current.particles[j] = {tip, {}, axis, length};
    }
  }

  // h 是一个固定步内的位移倍率。调用一次真实的层级调度，不拆成多个子步。
  void Step(float h, OsageClock clock = {}) {
    sim.IntegrateChains({skin, model, {}, nullptr, layers, clock}, false, h);
  }

  // 中间列分别在 47E62B 反向限长后和 47E693 正向投影后对比。
  // 从同一份旧状态开始跑完整调度，不让阶段探针的副作用影响最终列。
  void CheckStages(const std::vector<std::vector<std::string>>& rows,
                   size_t first, float h, float& peak) {
    const auto state = sim.current;
    const auto scratch = sim.scratch;
    sim.PredictChain(0, {skin, model, {}, nullptr, layers}, false);
    for (size_t j = 0; j < scratch.size(); ++j)
      Compare(rows[first + j], 13, sim.scratch[j].predicted, peak);
    sim.ConstrainChain(0, h);
    for (size_t j = 0; j < scratch.size(); ++j)
      Compare(rows[first + j], 16, sim.scratch[j].predicted, peak);
    sim.current = state;
    sim.scratch = scratch;
  }

  // 取 RINITM516 的模型长度、质量与 Y/Z 限位。与 trace.py 一致关闭根轴向力和风。
  void Reference(const std::filesystem::path& root) {
    const auto nodes = Read(root / "example-input.csv", 12);
    Check(nodes.size() == 3, "Missing RINITM516 node");
    auto& c = sim.chains.front();
    c.nodes.resize(nodes.size());
    for (size_t j = 0; j < nodes.size(); ++j) {
      auto& node = c.nodes[j];
      const auto& row = nodes[j];
      node.span = std::stof(row[4]);
      node.weight = std::stof(row[5]);
      node.mass = node.weight - (node.weight - 1) * std::stof(row[6]);
      node.radius = std::stof(row[7]);
      for (int k = 0; k < 4; ++k)
        node.limits[k] = std::stof(row[8 + k]) * kPi / 180.f;
    }
    const auto rows = Read(root / "live-check.csv", 32);
    Check(rows.size() == 21, "Incomplete live reference");
    const auto velocity = root.parent_path() / "transition" / "velocity";
    std::vector<std::vector<std::string>> speeds;
    if (std::filesystem::is_directory(velocity)) {
      CheckVelocityTables(velocity);
      speeds = Read(velocity / "rin516.csv", 13);
      Check(speeds.size() == rows.size(), "Incomplete RIN516 feedback");
    }
    float peak = 0.f;
    for (size_t first = 0; first < rows.size(); first += nodes.size()) {
      const auto& start = rows[first];
      if (std::stoi(start[2]) == 1)
        Reset(std::stof(start[1]) * kPi / 180.f);
      CheckStages(rows, first, std::stof(start[0]), peak);
      auto before = sim.current.particles;
      Step(std::stof(start[0]));
      Mat expected_frame = Identity();
      for (size_t j = 0; j < nodes.size(); ++j) {
        const auto& row = rows[first + j];
        Check(std::stoul(row[3]) == j + 1, "Bad OSG node ordinal");
        const auto& p = sim.current.particles[j];
        const auto& link = sim.scratch[j];
        Compare(row, 4, before[j].tip, peak);
        Compare(row, 7, link.dv, peak);
        Compare(row, 10, before[j].tip + (before[j].velocity + link.dv), peak);
        Compare(row, 19, Pos(link.world), peak);
        // 由参考表的局部角度累积方向，检查临时姿态没有覆盖最终的限角骨矩阵。
        const float y = std::stof(row[22]) * kPi / 180.f;
        const float z = std::stof(row[23]) * kPi / 180.f;
        CheckNear(link.local_angles, {0, y, z}, "Wrong local angle snapshot");
        expected_frame = Mul(Mul(expected_frame, RotZ(z)), RotY(y));
        CheckNear(Axis(link.world), Axis(expected_frame),
                  "Wrong local hinge orientation");
        // 这组无接触样本的二次限长只改距离。若最终 X 轴偏离投影方向，
        // 应当能在 clipped 列找到对应的角度约束，包含 65 度起始倾角的前两节。
        const Vec projected = Unit(ReadVector(row, 16) - Pos(link.world));
        const bool changed = Length(Axis(link.world) - projected) > 1.e-6f;
        Check(changed == (std::stoi(row[24]) != 0), "Wrong hinge clipping");
        Check(std::abs(p.span - std::stof(row[25])) < 1.e-6f,
              "Wrong step length");
        Compare(row, 26, p.tip, peak);
        Compare(row, 29, p.velocity, peak);
        if (!speeds.empty()) {
          const auto& feedback = speeds[first + j];
          Compare(feedback, 5, before[j].velocity + link.dv, peak);
          Compare(feedback, 8, p.velocity, peak);
        }
      }
    }
    std::cout << "OSG live reference rows=" << rows.size() << " peak=" << peak
              << '\n';
  }

  // 参考表的首帧不会主动拉长相邻段。给长短不同的两节施加不同速度，
  // 检查反向约束只动第一节，且在 h 缩放之前完成。
  void ReverseProjection() {
    auto& chain = sim.chains.front();
    chain.nodes.resize(2, chain.nodes.front());
    chain.nodes[1].span = .06f;
    Reset(0);
    sim.current.external.gravity_override.current.active = true;
    sim.current.particles[0].velocity.x = -.02f;
    sim.current.particles[1].velocity.x = -.005f;
    sim.PredictChain(0, {skin, model, {}, nullptr, layers}, false);
    CheckNear(sim.scratch[0].predicted, {.037f, 0, 0},
              "Wrong reverse segment length");
    CheckNear(sim.scratch[1].predicted, {.097f, 0, 0},
              "Reverse pass moved the tail");
    CheckNear(sim.current.particles[0].tip, {.04f, 0, 0},
              "Reverse pass overwrote old tip");
    sim.ConstrainChain(0, .5f);
    CheckNear(sim.scratch[0].predicted, {.0385f, 0, 0},
              "Step applied before reverse pass");
    CheckNear(sim.scratch[1].predicted, {.0985f, 0, 0},
              "Wrong tail projection");
  }

  // 47EF3C 的常规跟随只改变位置。零步长隔离重力和接触，
  // 重复采样同一挂点时不能再加一次补偿。负的根配置才回退到动态值。
  void Follow() {
    auto& chain = sim.chains.front();
    chain.anchor = "anchor";
    chain.follow_group = OsageMotion::Follow::kHair;
    const Mat anchor = Mul(Translate({.03f, .01f, -.02f}), RotZ(kPi * .5f));
    skin[chain.anchor] = anchor;
    const Vec velocity{.02f, -.01f, .005f};

    struct Case {
      float fixed, dynamic, applied;
    };

    for (auto [fixed, dynamic, applied] : std::array{
             Case{.25f, .75f, .25f}, Case{.25f, 1, 1}, Case{-1, .6f, .6f},
             Case{0, .75f, 0}, Case{-1, -.25f, 0}, Case{-1, 1.25f, 1.25f}}) {
      Reset(0);
      chain.settings.cancel = fixed;
      auto& follow = sim.current.follow.values;
      follow[OsageMotion::Follow::kHair] = dynamic;
      follow[OsageMotion::Follow::kOuter] = 1;
      auto& point = sim.current.particles.front();
      point.velocity = velocity;
      const Vec target =
          Lerp(point.tip, TransformPoint(anchor, point.tip), applied);
      for (int repeat = 0; repeat < 2; ++repeat) {
        Step(0);
        CheckNear(point.tip, target,
                  "Wrong move_cancel priority or repeated compensation");
        CheckNear(point.velocity, velocity, "Normal follow rotated velocity");
        CheckNear(Pos(sim.current.parents[0]), Pos(anchor),
                  "Follow missed parent update");
      }
    }
  }

  // 沿用 591D20 的父子依赖，显示补偿只检查直接挂接。OPD 与碰撞档可以同秒切换。
  void DisplayAttachments() {
    const auto seed = sim.chains.front();
    sim.chains.assign(5, seed);
    sim.scratch.resize(5);
    sim.levels.clear();
    sim.hair_levels.clear();
    for (int i = 0; i < 5; ++i) {
      auto& c = sim.chains[i];
      c.first = i;
      c.nodes[0].name = "bone" + std::to_string(i);
      c.nodes[0].rest = Identity();
      c.name = "end" + std::to_string(i);
      c.anchor = "anchor";
    }
    sim.chains[1].anchor = "bone0";
    sim.chains[3].anchor = "end0";
    sim.chains[4].anchor = "bone1";
    sim.Resolve();
    sim.ClearState();
    Check(sim.child_chains[0] == std::vector<int>{1, 3} &&
              sim.child_chains[1] == std::vector<int>{4},
          "Wrong direct attachment order");
    sim.scratch[0].world = Identity();
    sim.scratch[0].span = .04f;
    sim.display_frames = {Translate({.005f, 0, 0})};
    sim.chains[2].recorded = sim.chains[4].recorded = true;
    Check(sim.KeepsAttachments(0), "Unrelated OPD blocked root correction");
    for (int i : {1, 3}) {
      sim.chains[i].recorded = true;
      Check(!sim.KeepsAttachments(0), "Missed direct OPD attachment");
      sim.chains[i].recorded = false;
    }
    auto& profile = sim.chain_profiles.emplace_back();
    profile.emplace_back(3, sim.chains[3]);
    profile[0].second.settings.bodies.push_back(
        {1, "socket", {}, {}, {}, .01f, 1.f});
    sim.current.bindings = {1};
    sim.InstallBindings();
    sim.body_joints["socket"] = Translate({.022f, 0, 0});
    Check(!sim.KeepsAttachments(0), "Ignored child profile collision");
    sim.body_joints["socket"] = Translate({-.022f, 0, 0});
    Check(sim.KeepsAttachments(0), "Reused stale child collision pose");
    sim.body_joints["socket"] = Translate({.022f, 0, 0});
    sim.current.bindings = {0};
    sim.InstallBindings();
    Check(sim.KeepsAttachments(0), "Retained inactive child profile");

    // 4801C3 用静止长度推进尾骨。转动 0.05 弧度时尾骨约移 2 毫米，
    // 若误用压缩后的粒子长度，位移只剩 0.2 毫米，会漏过 OPD 保护。
    sim.scratch[0].span = .004f;
    sim.display_frames[0] = RotZ(.05f);
    sim.chains[1].recorded = true;
    Check(sim.KeepsAttachments(0), "Rotation displaced joint origin");
    sim.chains[3].recorded = true;
    Check(!sim.KeepsAttachments(0), "End attachment used particle span");
  }

  // 首节脱离球体后，锁定角度的第二节会跟着转动。若因此压入另一球体，
  // 仍要和原始端点比较，不能拿转动后的初始接触深度作为基准。
  void DisplayContact() {
    auto& c = sim.chains.front();
    c.nodes.resize(2, c.nodes.front());
    c.nodes[1].limits = {};
    Reset(0);
    sim.scratch[0].world = Identity();
    sim.scratch[1].world = Translate({.04f, 0, 0});
    sim.scratch[0].span = sim.scratch[1].span = .04f;
    c.settings.shapes.emplace_back(1, Vec{.04f, .017f, 0}, Vec{}, .01f);
    Check(sim.TryDisplayChain(0, Identity(), false, false),
          "Rejected clear display correction");
    const Vec tip = Pos(Shifted(sim.display_frames[1], .04f));
    Check(tip.y < -.005f, "Display correction missed locked child");
    c.settings.shapes.emplace_back(1, Vec{.08f, -.022f, 0}, Vec{}, .01f);
    Check(!sim.TryDisplayChain(0, Identity(), false, false),
          "Display correction introduced a new contact");
    CheckNear(sim.current.particles[1].tip, {.08f, 0, 0},
              "Display correction modified fixed-step state");
  }

  // 47EC20 使用真实挂点恢复位置和速度。父段在当前步转向后，子链必须等父段
  // 写骨，再按新的段末矩阵还原，不能对整组预先套用头骨位移。
  void RestoreHierarchy() {
    sim.chains[0].anchor = "anchor";
    Chain child = sim.chains[0];
    child.parent = 0;
    child.first = 1;
    child.end_parent = true;
    sim.chains.push_back(child);
    sim.hair_levels = sim.levels = {{0}, {1}};
    sim.hair_roots = {0, 0};
    sim.scratch.resize(2);
    sim.ClearState();
    auto& state = sim.current;
    state.tick = 1;
    state.last_visible = 0;
    const Mat old = Mul(Translate({.4f, .5f, .75f}), RotX(.37f));
    const Mat next = Mul(Translate({1.5f, 2, .25f}), RotZ(1.17f));
    const Mat attachment = Mul(Translate({.04f, 0, 0}), RotY(.6f));
    state.parents = {old, Mul(old, attachment)};
    const Vec velocity{.003f, -.002f, .004f};
    for (int i = 0; i < 2; ++i) {
      const Mat& parent = state.parents[i];
      state.particles[i] = {Pos(Shifted(parent, .04f)),
                            TransformVector(parent, velocity), Axis(parent),
                            .04f};
    }
    PhysicsPose joints{{"j_kao_wj", Translate({.25f, 0, 0})}, {"anchor", next}};
    const Frame moved{skin, model, {}, &joints, layers};
    sim.CaptureHair(1);
    sim.UpdateCarrier(moved, false);
    Check(sim.carrier_change.Rebase(true),
          "Head displacement did not request transport");
    const Mat solved = Mul(next, RotY(-.1f));
    for (int i = 0; i < 2; ++i) {
      sim.PredictChain(i, moved, false);
      const Mat parent = i ? Shifted(solved, .04f) : next;
      const auto& p = state.particles[i];
      CheckNear(p.tip, Pos(Shifted(parent, .04f)),
                "Wrong parent-local restored point");
      CheckNear(p.velocity, TransformVector(parent, velocity),
                "Translation leaked into velocity");
      CheckNear(sim.scratch[i].previous, Axis(parent),
                "Interpolation used the old reference");
      CheckNear(Pos(state.parents[i]), Pos(parent),
                "Restored parent position not synchronized");
      CheckNear(Axis(state.parents[i]), Axis(parent),
                "Restored parent rotation not synchronized");
      if (!i) {
        sim.scratch[0].world = solved;
        sim.scratch[0].span = .04f;
      }
    }
  }

  // 对同一个切换步分别从旧坐标与搬移后的坐标解算。无风且关闭普通重力时，
  // 新位置只差刚体变换，速度只能旋转。恢复步的非正 h 与普通暂停分别检查。
  void RecoveryStep() {
    const Mat anchor = Mul(Translate({1, .5f, -.25f}), RotZ(kPi * .5f));
    PhysicsPose joints{{"j_kao_wj", anchor}, {"anchor", anchor}};
    const Frame moved{skin, model, {}, &joints, layers};
    auto& chain = sim.chains.front();
    chain.anchor = "anchor";
    chain.settings.cancel = 1;
    auto start = [&] {
      Reset(0);
      sim.current.tick = 1;
      sim.current.last_visible = 0;
      sim.current.external.gravity_override.current.active = true;
      sim.current.particles[0].velocity = {0, .004f, 0};
      sim.CaptureHair(1);
    };
    for (float h : {0.f, .5f, 1.f, 1.5f}) {
      start();
      Step(h);
      const auto reference = sim.current.particles[0];
      start();
      sim.UpdateCarrier(moved, false);
      sim.IntegrateChains(moved, false, h);
      const auto& point = sim.current.particles[0];
      CheckNear(point.tip, TransformPoint(anchor, reference.tip),
                "Restored step moved twice");
      CheckNear(point.velocity,
                h > 0 ? TransformVector(anchor, reference.velocity) : Vec{},
                "Restored velocity used a pre-cut origin");
      ++sim.current.tick;
      sim.UpdateCarrier(moved, false);
      Check(!sim.carrier_change.Rebase(true),
            "Stationary parent repeated recovery");
    }
  }

  // 47FFAB 限角产生的速度在恢复时也要回写。强制转过直角，使位移超过整向量
  // 上限，验证限速后不回退至入射零速度，且局部缓存与最终姿态一致。
  void RecoveryFeedback() {
    auto& node = sim.chains[0].nodes[0];
    node.span = .4f;
    node.limits[2] = node.limits[3] = kPi * .5f;
    Reset(0);
    sim.current.external.gravity_override.current.active = true;
    sim.scratch[0].local_angles.x = .27f;
    sim.CaptureHair(1);
    sim.carrier_change.head_cut = true;
    Step(1);
    sim.CaptureHair(1);
    const auto& local = sim.current.local[0];
    CheckNear(local.point, {0, .4f, 0}, "Velocity limit moved the tip");
    CheckNear(local.velocity, Unit(Vec{-1, 1, 0}) * .2f,
              "Recovery discarded corrected velocity");
    CheckNear(local.angles, {.27f, 0, kPi * .5f},
              "Angle cache lost X or did not follow corrected bone");
  }

  // 两帧 OPD 使端点由 +X 转到 +Y。开始回放前有实时速度时不能清零，
  // 从未实时解算的链也不能由两帧之差凭空获得速度。
  void ReplayVelocity() {
    std::vector<std::uint8_t> data(20);
    data[8] = 12;
    data[12] = 2;
    data[16] = 1;
    for (auto v : {2, 6, 2, 0, 2, 6, 0, 2, 2, 6, 0, 0}) {
      data.push_back(static_cast<std::uint8_t>(v));
      data.push_back(0);
    }
    const auto clip = Opd::Decode(data, 12, 3, 1);
    Check(bool(clip), "Two-frame OPD did not decode");
    layers.resize(1);
    for (bool cached : {false, true}) {
      Reset(0);
      const Vec initial = cached ? Vec{.003f, -.004f, 0} : Vec{};
      sim.current.particles[0].velocity = initial;
      if (cached)
        sim.CaptureHair(1);
      sim.objects[0].clips = {clip.get()};
      for (int frame = 0; frame < 2; ++frame) {
        layers[0].frame = frame;
        Step(1);
        sim.CaptureHair(1);
        CheckNear(sim.current.particles[0].tip, clip->Tip(0, frame),
                  "OPD handoff did not play the clip");
        CheckNear(sim.current.particles[0].velocity, initial,
                  "OPD wrote a synthetic world velocity");
      }
      Check(sim.current.has_local[0] == cached,
            "OPD altered local snapshot validity");
      if (cached) {
        CheckNear(sim.current.local[0].point, {.04f, 0, 0},
                  "OPD overwrote live position");
        CheckNear(sim.current.local[0].velocity, initial,
                  "OPD overwrote live velocity");
      }
      sim.objects[0].clips.clear();
      Step(0);
      CheckNear(sim.current.particles[0].velocity, initial,
                "Zero-step handoff changed velocity");
    }
  }

  // runtime/run1 记录 3810 的左第 11 节。按 nodes-live.csv 从梢反向限长得到
  // predicted，父点取第 10 节的最终位置。两次命中均来自 arms-live.csv 的右臂。
  // 该节无角度约束，单独重放可隔离上游姿态、快照和渲染时钟的影响。
  void MergedArmContacts() {
    auto& c = sim.chains.front();
    c.settings.route = {};  // 类型 0 未进入阶段表，实际由槽 4 合并解算。
    c.nodes.front().span = .06f;
    c.nodes.front().radius = .04f;
    Position(c.frame, {-.42494994f, 1.1357101f, -.3512601f});
    c.settings.shapes.emplace_back(2, Vec{-.4971725f, 1.1302488f, -.38092354f},
                                   Vec{-.57997584f, 1.2483726f, -.26114818f},
                                   .039063f);
    c.settings.shapes.emplace_back(2, Vec{-.48778456f, 1.1147383f, -.40138057f},
                                   Vec{-.4832653f, 1.0797008f, -.5007549f},
                                   .042969f);
    for (bool runtime : {false, true}) {
      Reset(0);
      sim.runtime_step = runtime;
      auto& particle = sim.current.particles.front();
      particle.tip = {-.5683815f, 1.0476769f, -.47150028f};
      auto& link = sim.scratch.front();
      link.predicted = {-.5180037f, 1.0451629f, -.4566398f};
      sim.FinishHair(0, 1.65336f);
      Check(link.hit, "Missing upper arm or forearm contact");
      if (!runtime) {
        Check(std::abs(particle.span - .06f) < 1.e-6f,
              "Fixed-step guard changed");
        continue;
      }
      CheckNear(particle.tip, {-.4144748f, 1.0772456f, -.39006087f},
                "Merged arm contacts changed order or clamped twice");
      Check(std::abs(particle.span - .07094596f) < 1.e-6f,
            "Merged contact discarded the measured extension");
      CheckNear(particle.velocity, {.09308723f, .01788399f, .04925691f},
                "Merged contact feedback lost arm displacement");
    }
  }

  // 经真实 DSC 投影和舞台装载传入复位键。同刻先写倍率再撤销，下一拍继续跟随动作。
  void ScriptReset() {
    std::vector<std::uint8_t> bytes;
    for (int word : {0x16030121, 1, 0, 25, 70, 0, 0, 0, 1, 100000,
                     70, 0, 0, 500, 70, 0, 0, -1, 0})
      for (int bit = 0; bit < 32; bit += 8)
        bytes.push_back(std::uint8_t(std::uint32_t(word) >> bit));
    const auto timeline = ChartTimeline::Project(DscScript::Decode(bytes));
    Physics player;
    player.impl_ = std::make_unique<Physics::Impl>();
    player.LoadStage(Rom{}, Song{}, timeline);
    auto& state = *player.impl_;
    state.current.tick = 60;
    Check(timeline.OsageStep(0, 1) == 1 &&
              state.StepScale({skin, model, {}, nullptr, {}}) == 1,
          "Reset without a motion layer must use the base step");
    state.active = &state.presets["test"];
    auto& layer = layers.emplace_back();
    const Frame input{skin, model, {}, nullptr, layers};
    layer.rate = .75f;
    Check(state.StepScale(input) == .75f, "DSC reset lost the motion rate");
    ++state.current.tick;
    layer.rate = .25f;
    Check(state.StepScale(input) == .25f, "DSC reset froze the prior rate");
    state.current.tick = 59;
    Check(state.StepScale(input) == 0, "Zero step treated as a reset");
  }

  // 零步长保持惯性。动作混合强制一个整步，合并分支只允许一次碰撞和一次积分。
  void Timing() {
    auto& c = sim.chains.front();
    Reset(0);
    sim.current.particles[0].velocity = {0, .01f, 0};
    Step(0);
    Check(sim.current.particles[0].velocity.y == .01f &&
              sim.current.particles[0].tip.y == 0,
          "Paused hair advanced");
    Reset(0);
    Step(1);
    const auto full = sim.current.particles.front();
    Reset(0);
    layers.resize(2);
    layers.front().weight = .3f;
    Step(.25f);
    Check(Length(sim.current.particles[0].tip - full.tip) < 1.e-7f,
          "Blending did not restore unit step");
    layers.clear();
    Reset(0);
    c.settings.route.calc_type = 1;
    Step(1);
    Check(Length(sim.current.particles[0].tip - full.tip) < 1.e-7f,
          "Merged chain received a second prediction");
    OsageClock clock;
    clock.base = OsageClock::ScaledBase(1, 30, 60);
    clock.merged_ratio = .5f;
    Reset(0);
    Step(1, clock);
    const auto half = sim.current.particles[0];
    Reset(0);
    Step(.5f);
    CheckNear(sim.current.particles[0].tip, half.tip,
              "Merged slot ignored clock ratio");
    clock.base = OsageClock::ScaledBase(1, 120, 60);
    Reset(0);
    Step(1, clock);
    CheckNear(sim.current.particles[0].tip, full.tip,
              "Global ratio did not scale the merged clock");
    clock.script_delta_s = .015f;
    Reset(0);
    Step(.5f, clock);
    CheckNear(sim.current.particles[0].tip, full.tip,
              "Script correction lost actor multiplier");
    layers.resize(2);
    Reset(0);
    Step(.25f, clock);
    CheckNear(sim.current.particles[0].tip, full.tip,
              "Blend did not override script correction");
    layers.clear();
    c.settings.shapes.emplace_back(1, Vec{.03f, 0, 0}, Vec{}, .02f);
    Reset(0);
    Step(1);
    Check(sim.current.particles[0].span > .05f,
          "Merged contact lost extension");
    Reset(0);
    c.settings.route.calc_type = 0;
    Step(1);
    Check(std::abs(sim.current.particles[0].span - .04f) < 1.e-6f,
          "Staged chain missed post-contact length limit");
  }
};
}  // namespace anydiva::rig

// 可选参数指向本机逆向参考目录。无 ROM 环境仍检查阶段调度、跟随与恢复。
int main(int argc, char** argv) try {
  using anydiva::rig::OsageFixture;
  OsageFixture{}.ScriptReset();
  OsageFixture{}.Timing();
  OsageFixture{}.MergedArmContacts();
  OsageFixture{}.ReverseProjection();
  OsageFixture{}.Follow();
  OsageFixture{}.DisplayAttachments();
  OsageFixture{}.DisplayContact();
  OsageFixture{}.RestoreHierarchy();
  OsageFixture{}.RecoveryStep();
  OsageFixture{}.RecoveryFeedback();
  OsageFixture{}.ReplayVelocity();
  if (argc > 1) {
    anydiva::rig::OsageFixture reference;
    reference.Reference(argv[1]);
  }
  std::cout << "OSG solver passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
