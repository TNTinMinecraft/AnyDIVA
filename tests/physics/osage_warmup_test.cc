#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "physics/osage_pose.h"
#include "physics/osage_rotation.h"
#include "physics/osage_route.h"
#include "physics/osage_transition.h"
#include "physics/solver_force.h"
#include "physics/solver_internal.h"
#include "platform/number.h"

namespace anydiva::rig {
namespace {
using namespace solver;
using Row = std::map<std::string, std::string>;
constexpr int kRounds = 60;

// 失败时携带算例、轮次和节点，便于定位首次偏离的阶段。
void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 仅处理 warmup/trace.py 导出的无引号字段。按列名访问，拒绝缺项和重复列。
std::vector<Row> Read(const std::filesystem::path& path, std::size_t count) {
  std::ifstream in(path);
  std::string line;
  Check(bool(std::getline(in, line)), "Missing " + path.string());
  if (line.starts_with("\xef\xbb\xbf"))
    line.erase(0, 3);
  std::vector<std::string> keys;
  std::istringstream names(line);
  for (std::string key; std::getline(names, key, ',');)
    keys.push_back(key);
  std::vector<Row> rows;
  while (std::getline(in, line)) {
    std::istringstream fields(line);
    auto& row = rows.emplace_back();
    for (const auto& key : keys) {
      std::string value;
      Check(bool(std::getline(fields, value, ',')) && !value.empty() &&
                row.emplace(key, value).second,
            "Invalid field " + key + " in " + path.string());
    }
    Check(fields.eof(), "Extra column in " + path.string());
  }
  Check(in.eof() && rows.size() == count,
        "Wrong row count in " + path.string());
  return rows;
}

// CSV 以单精度回放，避免区域设置和宽松的字符串转换掩盖无效数据。
float Number(const Row& row, const std::string& key) {
  const auto& text = row.at(key);
  float value{};
  const auto* end = text.data() + text.size();
  const auto [pos, error] = platform::FromChars(text.data(), end, value);
  Check(error == std::errc{} && pos == end && std::isfinite(value),
        "Invalid number in " + key);
  return value;
}

// 表中的坐标单位为米，速度单位为米每步。raw_v 列与其他向量的分隔符不同。
Vec Vector(const Row& row, const std::string& prefix) {
  return {Number(row, prefix + "x"), Number(row, prefix + "y"),
          Number(row, prefix + "z")};
}

struct Example {
  const char* name;
  const char* object;
  const char* root;
  std::size_t nodes;
  bool sphere;
};

// 从导出的 OBJ 段长和 SKP 字段构造同一条链，质量、限角和逐节外力交给生产读取器。
void LoadChain(const Example& sample, const std::vector<Row>& inputs,
               Chain& chain) {
  chain.object = sample.object;
  chain.external = sample.root;
  Parameters params;
  for (const auto& row : inputs) {
    if (row.at("root") != sample.root)
      continue;
    const auto index = chain.nodes.size();
    Check(chain.object.starts_with(row.at("object") + "_atam_") &&
              Number(row, "node") == index + 1,
          "Unexpected source model or node order");
    const auto root = chain.external + ".root.";
    for (auto key : {"force", "air_res", "friction", "calc_type"})
      params.data[root + key] = row.at(key);
    params.data[root + "force_gain"] = row.at("gain");
    auto& node = chain.nodes.emplace_back();
    node.name = row.at("bone");
    node.span = Number(row, "L");
    node.rest = node.rotation = Identity();
    const auto prefix = chain.external + ".node." + std::to_string(index) + ".";
    params.data[prefix + "weight"] = row.at("W");
    params.data[prefix + "inertial_cancel"] = row.at("I");
    params.data[prefix + "coli_r"] = row.at("radius");
    for (auto key : {"ymin", "ymax", "zmin", "zmax"})
      params.data[prefix + "hinge_" + key] = row.at(key);
  }
  Check(chain.nodes.size() == sample.nodes, "Missing input node");
  chain.Prepare(Identity(), params);
  Check(chain.head && chain.nodes.size() == sample.nodes, "Invalid chain");
  for (const auto& row : inputs) {
    if (row.at("root") == sample.root)
      Check(chain.settings.Axial(int(Number(row, "node")) - 1) ==
                Number(row, "axial"),
            "Axial force does not match SKP");
  }
}

// 日常无资料测试也应区分合并入口和分阶段入口。后者沿用传入的实际步长。
void CheckSteps() {
  OsageRoute route{};
  constexpr std::array<float, 4> ramp{4, 2, 1, 1};
  for (int type : {0, 1, 2}) {
    route.calc_type = type;
    for (bool full : {false, true}) {
      route.full = full;
      const bool combined = type == 1 || (type == 0 && !full);
      Check(route.Combined() == combined, "Unexpected warmup route");
      for (int i = 0; i < int(ramp.size()); ++i)
        Check(route.Step(i, .5f) == (combined ? ramp[i] : .5f),
              "Unexpected warmup time step");
    }
  }
}
}  // namespace

// 每个算例使用独立的固定挂点和真实的预演入口。仅在首轮之前摆姿，
// 后续轮次保留上轮的接触、限长和限角反馈，不从参考表灌入中间状态。
struct OsageFixture {
  Physics::Impl sim;
  Stage stage;

