// 只读 CPU 回归。调用 garment_reference <ROM> <divamegamix/physics/garment>。
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/model.h"
#include "debug/rig_debug.h"
#include "physics/solver_common.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using namespace anydiva::rig;
namespace fs = std::filesystem;
using Edge = std::tuple<std::string, int, std::string, int>;
using Row = std::vector<std::string>;

// 发布构建也保留检查，输出失败的模型、部件或采样帧。
void Require(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 逆向表只含未加引号的 ASCII 标识符和数值。首行为列名，允许 BOM 及 Windows 换行。
std::vector<Row> Table(const fs::path& path, size_t columns) {
  std::ifstream input(path);
  std::string line;
  Require(bool(std::getline(input, line)),
          "Missing reference " + path.string());
  std::vector<Row> rows;
  while (std::getline(input, line)) {
    if (line.ends_with('\r'))
      line.pop_back();
    if (line.empty())
      continue;
    auto& row = rows.emplace_back();
    std::istringstream fields(line);
    for (std::string value; std::getline(fields, value, ',');)
      row.push_back(value);
    Require(row.size() >= columns, "Incomplete record in " + path.string());
  }
  return rows;
}

struct Garment {
  std::string outfit, object;
  int width;  // 模型实测列数。逆向表仅给出自由点总数，不能单凭总数推断行列。
  int chains{}, nodes{}, free_points{};
  std::string mesh{};
  std::map<std::string, int> roots{};
};

// 用生产解析器读取实际服装的基础碰撞体和 BOC 配置，并同独立导出的原始表逐根核对。
void VerifySettings(const Rom& rom, const fs::path& reference, Garment& g) {
  for (const auto& row : Table(reference / "objects.csv", 11)) {
    if (row[0] != g.object)
      continue;
    g.chains = std::stoi(row[2]);
    g.nodes = std::stoi(row[3]);
    g.mesh = solver::Lower(row[7]);
    g.free_points = std::stoi(row[10]);
    Require(g.nodes + g.free_points == std::stoi(row[9]),
            "Inconsistent OPD point count " + g.object);
  }
  Require(g.chains > 0 && (g.width == 0) == g.mesh.empty(),
          "Missing garment object " + g.object);
  solver::Parameters params;
  Require(params.Read(rom.Local("skin_param/ext_skp_" + g.object + ".txt")),
          "Missing SKP " + g.object);
  std::multiset<Edge> links;
  for (const auto& row : Table(reference / "roots.csv", 8)) {
    if (row[0] != g.object)
      continue;
    const auto name = solver::Lower(row[1]);
    const int count = row[2].empty() ? 0 : std::stoi(row[2]);
    solver::Settings settings;
    settings.Read(params, name, count);
    Require(int(settings.bodies.size()) == std::stoi(row[5]) &&
                int(settings.links.size()) == std::stoi(row[7]),
            "Wrong root settings " + name);
    if (count)
      g.roots.emplace(name, count);
    for (const auto& edge : settings.links)
      links.emplace(name, edge.start, edge.target, edge.end);
  }
  Require(!g.roots.empty(), "Missing garment roots " + g.object);
  if (g.outfit != "MIK:001")
    return;
  // 两圈各 19 条连接。这些是跨链碰撞关系，并不要求相邻裙片保持固定间距。
  std::multiset<Edge> expected;
  for (const auto& row : Table(reference / "rings.csv", 4))
    expected.emplace(row[0], std::stoi(row[1]), row[2], std::stoi(row[3]));
  Require(expected.size() == 38 && links == expected,
          "Skirt BOC endpoints disagree with rings.csv");
  for (const auto& [a, i, b, j] : links)
    Require(i == j && i >= 0 && i < g.roots.at(a) && j < g.roots.at(b),
            "Invalid skirt ring endpoint");
}

// 保留自有坐标，避免下一次采样覆盖调试视图。chain 包含所选链的挂点和全部自由端点。
struct Pose {
  std::map<std::string, std::vector<Vec>> chain;
  std::vector<Vec> grid;
  Vec head;
};

// 轨道和风场必须比 ActorRig 活得久。多套服装复用同一段原始谱面，不共用动态状态。
struct Performance {
  const Rom& rom;
  Song song;
  ChartTimeline timeline;
  WindTrack wind;

  // ForChart 只保留选中的谱面，时间轴必须读这一份 DSC。
  Performance(const Rom& source, int id)
      : rom(source),
        song(Select(source, id)),
        timeline(ChartTimeline::Load(song.charts.front().path)),
        wind(source, song, timeline) {}

  // 按实际选中难度解析动作与场次，缺少参考曲目时不允许以空结果通过。
  static Song Select(const Rom& rom, int id) {
    const auto* song = rom.Find(id);
    Require(song && song->Choose(), "Missing PV " + std::to_string(id));
    return song->ForChart(*song->Choose());
  }

  // 走播放器的服装和辅助骨装载路径。装载完即可释放未上传的网格。
  ActorRig Load(const Garment& g) const {
    StageScene scene;
    ModelLoader loader(rom, scene);
    std::vector<Part> parts;
    return ActorRig(0, g.outfit, loader, parts, rom, song, timeline, wind);
  }
};

// 检查 OSG 与 CLS 是否走同一预期路径。第零排为锚点，不能计入 OPD 的自由点。
Pose Sample(ActorRig& actor, const Garment& g, int tick, bool replay = false) {
  const auto label =
      g.outfit + (replay ? " OPD at " : " live at ") + std::to_string(tick);
  Require(actor.Sample(tick / 60.), "Missing performer " + label);
  RigFrame frame;
  actor.Inspect(frame, true);
  const auto& r = frame.physics;
  Require(r.tick == tick, "Wrong physics tick " + label);
  Pose pose;
  pose.head = Pos(frame.world[13]);
  int nodes = 0, verified_roots = 0;
  for (const auto& strand : r.strands) {
    if (strand.hair)
      continue;
    nodes += strand.count;
    std::string key(strand.name);
    // roots.csv 只摘录裙片和袖口。未列入该表的衣领、腰带等也应参与切场和回放。
    if (auto root = g.roots.find(key); root != g.roots.end()) {
      ++verified_roots;
      Require(strand.count == root->second,
              "Wrong OSG segment count " + key + " " + label);
    }
    Require(strand.count > 0 && strand.recorded == replay,
            "Wrong OSG playback " + key + " " + label);
    auto [entry, unique] = pose.chain.try_emplace(key);
    Require(unique, "Duplicate OSG root " + key + " " + label);
    auto& points = entry->second;
    points.push_back(r.links.at(strand.start).a);
    for (int i = 0; i < strand.count; ++i) {
      const auto& link = r.links.at(strand.start + i);
      const auto span = Length(link.b - link.a);
      Require(
          span > 0 && span < 1.5f && Length(points.back() - link.a) < .0001f,
          "Broken chain " + key + " " + label);
      points.push_back(link.b);
    }
  }
  Require(int(pose.chain.size()) == g.chains && nodes == g.nodes &&
              verified_roots == int(g.roots.size()),
          "Garment chain count mismatch " + label);
  Require(r.sheets.size() == (g.width ? 1u : 0u), "Wrong CLS count " + label);
  if (g.width) {
    const auto& sheet = r.sheets.front();
    Require(sheet.name == g.mesh && sheet.width == g.width &&
                (sheet.height - 1) * g.width == g.free_points &&
                sheet.recorded == replay &&
                int(r.points.size()) == g.width + g.free_points,
            "Wrong CLS topology or playback " + label);
    pose.grid = r.points;
    for (const auto& point : pose.grid)
      Require(std::isfinite(Length2(point)), "Invalid CLS " + label);
  }
  return pose;
}

// 比较相同音频时刻的每个世界端点，包含全部裙片、袖口、网格首排和自由行。
void Same(const Pose& expected, const Pose& actual, const std::string& label) {
  auto compare = [&](const auto& a, const auto& b) {
    Require(a.size() == b.size(), "Topology changed " + label);
    for (size_t i = 0; i < a.size(); ++i)
      Require(Length(a[i] - b[i]) < .00005f,
              "Pose changed on pause or seek " + label);
  };
  compare(expected.grid, actual.grid);
  for (const auto& [name, points] : expected.chain)
    compare(points, actual.chain.at(name));
}

// 剔除共同平移，测自由点相对所属挂点或同列锚点的变化，排除整件衣物只做刚体平移。
float LocalChange(const Pose& a, const Pose& b, int width) {
  float peak = 0;
  auto measure = [&](const auto& left, const auto& right, int columns) {
    for (size_t i = columns; i < left.size(); ++i)
      peak = std::max(peak, Length((left[i] - left[i % columns]) -
                                   (right[i] - right[i % columns])));
  };
  if (width)
    measure(a.grid, b.grid, width);
  else
    for (const auto& [name, points] : a.chain)
      if (name.starts_with("c_skirt_"))
        measure(points, b.chain.at(name), 1);
  return peak;
}

// PV044 第 658 帧换位超过四米。用相邻两步和完整回跳检查每列，防止旧镜头的点留在原地。
void Cut(const Performance& pv, const Garment& g) {
  auto actor = pv.Load(g);
  const auto moving = Sample(actor, g, 620);
  const auto left = Sample(actor, g, 657);
  const auto right = Sample(actor, g, 658);
  const auto change = LocalChange(moving, left, g.width);
  Require(change > .001f && Length(right.head - left.head) > 4,
          "Missing motion or cut " + g.outfit);
  for (size_t i = 0; i < left.grid.size(); ++i)
    Require(Length(left.grid[i] - right.grid[i]) > 3,
            "Stale cloth after cut " + g.outfit);
  for (const auto& [name, points] : left.chain)
    for (size_t i = 0; i < points.size(); ++i)
      Require(Length(points[i] - right.chain.at(name)[i]) > 3,
              "Stale OSG after cut " + name);
  Pose later;
  for (int tick = 659; tick <= 680; ++tick)
    later = Sample(actor, g, tick);
  Same(later, Sample(actor, g, 680), g.outfit);
  Same(left, Sample(actor, g, 657), g.outfit);
  Same(right, Sample(actor, g, 658), g.outfit);
  actor.ResetPhysics();
  Same(later, Sample(actor, g, 680), g.outfit);
  std::cout << "PV044 " << g.outfit << " OSG=" << g.nodes
            << " CLS=" << g.free_points
            << " relative_motion_mm=" << 1000 * change << '\n';
}

// 两段 SET_MOTION 都重申原动作编号，身体变化很小，左、右各有一个大幅换位的样本。
// 挂点旋转时袖口方向也会变化，检查下一步的相对位移，避免把转向误判为抖动。
void Sleeve(const Performance& pv, const Garment& g, int tick,
            const char* moving, const char* other) {
  auto actor = pv.Load(g);
  const auto before = Sample(actor, g, tick - 1);
  const auto after = Sample(actor, g, tick);
  const auto next = Sample(actor, g, tick + 1);
  const auto label =
      "PV" + std::to_string(pv.song.id) + " at " + std::to_string(tick);
  auto distance = [&](const char* name, int i) {
    return Length(after.chain.at(name).at(i) - before.chain.at(name).at(i));
  };
  const auto jump = distance(moving, 0);
  Require(Length(after.head - before.head) < .05f && jump > .30f &&
              distance(other, 0) < jump / 3,
          "Missing isolated sleeve transfer " + label);
  Require(distance(moving, 1) > jump * .7f && distance(other, 1) < jump / 3,
          "Wrong sleeve transported " + label);
  auto arm = [&](const Pose& pose) {
    const auto& sleeve = pose.chain.at(moving);
    return sleeve.at(1) - sleeve.at(0);
  };
  const float residual = Length(arm(next) - arm(after));
  // 这是两处样本的宽松防回归界限，并非原版求解器的阻尼系数或运动上限。
  Require(residual < jump * .1f,
          "Spurious velocity after sleeve transfer " + label);
  Same(after, Sample(actor, g, tick), label);
  std::cout << label << ' ' << moving << " anchor_mm=" << 1000 * jump
            << " next_relative_mm=" << 1000 * residual << '\n';
}

// PV407 在第 729 帧切到另一段有 OPD 的共用动作。姿态只能来自对应片段，
// 跳回入口不能复用后一段的游标，也不能给录制网格叠加实时搬移。
void Playback(const Performance& pv, const Garment& g) {
  auto actor = pv.Load(g);
  const auto left = Sample(actor, g, 728, true);
  const auto entry = Sample(actor, g, 729, true);
  const auto later = Sample(actor, g, 734, true);
  Require(LocalChange(left, later, g.width) > .001f,
          "Stationary OPD " + g.outfit);
  Same(left, Sample(actor, g, 728, true), g.outfit);
  Same(entry, Sample(actor, g, 729, true), g.outfit);
  std::cout << "PV407 " << g.outfit << " OPD 728/729/734 seek ok\n";
}
}  // namespace

// 使用独立的原版表和 ROM，测试不调用渲染、音视频或窗口系统。
int main(int argc, char** argv) try {
  Require(argc == 3, "Usage: garment_reference ROM REFERENCE_DIR");
  auto rom = Rom::Open(argv[1]);
  const Performance live(rom, 44), recorded(rom, 407);
  for (Garment g :
       {Garment{"MIK:001", "mikitm001_joha_outer_01__divskn", 0},
        Garment{"LUK:001", "lukitm001_joha_outer_01_zzc__divskn", 16},
        Garment{"RIN:026", "rinitm026_joha_outer_26_zzc__divskn", 28}}) {
    VerifySettings(rom, argv[2], g);
    Cut(live, g);
    Playback(recorded, g);
    if (g.outfit == "MIK:001") {
      Sleeve(Performance(rom, 726), g, 694, "c_sleeve_l_osg", "c_sleeve_r_osg");
      Sleeve(Performance(rom, 605), g, 1270, "c_sleeve_r_osg",
             "c_sleeve_l_osg");
    }
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
