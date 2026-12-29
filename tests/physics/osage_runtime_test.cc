#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "physics/osage_snapshots.h"
#include "physics/solver_internal.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::rig {
namespace {
using physics_detail::OsageKey;
using physics_detail::OsageLocal;
using physics_detail::OsageSnapshots;

void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 47ED6D 的分组在平移与 Z 分量抵消时可保住首项，方向则始终不加平移。
void CheckRounding() {
  auto root = Identity();
  root[8] = 1;
  root[12] = -16777216.f;
  const OsageLocal local{{1, 0, 16777216.f}, {1, 2, 3}, {}, .1f};
  Vec p{}, v{};
  local.Restore(root, p, v);
  Check(p.x == 1 && v.x == 4 && v.y == 2 && v.z == 3,
        "Wrong single-precision root transform");
}

// 采集表不含引号或嵌入逗号。严格核对列数，防止格式变化后错读相邻字段。
using Row = std::vector<std::string>;

std::vector<Row> Read(const std::filesystem::path& path, std::size_t columns) {
  std::ifstream input(path);
  std::string line;
  Check(bool(std::getline(input, line)),
        "Missing runtime table " + path.string());
  std::vector<Row> rows;
  while (std::getline(input, line)) {
    auto& row = rows.emplace_back();
    std::istringstream stream(line);
    for (std::string field; std::getline(stream, field, ',');)
      row.push_back(field);
    Check(row.size() == columns, "Unexpected columns in " + path.string());
  }
  return rows;
}

// 每个字段只舍入一次，与游戏中节点和矩阵的 float 储存精度一致。
Vec Triple(const Row& row, std::size_t i) {
  return {std::stof(row.at(i)), std::stof(row.at(i + 1)),
          std::stof(row.at(i + 2))};
}

bool Equal(Vec a, Vec b) {
  return a.x == b.x && a.y == b.y && a.z == b.z;
}

// 每个链在独立树中以动作与局部帧查找。record 是采样顺序标识，不能当作动作帧。
using Address = std::pair<std::string, std::uint32_t>;
using Chain = std::vector<OsageLocal>;

struct Snapshot {
  OsageKey key;
  Chain nodes;
};

using Captures = std::map<Address, Snapshot>;

// 每侧只含一个动作。由日志中的动作编号和脚本键还原树项，不能使用采样帧号。
Captures Collect(const std::string& run, const std::vector<Row>& locals) {
  Captures chains;
  for (const auto& row : locals) {
    if (row[0] != run)
      continue;
    const OsageKey key{std::stoul(row[3]), std::stoul(row[4])};
    const Address id{row[1], key.second};
    auto& [stored, nodes] = chains[id];
    Check(nodes.size() + 1 == std::stoul(row[5]) &&
              (nodes.empty() || stored == key),
          "Unordered snapshot nodes");
    nodes.push_back(
        {Triple(row, 6), Triple(row, 9), Triple(row, 12), std::stof(row[15])});
    stored = key;
  }
  Check(chains.size() == 108, "Incomplete local captures");
  return chains;
}

// 从树载荷构造快照，独立使用恢复记录的挂点，逐分量比较预测前位置及推定速度。
// 这里仅验证恢复运算，不把实测快照或速度注入正式解算器。
void CheckRun(const std::filesystem::path& path, const std::string& run,
              const Captures& chains) {
  std::map<std::string, OsageSnapshots> trees;
  for (const auto& [id, chain] : chains) {
    Check(chain.nodes.size() == 20, "Incomplete chain");
    trees[id.first].Save(chain.key, chain.nodes);
  }

  std::map<Address, Mat> roots;
  for (const auto& row : Read(path / run / "roots-live.csv", 22)) {
    auto& root = roots[{row[2], std::stoul(row[0])}];
    for (int i = 0; i < 16; ++i)
      root[(i % 4) * 4 + i / 4] = std::stof(row[3 + i]);
  }
  std::map<Address, Chain> restored;
  std::map<Address, std::size_t> seen;
  const auto rows = Read(path / run / "restore-nodes.csv", 29);
  for (const auto& row : rows) {
    const Address id{row[3], std::stoul(row[0])};
    const auto& root = roots.at({id.first, std::stoul(row[1])});
    auto& chain = restored[id];
    if (chain.empty()) {
      auto& tree = trees.at(id.first);
      const auto& expected = chains.at(id);
      chain.resize(expected.nodes.size());
      Check(tree.Request(expected.key, chain.size()) ==
                    OsageSnapshots::Lookup::kMatch &&
                tree.Consume(chain) == OsageSnapshots::Result::kSnapshot &&
                !tree.Pending() &&
                tree.Consume(chain) == OsageSnapshots::Result::kNone,
            "Expected one exact-key restoration");
      tree.Finish();
    }
    const auto node = std::stoul(row[4]);
    Check(node == ++seen[id], "Unordered restore nodes");
    const auto& local = chain.at(node - 1);
    Vec p{}, v{};
    local.Restore(root, p, v);
    Check(Equal(local.point, Triple(row, 5)) &&
              Equal(local.velocity, Triple(row, 8)) &&
              Equal(p, Triple(row, 14)) && Equal(v, Triple(row, 17)),
          run + " key=" + row[0] + " side=" + row[3] + " node=" + row[4]);
  }
  Check(rows.size() == 2160 && restored.size() == chains.size(),
        "Incomplete runtime captures");
  std::cout << run << " exact restores=" << restored.size()
            << " nodes=" << rows.size() << '\n';
}
}  // namespace

