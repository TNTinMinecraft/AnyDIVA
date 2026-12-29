#include "physics/osage_pose.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace anydiva::rig::solver {
namespace {
void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

void Near(Vec actual, Vec expected, const std::string& message) {
  Check(Length(actual - expected) < 1.e-6f, message);
}

// 在链首和链尾各留一个其他链的节点。角槽 X、已有速度和非单位节点旋转用于检查写入范围。
struct Pose {
  Chain chain{};
  std::vector<Particle> particles;
  std::vector<Scratch> scratch;

  explicit Pose(int count) : particles(count + 2), scratch(count + 2) {
    chain.first = 1;
    chain.head = true;
    chain.local = Identity();
    chain.nodes.resize(count);
    for (auto& node : chain.nodes) {
      node.span = 1;
      node.limits = kFreeHinge;
      node.rotation = RotZ(.8f);
    }
    for (auto& p : particles)
      p.velocity = {1, 2, 3};
    for (auto& s : scratch)
      s.local_angles = {.125f, .5f, .75f};
  }

  // 初姿始终清世界速度，禁止顺便清掉其他链的状态或引入速度反馈。
  void Seed(const Stage* stage = nullptr, Mat parent = Identity(),
            Vec scale = {1, 1, 1}) {
    SeedHairPose(chain, parent, stage, particles, scratch, scale);
    for (auto i : {std::size_t{}, particles.size() - 1})
      Near(particles[i].velocity, {1, 2, 3}, "Seed crossed chain boundary");
    for (std::size_t i = 1; i + 1 < particles.size(); ++i) {
      const auto& s = scratch[i];
      Near(particles[i].velocity, {}, "Seed retained old world velocity");
      Near(particles[i].tip, Pos(Shifted(s.world, s.span)),
           "Seed wrote candidate instead of final bone end");
      Check(s.local_angles.x == .125f && !s.hit && s.friction == 1,
            "Seed changed angle X or fed a contact into integration");
    }
  }
};

// 47D58A 初始角只加一次。非均匀局部缩放作用在根偏移和 X 段长，段首保留父关节旋转。
void RootAndScale() {
  Pose empty(0);
  empty.Seed();
  Pose pose(1);
  pose.chain.local = Mul(Translate({1, 2, 3}), RotX(.4f));
  pose.chain.settings.angles = {.1f, .35f, -.3f};
  pose.chain.settings.initial = {-.1f, -.35f, .3f};
  const auto parent = Mul(Translate({1, 0, 0}), RotZ(kPi * .5f));
  pose.Seed(nullptr, parent, {.5f, 1.5f, 2});
  Near(Pos(pose.scratch[1].world), {-2, .5f, 6}, "Wrong scaled anchor");
  Near(pose.particles[1].tip, {-2, 1, 6},
       "Root rotation or length applied twice");
  Near(pose.scratch[1].local_angles, {.125f, 0, 0}, "Wrong free hinge angles");
}

// 第一批把点从 (1,0) 推到 (1.2,0)，第二批再沿 Y 推出到 (1.2,.25)。
// 铰链锁定 Z 后保留超长距离，下一段必须跟随修正后的方向。静态舞台点不参与。
void Contacts() {
  Pose pose(2);
  Stage stage;
  stage.solids.emplace_back(1, Vec{1, 0, .1f}, Vec{}, .5f);
  stage.attached.shapes.emplace_back(1, Vec{.9f, 0, 0}, Vec{}, .3f);
  pose.chain.settings.shapes.emplace_back(1, Vec{1.2f, -.1f, 0}, Vec{}, .35f);
  pose.Seed(&stage);
  Near(pose.particles[1].tip, {1.2f, .25f, 0}, "Wrong bound point order");
  pose.chain.nodes[0].limits[2] = pose.chain.nodes[0].limits[3] = 0;
  pose.Seed(&stage);
  const float distance = std::sqrt(1.2f * 1.2f + .25f * .25f);
  Near(Pos(pose.scratch[2].world), {distance, 0, 0},
       "Hinge lost the extended segment");
  Near(pose.particles[2].tip, {distance + 1, 0, 0},
       "Next segment followed the unclipped candidate");
  stage.attached.shapes.clear();
  pose.chain.settings.shapes.clear();
  pose.chain.settings.shapes.emplace_back(1, Vec{1.1f, 0, 0}, Vec{}, .3f);
  pose.Seed(&stage);
  Near(pose.particles[1].tip, {1, 0, 0},
       "Short contact reduced nominal length");
}

// 47D7AE 有效地面只按挂点选一次。高度修正后从父点归一到段长，不能直接锁住 Y。
void Floor() {
  Pose pose(1);
  auto& node = pose.chain.nodes.front();
  node.radius = .1f;
  pose.chain.settings.radius = .2f;
  Stage stage;
  stage.x = .2f;
  stage.width = .1f;
  stage.inside = .2f;
  stage.outside = 1001.f;
  pose.Seed(&stage);
  Near(pose.particles[1].tip, Unit({1, .5f, 0}),
       "Wrong floor radius, selection or length projection");
  stage.inside = 1001.f;
  pose.Seed(&stage);
  Near(pose.particles[1].tip, {1, 0, 0}, "Seed used disabled floor");
  Near(SeedOffset({}, 1), {}, "Zero direction gained an arbitrary axis");
}

// angles.csv 是原始参数在单位挂点下的方向。第一遍使用初始角，第二遍只留常规角。
void Reference(const std::filesystem::path& path) {
  std::ifstream input(path / "angles.csv");
  std::string line;
  Check(bool(std::getline(input, line)), "Missing pose/angles.csv");
  int cases = 0;
  while (std::getline(input, line)) {
    std::istringstream row(line);
    std::array<std::string, 21> values;
    for (auto& field : values)
      Check(bool(std::getline(row, field, ',')), "Missing angle column");
    const auto angle = [&](int i) {
      return std::stof(values[i]) * (kPi / 180.f);
    };
    const int count = std::stoi(values[8]);
    Check(count > 0 && count <= 64 && row.eof(),
          "Wrong angle reference layout");
    Pose pose(count);
    auto& cfg = pose.chain.settings;
    cfg.angles = {0, angle(9), angle(10)};
    cfg.initial = {0, angle(11), angle(12)};
    Near(cfg.angles + cfg.initial, {0, angle(13), angle(14)},
         "Seed angles differ from ROM sample");
    for (int i : {15, 18}) {
      pose.Seed();
      const Vec axis{std::stof(values[i]), std::stof(values[i + 1]),
                     std::stof(values[i + 2])};
      for (int j = 1; j <= count; ++j)
        Near(Axis(pose.scratch[j].world), axis, "Wrong axis for " + values[0]);
      cfg.initial = {};
    }
    ++cases;
  }
  Check(cases == 21, "Incomplete pose/angles.csv");
  std::cout << "OSG seed axes=" << cases << '\n';
}
}  // namespace
}  // namespace anydiva::rig::solver

// 无参检查合成链，附加参数指向本机 physics/warmup/pose 目录。
int main(int argc, char** argv) try {
  using namespace anydiva::rig::solver;
  RootAndScale();
  Contacts();
  Floor();
  if (argc > 1)
    Reference(argv[1]);
  std::cout << "OSG seed passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