  // 0x4A 只控制 47F300、47F4F0 和 47FB16 的绑骨测试。静态舞台和地面
  // 独立于这个开关。用同一个自由点分别测试舞台绑骨与角色绑骨两批形状。
  void CheckBoundContacts() {
    using Pass = Physics::Impl::ContactPass;
    sim.stage = &stage;
    auto& chain = sim.chains.emplace_back();
    chain.head = true;
    chain.frame = chain.local = Identity();
    chain.settings.collision = 2;
    auto& node = chain.nodes.emplace_back();
    node.span = .1f;
    node.radius = .01f;
    node.limits = kFreeHinge;
    // 第二个点只作为 BOC 的目标，不参与当前链自身的逐点检测。
    sim.scratch.resize(2);
    sim.ClearState();
    sim.current.parents[0] = Identity();
    auto& tip = sim.scratch[0];
    auto& target = sim.scratch[1];
    auto reset = [&] {
      tip = target = {};
      tip.predicted = {.1f, 0, 0};
      target.predicted = {.2f, 0, 0};
    };
    auto project = [&](bool combined) {
      if (combined) {
        sim.ProjectMerged(0, 0, {}, 1.f);
      } else {
        sim.ConstrainChain(0, 1.f);
        sim.ChainContacts(0, Pass::kPoints);
      }
    };
    for (auto* batch : {&stage.attached.shapes, &chain.settings.shapes}) {
      for (bool skip : {false, true}) {
        chain.skip_bound = skip;
        const float expected = skip ? 0.f : .015f;
        // 球心距被测点或线段 1 cm，总半径 2.5 cm，应沿 Y 推开 1.5 cm。
        auto sphere = [&](float x) {
          batch->assign(1, Collider(1, {x, -.01f, 0}, {}, .015f));
          reset();
        };
        sphere(.1f);
        SeedHairPose(chain, Identity(), &stage, sim.current.particles,
                     sim.scratch);
        Check(std::abs(sim.current.particles[0].tip.y - .015f) < 1.e-6f,
              "0x4A incorrectly suppressed initial pose contact");
        for (bool combined : {false, true}) {
          reset();
          project(combined);
          Check(
              tip.hit == !skip && std::abs(tip.predicted.y - expected) < 1.e-6f,
              "0x4A bound point mismatch");
        }
        sphere(.05f);
        sim.ChainContacts(0, Pass::kSegments);
        Check(tip.hit == !skip && std::abs(tip.predicted.y - expected) < 1.e-6f,
              "0x4A root segment mismatch");
        chain.links = {{0, 1}};
        sphere(.2f);
        sim.ChainContacts(0, Pass::kPoints);
        Check(target.hit == !skip && !tip.hit, "0x4A BOC point mismatch");
        sphere(.15f);
        sim.ChainContacts(0, Pass::kSegments);
        Check(target.hit == !skip && tip.hit == !skip &&
                  std::abs(target.predicted.y - expected) < 1.e-6f,
              "0x4A BOC segment mismatch");
        chain.links.clear();
        batch->clear();
      }
    }
    chain.skip_bound = true;
    for (bool combined : {false, true}) {
      reset();
      stage.solids.emplace_back(1, Vec{.1f, 0, -.01f}, Vec{}, .015f, .4f,
                                false);
      chain.settings.shapes.emplace_back(1, Vec{.1f, -.01f, .015f}, Vec{},
                                         .015f);
      project(combined);
      Check(tip.hit && tip.friction == .4f && tip.predicted.y == 0 &&
                std::abs(tip.predicted.z - .015f) < 1.e-6f,
            "0x4A static contact or retained velocity mismatch");
      stage.solids.clear();
      chain.settings.shapes.clear();
      reset();
      stage.inside = stage.outside = .01f;
      project(combined);
      Check(tip.hit && tip.predicted.y > .019f &&
                std::abs(Length(tip.predicted) - node.span) < 1.e-6f,
            "0x4A incorrectly suppressed floor contact");
      stage.inside = stage.outside = -1000.f;
    }
  }

