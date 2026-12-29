#include "physics/osage_route.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "physics/solver_internal.h"
#include "resources/archive.h"

namespace anydiva::rig {
namespace {
namespace fs = std::filesystem;
using solver::NeedsFullStages;
using solver::OsageRoute;
using Row = std::vector<std::string>;

// 保留发生差异的表和配置键，便于追查原始 FARC 中的同名根。
void Check(bool ok, const std::string& context) {
  if (!ok)
    throw std::runtime_error(context);
}

// 这三张表不含带引号的字段。预测阶段可空，仍须保留其列位置。
std::vector<Row> Read(const fs::path& path, std::size_t width) {
  std::ifstream input(path);
  std::string line;
  Check(bool(std::getline(input, line)), "Missing reference " + path.string());
  std::vector<Row> rows;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto& row = rows.emplace_back();
    std::istringstream stream(line);
    for (std::string value; std::getline(stream, value, ',');)
      row.push_back(std::move(value));
    Check(row.size() == width, "Unexpected columns in " + path.string());
  }
  Check(!rows.empty(), "Empty reference " + path.string());
  return rows;
}

// 槽 3 被调用不代表真正执行六阶段。类型 1 即使遍历全表也要留到槽 10。
void CheckPaths(const fs::path& path) {
  std::set<std::string> cases;
  for (const auto& row : Read(path / "paths.csv", 13)) {
    const std::string key = row[0] + "/" + row[1] + "/" + row[2];
    const OsageRoute route{std::stoi(row[1]), row[0] == "1"};
    const int phase = row[5].empty() ? 0 : std::stoi(row[5]);
    Check(cases.insert(key).second &&
              int(route.CallsStages()) * 6 == std::stoi(row[3]) &&
              int(!route.Combined()) * 6 == std::stoi(row[4]) &&
              route.PredictPhase(row[2] == "1") == phase &&
              (route.Combined() ? "combined" : "staged") == row[6],
          "Wrong pre-roll dispatch " + key);
    float sum = 0;
    int staged = 0;
    for (int round = 0; round < 60; ++round) {
      const auto step = route.Step(round);
      if (round < 3)
        Check(step == std::stof(row[7 + round]), "Wrong warmup step " + key);
      sum += step;
      staged += !route.Combined();
    }
    Check(staged == std::stoi(row[10]) && 60 - staged == std::stoi(row[11]) &&
              sum == std::stof(row[12]),
          "Wrong accumulated step " + key);
  }
  Check(cases.size() == 12 && OsageRoute{2, false}.Step(0, .5f) == .5f &&
            NeedsFullStages(-1, false, false, false) &&
            !NeedsFullStages(-1, true, false, false) &&
            NeedsFullStages(0, true, false, true),
        "Missing stage conditions");
  std::cout << cases.size() << " dispatch paths\n";
}

// 关联表声明只能表示可能进入六阶段。实际还要检查对象内两端是否成功绑定。
std::string RouteLabel(const OsageRoute& route, bool conditional) {
  if (conditional && route.calc_type == 0)
    return "conditional";
  return route.Combined() ? "combined" : "staged";
}
}  // namespace

// 使用装载器自身的绑定接口测试。条件表按原资料假设自由点数匹配，另用真实对象检查装配。
struct OsageFixture {
  Physics::Impl sim;

  // 从原始对象集读取所有块，保留真实父子层级及 BOC 目标。
  void Load(const Rom& rom, const std::string& set) {
    auto bytes =
        ArchiveRead(rom.Local("objset/" + set + ".farc"), set + "_obj.bin");
    physics_detail::SkinReader member({"", bytes, 0});
    std::vector<SkinSource> sources;
    for (unsigned i = 0; i < member.U32(4); ++i)
      sources.push_back({member.Name(member.U32(20) + 4 * i), bytes, i, 1});
    sim.Read(rom, sources);
  }

  // 只查实际进入求解器的根。表中有同名参数不能证明该根已经挂接。
  const solver::Chain& Find(std::string_view name) const {
    auto it =
        std::find_if(sim.chains.begin(), sim.chains.end(),
                     [name](const auto& c) { return c.external == name; });
    Check(it != sim.chains.end(), "Missing chain " + std::string(name));
    return *it;
  }

