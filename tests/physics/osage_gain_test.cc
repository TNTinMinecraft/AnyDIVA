#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "physics/solver_internal.h"

namespace anydiva::rig {
namespace {
namespace fs = std::filesystem;
using solver::Parameters;
using solver::Settings;

// 失败时保留原始配置键与自由点编号，便于回查逐点表。
void Check(bool ok, const std::string& context) {
  if (!ok)
    throw std::runtime_error(context);
}

// 参考表只含无引号的 ASCII 数据，末列 move_cancel 可空，不能把空字段当零。
class Reference {
 public:
  explicit Reference(const fs::path& path) : input_(path) {
    std::string header;
    Check(bool(std::getline(input_, header)),
          "Missing reference " + path.string());
  }

  // 表内各行按配置键和点编号有序，避免把全部逐点样例留在内存中。
  bool Read(std::size_t count) {
    std::string line;
    if (!std::getline(input_, line))
      return false;
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    fields.clear();
    std::size_t start = 0;
    for (;;) {
      auto comma = line.find(',', start);
      fields.push_back(line.substr(start, comma - start));
      if (comma == std::string::npos)
        break;
      start = comma + 1;
    }
    Check(fields.size() == count,
          "Unexpected column count in " + fields.front());
    return true;
  }

  std::vector<std::string> fields;

 private:
  std::ifstream input_;
};

// 两个键成对读取。静态跟随缺省为负，显式零禁止普通动态跟随。
void CheckMissingKeys() {
  Parameters params;
  Settings settings{};
  for (int mask = 0; mask < 4; ++mask) {
    params.data.clear();
    if (mask & 1)
      params.data["r.root.force"] = "0.04";
    if (mask & 2)
      params.data["r.root.force_gain"] = "0.5";
    settings.Read(params, "r", 3);
    const float expected = mask == 3 ? .04f : 0.f;
    Check(settings.Axial(0) == expected &&
              settings.Axial(2) == expected * .25f &&
              settings.gain == (mask == 3 ? .5f : 0.f) &&
              std::bit_cast<std::uint32_t>(settings.cancel) == 0xbc23d70au,
          "Incomplete force pair or wrong move_cancel default");
  }
  params.data["r.root.force_gain"] = "0";
  params.data["r.root.move_cancel"] = "0";
  settings.Read(params, "r", 2);
  Check(settings.axial.size() == 2 && settings.Axial(0) == .04f &&
            settings.Axial(1) == 0 && settings.cancel == 0,
        "Zero gain cleared the first free node");
}

// 按真实 MOT 编号反查名称。系数取自散装 SKP 或 FARC，不把 CSV 输入直接喂给算法。
void CheckProfiles(const Rom& rom, const fs::path& path) {
  std::map<int, std::string> names;
  for (const auto& song : rom.songs)
    for (const auto& [index, entry] : song.osage_init)
      if (const auto* motion = rom.Motion(entry.motion))
        names.emplace(motion->id, entry.motion);

  Reference profiles(path / "profiles.csv"), nodes(path / "nodes.csv");
  int ordinary = 0, special = 0, checked = 0;
  Parameters params;
  std::string last;
  while (profiles.Read(12)) {
    const auto& row = profiles.fields;
    const auto& key = row[0];
    const auto& object = row[4];
    const auto& root = row[5];
    const int count = std::stoi(row[6]);
    const bool base = key.starts_with("base-");
    std::string clip;
    if (!base)
      clip = OsageProfiles::MotionKey(names.at(std::stoi(row[2])),
                                      std::stoi(row[3]));
    const auto source = object + "/" + clip;
    if (source != last) {
      params.data.clear();
      if (base) {
        Check(params.Read(rom.Local("skin_param/ext_skp_" + object + ".txt")),
              source);
      } else {
        std::istringstream input(ReadSettings(rom, clip, object));
        params.Parse(input);
      }
      last = source;
    }
    Check(count > 0 && params.Number(root + ".node.length", -1) == count,
          key + " wrong free-node count in " + source);
    Settings settings{};
    settings.Read(params, root, count);
    Check(settings.axial.size() == std::size_t(count) &&
              settings.force == std::stof(row[7]) &&
              settings.gain == std::stof(row[8]) &&
              settings.cancel == (row[11].empty() ? -.01f : std::stof(row[11])),
          key + " root parameters disagree for " + source + "/" + root);
    for (int j = 0; j < count; ++j) {
      Check(nodes.Read(7), key + " missing free node");
      const auto& point = nodes.fields;
      Check(point[0] == key && std::stoi(point[1]) == j + 1 &&
                std::stoi(point[2]) == j &&
                std::bit_cast<std::uint32_t>(settings.Axial(j)) ==
                    std::stoul(point[4], nullptr, 16),
            key + " wrong axial bits at " + std::to_string(j + 1));
      ++checked;
    }
    if (base)
      ++ordinary;
    else
      ++special;
  }
  Check(ordinary > 0 && special > 0 && !nodes.Read(7),
        "Incomplete gain reference tables");
  std::cout << ordinary << " base and " << special << " motion roots, "
            << checked << " axial values\n";
}
}  // namespace

// 用真实对象和成员建立最小链，检查选择与回跳，不让接触或预录轨迹掩盖参数误差。
struct OsageFixture {
  Physics::Impl sim;