  // 两件装备各附一节，只预演第二件。预演忽略风，角色动作时钟和已分发的
  // 3E、4B 输入应在轮次之间保持不变，速度沿用同一对象上一步的实际反馈。
  void CheckHeldForces() {
    sim.objects.resize(2);
    sim.hair_levels = sim.levels = {{0, 1}};
    sim.hair_roots = {0, 1};
    sim.scratch.resize(2);
    const Mat model = Identity();
    const PhysicsPose skin;
    const Frame frame{skin, model, {1, 2, 3}, nullptr, {}};
    for (int i = 0; i < 2; ++i) {
      auto& c = sim.chains.emplace_back();
      c.head = true;
      c.source = i;
      c.first = i;
      c.reference = c.frame = c.local = model;
      c.push = {0, 0, .003f};
      c.strength = .5f;
      c.settings.force = .004f;
      c.settings.air = .5f;
      c.settings.wind = 1.f;
      auto& node = c.nodes.emplace_back();
      node.span = .1f;
      node.mass = node.weight = 1.f;
      node.limits = kFreeHinge;
      node.rotation = Identity();
    }
    sim.ClearState();
    sim.current.tick = 9;
    auto& motion = sim.current.external;
    motion.frame = 5.f;
    motion.gravity_override.current.active = true;
    motion.gravity_override.current.force = {0, -.005f, 0};
    auto& points = sim.current.particles;
    for (const auto& c : sim.chains) {
      sim.current.parents[c.source] = model;
      SeedHairPose(c, model, nullptr, points, sim.scratch);
    }
    const Vec fixed_tip = points[0].tip;
    for (int round = 0; round < 3; ++round) {
      const Vec feedback = points[1].velocity;
      sim.WarmHairRound(frame, round, 1);
      Check(sim.current.tick == 9 && motion.frame == 5.f &&
                Length2(points[0].tip - fixed_tip) == 0 &&
                Length2(points[0].velocity) == 0,
            "Warmup advanced a different object or the motion clock");
      const Vec held{.002f, -.005f, .003f};
      Check(Length(sim.scratch[1].dv - (held - feedback * .5f)) < 1.e-7f &&
                Length2(points[1].velocity) > 0,
            "Warmup applied wind or dropped a held force or prior feedback");
    }
    CheckZeroRounds(frame);
  }

  // 17D887B9 显式传 0 仍会摆姿，1957373A 跳过第二次摆姿和推进。
  // 原来的局部位置、速度和推进长度保留，初姿只覆盖角度里的 Y、Z。
  void CheckZeroRounds(const Frame& frame) {
    auto& state = sim.current;
    const physics_detail::OsageLocal saved{
        {.08f, .01f, 0}, {.002f, -.001f, 0}, {.13f, .4f, -.2f}, .12f};
    state.local[1] = saved;
    state.has_local[1] = 1;
    sim.scratch[1].local_angles = saved.angles;
    sim.WarmHair(frame, 5, 0);
    const auto& p = state.particles[1];
    Check(Length(p.tip - Vec{.1f, 0, 0}) < 1.e-7f && Length2(p.velocity) == 0,
          "Zero rounds did not seed the world pose exactly once");
    // 验证实际保存的 40 字节副本，防止只改了显示角或临时预测数据。
    const auto key = physics_detail::MakeOsageKey(7, 5).value();
    sim.SavePreparedHair(key);
    state.local[1] = {};
    sim.RequestHair(key);
    Check(sim.ConsumeHair(), "Missing zero-round snapshot");
    const auto& restored = state.local[1];
    Check(Length2(restored.point - saved.point) == 0 &&
              Length2(restored.velocity - saved.velocity) == 0 &&
              restored.span == saved.span &&
              restored.angles.x == saved.angles.x && restored.angles.y == 0 &&
              restored.angles.z == 0,
          "Zero-round snapshot lost old payload or retained stale angles");
  }