  // 子链的原始逆绑定与补回的父链末节必须闭合。再用单位姿态预演，验证真实子链取
  // 当前父链端点，且恢复的根和原有根都能写入局部快照。
  void CheckAuxiliary(const Rom& rom, const std::string& set,
                      std::string_view root, std::string_view branch,
                      int offset, int nodes, int channels) {
    Load(rom, set);
    const auto& parent = Find(root);
    const auto& child = Find(branch);
    Check(sim.objects.size() == 1 && sim.objects[0].count == channels &&
              int(sim.scratch.size()) == channels &&
              parent.track_offset == offset && parent.first == offset &&
              int(parent.nodes.size()) == nodes &&
              child.parent == offset + nodes - 1 &&
              child.track_offset == offset + nodes && child.end_parent &&
              child.depth == parent.depth + 1,
          "Invalid auxiliary chain offsets in " + set);
    const auto& tail = parent.nodes.back();
    const auto end = solver::Shifted(tail.rest, tail.span);
    const auto bind = Mul(end, Mul(child.local, child.nodes.front().rotation));
    for (int i = 0; i < 16; ++i)
      Check(std::abs(bind[i] - child.nodes.front().rest[i]) < 1e-6f,
            "Inconsistent child bind in " + set);
    const PhysicsPose pose;
    const auto model = Identity();
    const solver::Frame input{pose, model, {}, nullptr, {}};
    sim.UpdateJoints(input);
    sim.WarmHair(input, 0, 60);
    const auto tip = sim.current.particles[child.parent].tip;
    Check(Length(tip - Pos(sim.ParentFrame(child, input))) < 1e-6f &&
              Length(tip - Pos(end)) > .001f &&
              std::all_of(sim.current.has_local.begin(),
                          sim.current.has_local.end(),
                          [](unsigned char present) { return present != 0; }),
          "Missing animated attachment in " + set);
    // 碰撞可能使父粒子超出名义段长。挂在尾骨的子链只依赖段首的朝向和原始尾长。
    auto& drawn = sim.scratch[child.parent];
    const Mat expected = solver::Shifted(drawn.world, tail.span);
    const float prior = drawn.span;
    drawn.span += .05f;
    Check(Length(Pos(expected) - Pos(sim.ParentFrame(child, input))) < 1.e-6f,
          "Parent stretch leaked into tail bone in " + set);
    drawn.span = prior;
  }

  // 右侧两节辅助链没有蒙皮权重。左侧完整绑定提供独立镜像参考，检查到最后一节发梢。
  void CheckMirror(const Rom& rom) {
    CheckAuxiliary(rom, "lukitm534", "c_level_01_r_osg", "c_level_02_r_02_osg",
                   17, 2, 24);
    const int left = Find("c_level_01_l_osg").first;
    const int right = Find("c_level_01_r_osg").first;
    Check(Find("c_level_02_l_02_osg").first == left + 2 &&
              Find("c_level_02_r_02_osg").first == right + 2 &&
              Find("c_level_02_l_02_osg").nodes.size() == 5 &&
              Find("c_level_02_r_02_osg").nodes.size() == 5,
          "Unexpected mirrored hair layout");
    for (int i = 0; i < 7; ++i) {
      auto expected = sim.current.particles[left + i].tip;
      expected.x = -expected.x;
      Check(Length(sim.current.particles[right + i].tip - expected) < 1e-6f,
            "Mirrored auxiliary chain diverged at " + std::to_string(i));
    }
  }

  // 无有效子链的头部，以及存在真实子链的上衣，都保持旧路径。丢弃节点不能移动后续 OPD。
  void CheckExcluded(const Rom& rom, const std::string& set,
                     std::string_view omitted, std::string_view next, int first,
                     int gap) {
    Load(rom, set);
    const auto& chain = Find(next);
    Check(std::none_of(
              sim.chains.begin(), sim.chains.end(),
              [omitted](const auto& c) { return c.external == omitted; }) &&
              chain.first == first && chain.track_offset == first + gap &&
              sim.objects.size() == 1 &&
              sim.objects[0].count == int(sim.scratch.size()) + gap,
          "Unexpected auxiliary chain or shifted OPD in " + set);
  }