  // N[0] 是挂点，测试链的 nodes 只放自由点。
  void Add(const Rom& rom, const std::string& name, const std::string& root,
           int count) {
    sim.resources.root = rom.root;
    Parameters params;
    Check(params.Read(rom.Local("skin_param/ext_skp_" + name + ".txt")), name);
    auto& chain = sim.chains.emplace_back();
    chain.source = sim.objects.size();
    auto& object = sim.objects.emplace_back();
    object.object = chain.object = name;
    object.count = count;
    chain.external = root;
    chain.reference = Identity();
    chain.nodes.resize(count);
    for (auto& node : chain.nodes) {
      node.span = .1f;
      node.rotation = node.rest = Identity();
    }
    chain.Prepare(Identity(), params);
  }

  // 动作通用配置替换全部系数。未命中保持旧绑定，已命中但点数不符则退回内置。
  void CheckSwap(const Rom& rom) {
    constexpr auto kObject = "lukitm533_atam_atama_33__divskn";
    constexpr auto kClip = "CMN_EDT_01_030A";
    Add(rom, kObject, "c_fhair_osg", 5);
    Add(rom, kObject, "c_fhair_osg", 4);
    OsageProfiles plan;
    plan.starts[kClip] = {};
    sim.PrepareProfiles(plan);
    const auto& chosen = sim.presets.at(kClip);
    const auto embedded = sim.chains[0].settings.axial;
    const auto short_chain = sim.chains[1].settings.axial;
    Check(embedded.front() == .04f && short_chain.size() == 4,
          "Wrong built-in root");
    sim.BindProfile(chosen, 0);
    sim.InstallBindings();
    const auto loaded = sim.chains[0].settings.axial;
    Check(loaded.front() == .015f && loaded.back() == .015f / 16 &&
              sim.chains[1].settings.axial == short_chain,
          "Invalid whole-chain fallback");
    const auto saved = sim.current;
    sim.BindProfile({}, 17);
    sim.InstallBindings();
    Check(sim.chains[0].settings.axial == loaded,
          "A missing record discarded the binding");
    Physics::Impl::Preset invalid;
    invalid.defaults.bindings.emplace_back(0, 0);
    sim.BindProfile(invalid, 18);
    sim.InstallBindings();
    Check(sim.chains[0].settings.axial == embedded,
          "A mismatched record kept stale parameters");
    sim.current = saved;
    sim.InstallBindings();
    Check(sim.chains[0].settings.axial == loaded,
          "Checkpoint lost the selected root");
    sim.PrepareProfiles({});
    Check(sim.chains[0].settings.axial == embedded,
          "Reload kept the old selection");
  }

  // 0x41 在 470 触发。固定步跨过事件时用原始事件帧，显示采样不得提前安装未来配置。
  void CheckEvent(const Rom& rom) {
    Add(rom, "lukitm540_atam_atama_40__divskn", "c_fhair_l_osg", 8);
    MotionLayer layer;
    layer.name = "PV083_HPN_00_C00_00A";
    layer.set = "PV083";
    layer.motion_id = 1995;
    layer.skin_frame = 0;
    layer.frame = 469;
    const auto layers = std::span(&layer, 1);
    sim.Select(layers, true);
    Check(sim.chains[0].settings.force == .025f,
          "Future 0x41 applied before the event");
    sim.current.external.motion_id = layer.motion_id;
    sim.current.external.frame = 469;
    const auto prior = sim.current;
    layer.frame = 472;
    sim.Select(layers);
    Check(sim.chains[0].settings.force == .025f, "Draw consumed the event");
    sim.Select(layers, true);
    Check(sim.current.profile_frame == 470 &&
              sim.chains[0].settings.force == .065f,
          "0x41 did not select its own frame");
    sim.current.external.frame = 472;
    layer.frame = 473;
    sim.Select(layers, true);
    Check(sim.chains[0].settings.force == .065f,
          "Ordinary tick replaced event parameters");
    sim.current = prior;
    layer.frame = 469;
    sim.Select(layers, true);
    Check(sim.chains[0].settings.force == .025f,
          "Seek retained a future binding");
  }
};
}  // namespace anydiva::rig

// 入口使用解包 ROM 根和逆向资料的 physics/deep 目录。
int main(int argc, char** argv) try {
  using namespace anydiva::rig;
  Check(argc == 3, "Usage: osage_gain_test ROM deep");
  const auto rom = anydiva::Rom::Open(argv[1]);
  CheckMissingKeys();
  CheckProfiles(rom, fs::path(argv[2]) / "gain");
  OsageFixture{}.CheckSwap(rom);
  OsageFixture{}.CheckEvent(rom);
  return 0;
} catch (const std::exception& e) {
  std::cerr << "osage_gain_test " << e.what() << '\n';
  return 1;
}