  // 单位挂点下，局部副本与轨迹表末列处于相同空间。上一次捕获不能充当本次结果。
  void CheckCaptured(const std::vector<Row>& trace, std::size_t first,
                     int count) const {
    Check(sim.current.has_local[0], "Warmup did not capture local state");
    const auto size = sim.chains.front().nodes.size();
    for (std::size_t j = 0; j < size; ++j) {
      const auto& row = trace.at(first + (count - 1) * size + j);
      const auto& local = sim.current.local[j];
      Check(Length(local.point - Vector(row, "end_")) < 1.e-6f &&
                Length(local.velocity - Vector(row, "v_")) < 1.e-6f,
            row.at("case") + " snapshot differs after " +
                std::to_string(count) + " rounds");
    }
  }

  // 在相同的受控姿态上复跑外层。不同的活动舞台、换位标志和已分发外力
  // 都不应污染预演轨迹，也不能在返回播放端时丢失。
  void CheckOuter(const Frame& frame, const std::vector<Row>& trace,
                  std::size_t first) {
    auto& live = sim.stages["live"];
    live.inside = live.outside = .05f;
    sim.cues[0] = sim.stage;
    sim.stage = &live;
    sim.carrier_change = {{1, 0, 0}, true, true};
    sim.current.tick = 7;
    auto& motion = sim.current.external;
    motion.frame = 2.f;
    motion.gravity_override.current.active = true;
    motion.gravity_override.current.force = {0, .01f, 0};
    auto& event = motion.channels[0];
    event.phase_age = 3.f;
    event.current = {0, {0, 0, .003f}, .7f, .4f, true};
    auto& chain = sim.chains.front();
    chain.group = {0, 0};
    DispatchChainForce(chain, motion);
    const Vec push = chain.push;
    for (int count : {1, 2, 4, kRounds}) {
      sim.current.has_local[0] = 0;
      sim.WarmHair(frame, 5, count);
      Check(sim.stage == &live && sim.carrier_change.replaced &&
                sim.carrier_change.head_cut &&
                sim.carrier_change.offset.x == 1 && sim.current.tick == 7 &&
                motion.frame == 2 && event.phase_age == 3 &&
                motion.gravity_override.current.active &&
                motion.gravity_override.current.force.y == .01f &&
                chain.gain == .7f && chain.strength == .4f &&
                Length2(chain.push - push) == 0,
            "Warmup leaked temporary playback state");
      CheckCaptured(trace, first, count);
    }
  }

  // 0x41 的整数帧与动作事件使用相同单精度边界。5 附近的 double 舍入误差
  // 不应丢失两轮覆盖，真正落在子帧上时也不能向下取整误用旧事件。
  void CheckFirstFrame(Frame frame, const std::vector<Row>& trace,
                       std::size_t first) {
    std::array<MotionLayer, 1> layers{};
    layers.front().motion_id = 7;
    frame.layers = layers;
    const std::array<OsageMotion::Preparation, 1> events{{{5, 2}}};
    sim.hair_events = events;
    for (double at : {5., 5.00000001, 5.125}) {
      layers.front().frame = at;
      sim.current.has_local[0] = 0;
      sim.IntegrateChains(frame, true, 1.f);
      CheckCaptured(trace, first, at == 5.125 ? kRounds : 2);
    }
    sim.hair_events = {};
  }