  // 只在内存副本上让另一条有逆绑定的链指向相同链尾。歧义时不能选取文件中第一条。
  void CheckAmbiguous(const Rom& rom) {
    auto bytes =
        ArchiveRead(rom.Local("objset/mikitm655.farc"), "mikitm655_obj.bin");
    const physics_detail::SkinReader member({"", bytes, 0});
    std::size_t child = 0, other = 0;
    for (std::size_t entry = member.U32(member.extra + 20);
         member.U32(entry + 4); entry += 8) {
      if (member.Name(entry) != "osg")
        continue;
      const auto block = member.U32(entry + 4);
      if (member.Symbol(block + 48) == "c_ribbon_kao_osg")
        child = block;
      if (member.Symbol(block + 48) == "c_fhair_l_osg")
        other = block;
    }
    Check(child && other, "Missing test attachments");
    std::copy_n(bytes.begin() + child, 4, bytes.begin() + other);
    sim.Read(rom, {{member.Name(member.U32(20)), bytes, 0, 1}});
    Check(Find("c_ribbon_kao_osg").parent == -1 &&
              Find("c_fhair_l_osg").parent == -1 && sim.scratch.size() == 35 &&
              sim.objects[0].count == 36,
          "Ambiguous parent was guessed from one child");
  }

  // 单件装备里普通前发和发带可以分别进入合并和六阶段，两种播放路径共用装配结果。
  void CheckBase(const Rom& rom) {
    Load(rom, "lukitm531");
    int staged = 0, combined = 0;
    for (const auto& chain : sim.chains) {
      const auto& route = chain.settings.route;
      Check(!route.full && route.calc_type != 1,
            "Unexpected base state " + chain.external);
      if (route.Combined())
        ++combined;
      else
        ++staged;
    }
    Check(staged == 4 && combined == 18, "Mixed base-object paths were lost");
  }

  // 参考表只知道关联声明。另从实际物件恢复层级，核对连线端点及其对全对象的影响。
  void CheckLinks(const Rom& rom, const std::string& object,
                  const std::string& key, int declared, int expected_roots) {
    Load(rom, object.substr(0, object.find('_')));
    Physics::Impl::Preset preset;
    preset.defaults = sim.ReadProfile(key, false);
    sim.BindProfile(preset, -1);
    sim.InstallBindings();
    int bound = 0, roots = 0;
    for (const auto& chain : sim.chains) {
      if (chain.object != object)
        continue;
      ++roots;
      bound += int(chain.links.size());
      Check(chain.settings.route.full,
            "Missing full stage flag on " + key + "/" + chain.external);
    }
    Check(bound == declared, "Unbound BOC in " + key + "/" + object);
    Check(roots == expected_roots, "Unbound root in " + key + "/" + object);
  }

  // 重新选取专用记录时不能让上一个根的全表开关残留。实际 BOC 两端存在才设位。
  void CheckSwitch(const Rom& rom) {
    Load(rom, "mikitm655");
    const auto full = [&] {
      return std::all_of(sim.chains.begin(), sim.chains.end(),
                         [](const auto& c) { return c.settings.route.full; });
    };
    Physics::Impl::Preset preset;
    preset.by_start[5528] = sim.ReadProfile("PV219_GIRL_5528", false);
    preset.by_start[5622] = sim.ReadProfile("PV219_GIRL_5622", false);
    sim.BindProfile(preset, 5528);
    sim.InstallBindings();
    Check(full(), "Positive collision failed to select full table");
    sim.BindProfile(preset, 5622);
    sim.InstallBindings();
    const bool bound =
        std::any_of(sim.chains.begin(), sim.chains.end(),
                    [](const auto& c) { return !c.links.empty(); });
    Check(bound && full(), "Valid cross-chain BOC association was ignored");
    sim.BindProfile({}, 5623);
    sim.InstallBindings();
    Check(full(), "Missing record cleared prior routing");
  }