// 只读正式演员的预演树。先用 ROM 独立生成全部快照，测试过程中复制树并消费，
// 避免测试用请求或原版采集值干扰任何实际解算。
struct OsageFixture {
  static void CheckPreparation(const Rom& rom, const Captures& captures) {
    const auto* source = rom.Find(272);
    Check(source && source->Choose(), "Missing runtime reference actor");
    const auto& chart = *source->Choose();
    const auto song = source->ForChart(chart);
    const auto timeline = ChartTimeline::Load(chart.path);
    const auto wardrobe = LoadWardrobe({}, rom.root);
    const auto outfit = ResolveCast(song, wardrobe, "").at(0);
    const WindTrack wind(rom, song, timeline);
    StageScene scene;
    ModelLoader loader(rom, scene);
    std::vector<Part> parts;
    ActorRig actor(0, outfit, loader, parts, rom, song, timeline, wind);
    const auto& sim = *actor.Physics().impl_;
    Check(sim.precomputed, "Actor did not prepare snapshots");
    std::map<std::string, OsageSnapshots> trees;
    for (std::size_t i = 0; i < sim.chains.size(); ++i) {
      const auto& name = sim.chains[i].name;
      if (name == "e_tail_l" || name == "e_tail_r")
        trees.emplace(name == "e_tail_l" ? "L" : "R", sim.prepared_hair.at(i));
    }
    Check(trees.size() == 2, "Missing runtime reference chains");

    double sum = 0, tips = 0, velocities = 0;
    float peak = 0, speed = 0;
    std::size_t count = 0;
    for (const auto& [id, ref] : captures) {
      auto& tree = trees.at(id.first);
      Chain actual(ref.nodes.size());
      Check(tree.Request(ref.key, actual.size()) ==
                    OsageSnapshots::Lookup::kMatch &&
                tree.Consume(actual) == OsageSnapshots::Result::kSnapshot,
            "Missing prepared entry " + std::to_string(ref.key.second));
      tree.Finish();
      for (std::size_t i = 0; i < actual.size(); ++i) {
        const auto& p = actual[i];
        const auto& q = ref.nodes[i];
        const float distance = Length(p.point - q.point) * 1000.f;
        const float velocity = Length(p.velocity - q.velocity) * 1000.f;
        Check(std::isfinite(distance) && std::isfinite(velocity) &&
                  std::abs(p.span - q.span) < .00001f,
              "Invalid local payload");
        peak = std::max(peak, distance);
        speed = std::max(speed, velocity);
        sum += distance;
        velocities += velocity;
        if (i + 1 == actual.size())
          tips += distance;
        ++count;
      }
    }
    std::cout << "Prepared nodes=" << count << " mean_mm=" << sum / count
              << " peak_mm=" << peak << " tips_mm=" << tips / captures.size()
              << " velocity_mm_per_step=" << velocities / count
              << " peak_velocity_mm_per_step=" << speed << '\n';
    // 容许不同编译器的浮点累积差。缺失地面时末端误差可达数百毫米。
    Check(count == 2160 && sum / count < .1 && peak < 1.f && speed < .1f,
          "Prepared tree differs from captured local nodes");
  }
};

// 无参检查舍入规则，依次传入 physics/runtime 和 ROM 可核对恢复和装载期预演。
void TestOsageRuntime(int argc, char** argv) {
  CheckRounding();
  if (argc > 1) {
    const std::filesystem::path path(argv[1]);
    const auto locals = Read(path / "sequence" / "observed-local.csv", 16);
    const auto first = Collect("run1", locals);
    CheckRun(path, "run1", first);
    CheckRun(path, "run2", Collect("run2", locals));
    if (argc > 2)
      OsageFixture::CheckPreparation(Rom::Open(argv[2]), first);
  }
}
}  // namespace anydiva::rig

int main(int argc, char** argv) try {
  anydiva::rig::TestOsageRuntime(argc, argv);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