  // 对照离线受控算例。碰撞球仅用于检验接触后速度回写，不是曲目舞台资源。
  void Run(const Example& sample, const std::vector<Row>& inputs,
           const std::vector<Row>& trace, std::size_t& cursor) {
    sim.objects.resize(1);
    sim.hair_levels = {{0}};
    sim.levels = sim.hair_levels;
    sim.hair_roots = {0};
    sim.raw_osage = true;
    auto& chain = sim.chains.emplace_back();
    LoadChain(sample, inputs, chain);
    if (sample.sphere) {
      stage.solids.emplace_back(1, Vec{.147f, -.058f, 0}, Vec{}, .022f, .4f,
                                false);
      sim.stage = &stage;
    }
    sim.scratch.resize(sample.nodes);
    sim.ClearState();
    const Mat model = Identity();
    const PhysicsPose skin;
    const Frame frame{skin, model, {}, nullptr, {}};
    sim.current.parents[0] = model;
    auto& particles = sim.current.particles;
    SeedHairPose(chain, model, sim.stage, particles, sim.scratch);
    const auto first = cursor;
    const auto& route = chain.settings.route;
    float position = 0, speed = 0;
    int contacts = 0;
    for (int i = 0; i < kRounds; ++i) {
      const auto before = particles;
      const float h = route.Step(i, 1.f);
      sim.WarmHairRound(frame, i);
      for (std::size_t j = 0; j < sample.nodes; ++j) {
        const auto& row = trace.at(cursor++);
        const auto here = std::string(sample.name) + " round " +
                          std::to_string(i + 1) + " node " +
                          std::to_string(j + 1);
        Check(row.at("case") == sample.name &&
                  Number(row, "iteration") == i + 1 &&
                  Number(row, "node") == j + 1,
              here + " unexpected trace order");
        Check(row.at("route") == (route.Combined() ? "combined" : "staged") &&
                  Number(row, "h") == h,
              here + " step or route");
        const auto& old = before[j];
        const auto& p = particles[j];
        const auto& s = sim.scratch[j];
        const float keep =
            s.hit ? std::min(s.friction, chain.settings.friction) : 1.f;
        contacts += s.hit;
        Check(
            Number(row, "hit") == int(s.hit) && Number(row, "retained") == keep,
            here + " contact");
        // 允许不同平台三角函数造成的累计单精度误差，位置与速度分开统计。
        auto compare = [&](const std::string& key, Vec actual, float& peak) {
          const float error = Length(actual - Vector(row, key));
          Check(error < 1.e-6f,
                here + " " + key + " error " + std::to_string(error));
          peak = std::max(peak, error);
        };
        compare("start_", old.tip, position);
        compare("v_old_", old.velocity, speed);
        compare("dv_", s.dv, speed);
        compare("v_trial_", old.velocity + s.dv, speed);
        compare("end_", p.tip, position);
        compare("raw_v", OsageVelocity(p.tip, old.tip, h, keep).raw, speed);
        compare("v_", p.velocity, speed);
        Check(
            std::abs(s.local_angles.y - Number(row, "angle_y_rad")) < 1.e-5f &&
                std::abs(s.local_angles.z - Number(row, "angle_z_rad")) <
                    1.e-5f,
            here + " local angles");
        Check(std::abs(s.span - Number(row, "advance")) < 1.e-6f &&
                  std::abs(Length(p.velocity) - Number(row, "speed")) < 1.e-6f,
              here + " advance or speed");
      }
    }
    Check(contacts == (sample.sphere ? 57 : 0), "Unexpected contact count");
    CheckOuter(frame, trace, first);
    CheckFirstFrame(frame, trace, first);
    std::cout << sample.name << " rounds=" << kRounds
              << " contacts=" << contacts << " max_position_m=" << position
              << " max_velocity_per_step=" << speed << '\n';
  }
};

// 四组算例共享五个模型输入。RIN 的同一组节点分别在无接触与有接触时运行。
void CheckWarmup(const std::filesystem::path& path) {
  const auto inputs = Read(path / "trace-inputs.csv", 5);
  const auto trace = Read(path / "trace.csv", 480);
  constexpr auto rin = "rinitm516_atam_atama_16__divskn";
  constexpr auto luka = "lukitm531_atam_atama_31__divskn";
  constexpr Example cases[] = {
      {"rin", rin, "c_hair_back_01_osg", 3, false},
      {"rin_sphere", rin, "c_hair_back_01_osg", 3, true},
      {"luka_hair", luka, "c_hair_f01_osg", 1, false},
      {"luka_ribbon", luka, "c_ribbon01_r_osg", 1, false}};
  std::size_t cursor = 0;
  for (const auto& sample : cases)
    OsageFixture{}.Run(sample, inputs, trace, cursor);
  Check(cursor == trace.size(), "Unused warmup trace rows");
}
}  // namespace anydiva::rig

// 不带参数检查调度和固定输入，传入 physics/warmup 时追加逐节点离线参考核对。
int main(int argc, char** argv) try {
  using namespace anydiva::rig;
  Check(argc <= 2, "Usage: osage_warmup_test [warmup]");
  CheckSteps();
  OsageFixture{}.CheckBoundContacts();
  OsageFixture{}.CheckHeldForces();
  if (argc == 2)
    CheckWarmup(argv[1]);
  return 0;
} catch (const std::exception& e) {
  std::cerr << "osage_warmup_test " << e.what() << '\n';
  return 1;
}