  // ft_live 的 11 个动作段均实测到外衣全表标志。四段专用档会重新读取
  // 61 条根设置，不能丢失身体链和没有独立碰撞标志的服装链的阶段资格。
  void CheckGarmentProfiles(const Rom& rom) {
    Load(rom, "mikitm095");
    Physics::Impl::Preset preset;
    for (int frame : {4182, 5622, 6634, 6830}) {
      auto& record = preset.by_start[frame];
      record =
          sim.ReadProfile(OsageProfiles::MotionKey("PV219_GIRL", frame), false);
      Check(record.garments.size() == 61, "Missing garment roots");
    }
    for (int frame :
         {4182, 4724, 5622, 6634, 6738, 6762, 6808, 6830, 7040, 7180, 7304}) {
      sim.BindProfile(preset, frame);
      sim.InstallBindings();
      sim.Activate(&preset, frame);
      for (const auto& chain : sim.chains) {
        const auto& route = chain.settings.route;
        Check(!chain.head && route.full && !route.Combined(),
              "Garment selected merged clock at " + std::to_string(frame) +
                  "/" + chain.external);
      }
    }
    sim.Activate(nullptr, -1);
  }

  // 稀疏档只改一条根，阶段开关仍按装备同步。嵌套撤销时恢复上一档，
  // 保留未覆盖根的 calc_type 和其他装备的时钟。
  void CheckSparseGarment() {
    sim.chains.resize(3);
    sim.chains[1].settings.route.calc_type = 1;
    sim.chains[2].source = 1;
    Physics::Impl::Overrides outer, inner;
    outer.garments.emplace_back(0, sim.chains[0]);
    outer.garments[0].second.settings.route.full = true;
    inner.garments.emplace_back(1, sim.chains[1]);
    auto expect = [&](bool full) {
      Check(sim.chains[0].settings.route.full == full &&
                sim.chains[1].settings.route.full == full &&
                sim.chains[1].settings.route.Combined() &&
                !sim.chains[2].settings.route.full,
            "Sparse profile changed a sibling or leaked to another object");
    };
    sim.SwapSettings(&outer);
    expect(true);
    sim.SwapSettings(&inner);
    expect(false);
    sim.SwapSettings(&inner);
    expect(true);
    sim.SwapSettings(&outer);
    expect(false);
  }

  // 构造单根时故意缺少 BOC 另一端，或使外部记录的点数失配。两次都用原始参数。
  void CheckFallback(const Rom& rom) {
    sim.resources.root = rom.root;
    auto& obj = sim.objects.emplace_back();
    obj.object = "mikitm655_atam_atama_155__divskn";
    obj.count = 1;
    auto& chain = sim.chains.emplace_back();
    chain.object = obj.object;
    chain.head = true;
    chain.nodes.resize(1);
    chain.nodes[0].rest = chain.nodes[0].rotation = chain.local =
        chain.reference = Identity();
    chain.external = "c_mnrbn_a_l_osg";
    Physics::Impl::Preset preset;
    preset.by_start[5622] = sim.ReadProfile("PV219_GIRL_5622", false);
    sim.BindProfile(preset, 5622);
    sim.InstallBindings();
    Check(!chain.settings.links.empty() && chain.links.empty() &&
              !chain.settings.route.full,
          "Unresolved BOC forced staged execution");
    sim.PrepareProfiles({});
    chain.external = "c_fhair_l_osg";
    chain.settings.route.calc_type = 1;
    preset.by_start[5528] = sim.ReadProfile("PV219_GIRL_5528", false);
    sim.BindProfile(preset, 5528);
    sim.InstallBindings();
    Check(chain.settings.route.full && chain.settings.route.calc_type == 1 &&
              chain.settings.route.Combined(),
          "Fallback lost the external flag or embedded type");
    sim.PrepareProfiles({});
    Check(!chain.settings.route.full, "Reload retained a stale object flag");
  }
};

