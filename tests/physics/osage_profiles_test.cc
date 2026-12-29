#include "physics/osage_profiles.h"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "physics/osage_motion.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
namespace fs = std::filesystem;
using namespace anydiva;
using namespace anydiva::rig;
using Row = std::map<std::string, std::string>;

// 异常交给入口统一输出，保留具体资源键供复查。
void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 这些逆向表没有引号和嵌套分隔符。保留末尾空字段，避免可选参数缺失造成串列。
std::vector<std::string> Split(std::string line) {
  if (!line.empty() && line.back() == '\r')
    line.pop_back();
  std::vector<std::string> fields;
  std::size_t start = 0;
  for (;;) {
    auto comma = line.find(',', start);
    fields.push_back(line.substr(start, comma - start));
    if (comma == std::string::npos)
      return fields;
    start = comma + 1;
  }
}

// 按表头读取，参考资料调整列顺序或增加字段时无需重排测试。
std::vector<Row> Read(const fs::path& path) {
  std::ifstream input(path);
  std::string line;
  Check(bool(std::getline(input, line)), "Missing reference " + path.string());
  if (line.starts_with("\xef\xbb\xbf"))
    line.erase(0, 3);
  const auto names = Split(line);
  std::vector<Row> rows;
  while (std::getline(input, line)) {
    auto fields = Split(line);
    Check(fields.size() == names.size(),
          "Invalid column count in " + path.string());
    auto& row = rows.emplace_back();
    for (std::size_t i = 0; i < fields.size(); ++i)
      row.emplace(names[i], std::move(fields[i]));
  }
  Check(!rows.empty(), "Empty reference " + path.string());
  return rows;
}

// 空值、越界值和尾随垃圾必须报错，不能混作合法的第零帧。
int Number(const std::string& text) {
  int value = 0;
  const auto* end = text.data() + text.size();
  const auto [pos, error] = std::from_chars(text.data(), end, value);
  Check(error == std::errc{} && pos == end, "Invalid integer " + text);
  return value;
}

// 独立检查 PV 原表序号、舞台和 MOT 编号。遗漏整首或重复一项时禁止缩小测试集合。
void CheckInitialization(const Rom& rom, const fs::path& path) {
  const auto entries = Read(path / "cache/init.csv");
  std::map<int, std::set<int>> indices;
  for (const auto& row : entries) {
    const int pv = Number(row.at("pv"));
    const int index = Number(row.at("init_index"));
    const auto* song = rom.Find(pv);
    const auto& name = row.at("motion");
    const auto* motion = rom.Motion(name);
    Check(song && song->osage_init.contains(index) &&
              indices[pv].insert(index).second,
          "Missing or duplicate osage_init for " + name);
    const auto& entry = song->osage_init.at(index);
    Check(entry.motion == name && entry.frame == Number(row.at("frame")) &&
              entry.stage == row.at("stage") && motion &&
              motion->id == Number(row.at("motion_id")) &&
              motion->set == row.at("motion_set"),
          "Wrong PV or MOT record for " + name + " frame " + row.at("frame"));
  }

  // 同名动作按本槽归属展开。帧来自动作局部时间，同一 PV 同帧的不同演员不可互相替代。
  int checked = 0;
  for (const auto& song : rom.songs) {
    Check(indices[song.id].size() == song.osage_init.size(),
          "Unlisted initialization record in PV " + std::to_string(song.id));
    if (song.osage_init.empty())
      continue;
    Check(song.Choose() != nullptr,
          "Missing chart for PV " + std::to_string(song.id));
    for (const auto& chart : song.charts) {
      if (!chart.exists)
        continue;
      for (int branch : {1, 2}) {
        const auto timeline = ChartTimeline::Load(chart.path, branch);
        std::map<std::string, std::set<int>> slots;
        for (const auto& cue : timeline.motions)
          slots[song.Motion(cue.performer, cue.index, &chart)].insert(
              cue.performer);
        std::map<int, OsageProfiles> plans;
        for (const auto& [slot, parts] : song.parts)
          plans.emplace(slot,
                        OsageProfiles::Collect(song, timeline, slot, &rom));
        for (const auto& [index, entry] : song.osage_init) {
          std::set<int> found;
          for (const auto& [slot, plan] : plans) {
            const auto key = plan.starts.find(entry.motion);
            if (key != plan.starts.end() && key->second.contains(entry.frame))
              found.insert(slot);
          }
          Check(!found.empty() && found == slots[entry.motion],
                "Wrong slots for " + entry.motion + " frame " +
                    std::to_string(entry.frame) + " chart " + chart.label +
                    " branch " + std::to_string(branch));
          ++checked;
        }
      }
    }
  }
  Check(checked > 0, "No chart initializations");
  std::cout << entries.size() << " initialization records, " << checked
            << " chart/branch keys\n";
}

// 由独立的对象、类别、外力组表展开期望值。例外只改变跟随通道，不改变外力槽。
void CheckBindings(const Rom& rom, const fs::path& path) {
  using Follow = OsageMotion::Follow;
  using Root = std::pair<std::string, std::string>;
  const OsageGroups groups(rom);
  std::set<Root> exceptions;
  for (const auto& row : Read(path / "exception-roots.csv")) {
    const auto& object = row.at("uid");
    const auto& root = row.at("root");
    Check(Number(row.at("outer_exception")) == 1 &&
              exceptions.emplace(object, root).second &&
              groups.Bind(object, root, 1).follow == Follow::kOuter,
          "Wrong outer-follow exception " + object + "/" + root);
  }

  std::map<int, int> slots;
  for (const auto& row : Read(path / "forces/groups.csv")) {
    const int slot = Number(row.at("target_slot"));
    Check(slot == 15 || slot == 16, "Unknown force target slot");
    slots.emplace(Number(row.at("group")), slot == 15 ? 1 : 10);
  }
  const auto roots = Read(path / "forces/roots.csv");
  std::set<Root> forces;
  for (const auto& object : Read(path / "forces/objects.csv")) {
    const auto& name = object.at("object");
    const auto before = forces.size();
    for (const auto& row : roots) {
      if (row.at("category") != object.at("category"))
        continue;
      const auto& root = row.at("root");
      const int part = Number(row.at("group"));
      const int slot = slots.at(part);
      const auto expected = slot == 10 || exceptions.contains({name, root})
                                ? Follow::kOuter
                                : Follow::kHair;
      const auto binding = groups.Bind(name, root, slot);
      Check(forces.emplace(name, root).second && binding.force.part == part &&
                binding.force.start == Number(row.at("exf")) &&
                binding.follow == expected &&
                groups.Bind(name, root, slot == 10 ? 1 : 10).force.part == -1,
            "Incorrect force or follow binding " + name + "/" + root);
    }
    Check(forces.size() > before, "Missing category for " + name);
  }
  std::cout << forces.size() << " force roots, " << exceptions.size()
            << " follow exceptions, " << forces.size() + exceptions.size()
            << " bindings\n";
}
}  // namespace

// 首参为解包 ROM 根目录，次参为包含 cache 和 forces 的 transition 参考目录。
int main(int argc, char** argv) try {
  Check(argc == 3, "Usage: osage_profiles_test ROM transition");
  const auto rom = Rom::Open(argv[1]);
  CheckInitialization(rom, argv[2]);
  CheckBindings(rom, argv[2]);
  return 0;
} catch (const std::exception& e) {
  std::cerr << "osage_profiles_test " << e.what() << '\n';
  return 1;
}