namespace {
// 依据两张表的同序对象键从原包逐项取出根参数。仅对已经确定的项目断言具体路径。
void CheckProfiles(const Rom& rom, const fs::path& path) {
  const auto objects = Read(path / "objects.csv", 13);
  const auto roots = Read(path / "routes.csv", 12);
  std::size_t offset = 0;
  int conditional = 0;
  for (const auto& object : objects) {
    const auto& member = object[4];
    const std::string suffix = "_ext_skp_" + object[3] + ".txt";
    Check(member.ends_with(suffix), "Unexpected SKP name " + member);
    const auto key = member.substr(0, member.size() - suffix.size());
    std::istringstream input(ReadSettings(rom, key, object[3]));
    solver::Parameters params;
    params.Parse(input);
    int positive = 0, type1 = 0, type2 = 0, links = 0, normals = 0;
    std::vector<OsageRoute> routes;
    const auto count = std::stoi(object[5]);
    for (int i = 0; i < count; ++i) {
      const auto& row = roots.at(offset + i);
      const auto& name = row[4];
      const int nodes = std::stoi(row[5]);
      Check(std::equal(object.begin(), object.begin() + 4, row.begin()) &&
                params.Number(name + ".node.length", -1) == nodes,
            "Wrong object or root " + member + "/" + name);
      solver::Settings settings{};
      settings.Read(params, name, nodes);
      const auto& route = settings.route;
      const int boc = int(params.Number(name + ".root.boc.length"));
      Check(settings.raw_collision == std::stoi(row[6]) &&
                route.calc_type == std::stoi(row[7]) &&
                boc == std::stoi(row[8]) &&
                settings.normal_refs == std::stoi(row[9]) &&
                (!route.full && route.Combined() == (route.calc_type != 2)),
            "Wrong route fields in " + member + "/" + name);
      positive += NeedsFullStages(settings.raw_collision, true, false, false);
      type1 += route.calc_type == 1;
      type2 += route.calc_type == 2;
      links += boc;
      normals += settings.normal_refs;
      routes.push_back(route);
    }
    const bool possible = !positive && (links || normals);
    const std::string full =
        positive ? "yes" : (possible ? "conditional" : "no");
    Check(positive == std::stoi(object[6]) && type1 == std::stoi(object[7]) &&
              type2 == std::stoi(object[8]) && links == std::stoi(object[9]) &&
              normals == std::stoi(object[10]) && full == object[11],
          "Wrong stage flag for " + member);
    if (possible && links > 0)
      OsageFixture{}.CheckLinks(rom, object[3], key, links, count);
    for (auto route : routes) {
      const auto& row = roots.at(offset++);
      route.full = positive > 0;
      const auto label = RouteLabel(route, possible);
      Check(row[10] == full && row[11] == label,
            "Wrong route for " + member + "/" + row[4]);
      conditional += label == "conditional";
    }
  }
  Check(offset == roots.size(), "Extra root records");
  std::cout << objects.size() << " original profiles, " << offset << " roots, "
            << conditional << " conditional\n";
}
}  // namespace
}  // namespace anydiva::rig

// 参数依次为解包 ROM 根目录和逆向资料的 physics/warmup 目录。
int main(int argc, char** argv) try {
  using namespace anydiva::rig;
  Check(argc == 3, "Usage: osage_route_test ROM warmup");
  const auto rom = anydiva::Rom::Open(argv[1]);
  CheckPaths(argv[2]);
  CheckProfiles(rom, argv[2]);
  OsageFixture{}.CheckBase(rom);
  OsageFixture{}.CheckAuxiliary(rom, "mikitm655", "c_ribbon_kao_base_osg",
                                "c_ribbon_kao_osg", 12, 1, 36);
  OsageFixture{}.CheckMirror(rom);
  OsageFixture{}.CheckExcluded(rom, "mikitm605", "c_level_02_center_02_osg",
                               "c_level_02_l_01_osg", 9, 4);
  OsageFixture{}.CheckExcluded(rom, "kaiitm015", "c_cordt_b_osg",
                               "c_cordt_c_osg", 0, 1);
  OsageFixture{}.CheckAmbiguous(rom);
  OsageFixture{}.CheckSwitch(rom);
  OsageFixture{}.CheckGarmentProfiles(rom);
  OsageFixture{}.CheckSparseGarment();
  OsageFixture{}.CheckFallback(rom);
  return 0;
} catch (const std::exception& e) {
  std::cerr << "osage_route_test " << e.what() << '\n';
  return 1;
}
