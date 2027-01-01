// 遍历目录中的全部 DSC，包括未在菜单中出现的文件。原始指令只计一次，分支分开投影。
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "gameplay/rhythm.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva {
namespace {

namespace fs = std::filesystem;

// routed 只指演出时间轴分发。控制、节奏和演员选择由其他路径消费。
struct Count {
  std::array<int, 3> gates{};
  std::array<int, 2> enabled{};
  std::array<int, 2> routed{};
  int total = 0;
  int unprojected = 0;
  std::size_t first = 0;
  std::size_t first_unprojected = 0;
};

// 逐项写 CSV 文本字段，保留带空格、逗号和引号的文件名。
void Text(std::ostream& out, std::string_view value) {
  out << '"';
  for (const char c : value) {
    if (c == '"')
      out << '"';
    out << c;
  }
  out << '"';
}

// 样本保留字节偏移、原始脚本刻度和参数。首个 TIME 之前的空刻度不等同于 0。
void Example(std::ostream& out, const DscScript& script, std::size_t index) {
  const auto& cmd = script.commands.at(index);
  out << "0x" << std::hex << cmd.offset << std::dec << ',';
  if (cmd.tick)
    out << *cmd.tick;
  out << ',' << cmd.branch << ',';
  std::ostringstream args;
  for (int value : script.Args(cmd)) {
    if (args.tellp() != 0)
      args << ' ';
    args << value;
  }
  Text(out, args.str());
}

// 独立重建两条分支。目标预扫在 PV_END 停止，原始统计和审计轨迹仍覆盖文件尾。
void Scan(const fs::path& path, const fs::path& root, std::ostream& files,
          std::ostream& counts, std::ostream& trace,
          const std::set<int>& filter, std::optional<int> edit_mode) {
  const auto relative = path.lexically_relative(root).generic_u8string();
  const std::string key(relative.begin(), relative.end());
  const DscScript script = DscScript::Load(path);
  std::map<int, Count> stats;
  for (std::size_t i = 0; i < script.commands.size(); ++i) {
    const auto& cmd = script.commands[i];
    auto& row = stats[cmd.op];
    if (row.total++ == 0)
      row.first = i;
    ++row.gates.at(cmd.branch);
  }
  std::vector<bool> projected(script.commands.size());
  std::array<int, 2> targets{}, after_end{};
  for (int b : {1, 2}) {
    const auto timeline = ChartTimeline::Project(script, b, edit_mode);
    const auto chart = RhythmChart::Read(script, b);
    int expected = 0;
    bool ended = false;
    for (std::size_t i = 0; i < script.commands.size(); ++i) {
      const auto& cmd = script.commands[i];
      if (!cmd.Enabled(b))
        continue;
      auto& row = stats.at(cmd.op);
      ++row.enabled[b - 1];
      // 254F80 与 103CDD49 共用 END / PV_END 出口，二者都不受分支限制。
      if (cmd.op == 32)
        ended = true;
      if (cmd.op == 6) {
        if (ended)
          ++after_end[b - 1];
        else
          ++expected;
      }
      if (timeline.routed.at(i)) {
        ++row.routed[b - 1];
        projected[i] = true;
      }
    }
    if (chart.targets != expected)
      throw std::runtime_error("TARGET count before PV_END on branch " +
                               std::to_string(b) + " expected " +
                               std::to_string(expected) + ", got " +
                               std::to_string(chart.targets));
    targets[b - 1] = chart.targets;
  }
  // 按原始偏移合并两分支。公共段任一分支接收即视为已投影，不按两条路线重复计数。
  for (std::size_t i = 0; i < script.commands.size(); ++i) {
    const auto& cmd = script.commands[i];
    if (!projected[i]) {
      auto& row = stats.at(cmd.op);
      if (row.unprojected++ == 0)
        row.first_unprojected = i;
    }
    if (filter.contains(cmd.op)) {
      Text(trace, key);
      trace << ',' << cmd.op << ',' << cmd.Name() << ',' << projected[i] << ',';
      Example(trace, script, i);
      trace << '\n';
    }
  }
  Text(files, key);
  files << ',' << script.version << ',' << script.modern << ','
        << script.commands.size() << ',' << stats.size() << ','
        << script.MusicTick(1) << ',' << script.MusicTick(2) << ','
        << targets[0] << ',' << targets[1] << ',' << after_end[0] << ','
        << after_end[1] << '\n';
  for (const auto& [op, row] : stats) {
    Text(counts, key);
    counts << ',' << op << ',' << script.commands[row.first].Name() << ','
           << row.total;
    for (auto value : row.gates)
      counts << ',' << value;
    for (auto value : row.enabled)
      counts << ',' << value;
    for (auto value : row.routed)
      counts << ',' << value;
    counts << ',' << row.unprojected << ',';
    Example(counts, script, row.first);
    counts << ',';
    if (row.unprojected)
      Example(counts, script, row.first_unprojected);
    else
      counts << ",,,";
    counts << '\n';
  }
}

// 输出目录由调用者指定。解码失败时继续扫描其他文件，末尾报告非零退出码。
int Audit(const fs::path& rom, const fs::path& output,
          const std::set<int>& filter) {
  std::vector<fs::path> paths;
  for (const auto& f : fs::recursive_directory_iterator(rom)) {
    if (!f.is_regular_file())
      continue;
    auto ext = f.path().extension().string();
    for (char& c : ext)
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    if (ext == ".dsc")
      paths.push_back(f.path());
  }
  if (paths.empty())
    throw std::runtime_error("No DSC scripts");
  std::sort(paths.begin(), paths.end());
  fs::create_directories(output);
  std::ofstream files(output / "files.csv");
  std::ofstream counts(output / "counts.csv");
  std::ofstream trace(output / "trace.csv");
  trace.exceptions(std::ios::failbit | std::ios::badbit);
  trace << "script,id,name,projected,offset,tick,gate,args\n";
  files.exceptions(std::ios::failbit | std::ios::badbit);
  counts.exceptions(std::ios::failbit | std::ios::badbit);
  files << "script,version,modern,commands,opcodes,music_tick_1,music_tick_2,"
           "targets_1,targets_2,post_pv_end_targets_1,post_pv_end_targets_2\n";
  counts << "script,id,name,count,mode0,mode1,mode2,enabled1,enabled2,"
            "routed1,routed2,unprojected,offset,tick,gate,args,"
            "unprojected_offset,unprojected_tick,unprojected_gate,"
            "unprojected_args\n";
  // 完整 ROM 与实际装载使用同一份 pv_db.edit。只扫描解出的脚本目录或无绑定脚本
  // 时没有曲目元数据，交给投影器按指令布局判断坐标单位。
  std::map<fs::path, std::optional<int>> modes;
  if (fs::is_regular_file(rom / "pv_db.txt")) {
    const auto library = Rom::Open(rom);
    for (const auto& song : library.songs) {
      for (const auto& chart : song.charts) {
        if (!chart.exists)
          continue;
        auto [it, inserted] =
            modes.emplace(chart.path.lexically_normal(), song.edit);
        // 不同曲目可共用谱面。元数据冲突时不依赖索引遍历顺序。
        if (!inserted && it->second != song.edit)
          it->second.reset();
      }
    }
  }
  int errors = 0;
  for (const auto& path : paths) {
    try {
      const auto mode = modes.find(fs::absolute(path).lexically_normal());
      Scan(path, rom, files, counts, trace, filter,
           mode == modes.end() ? std::nullopt : mode->second);
    } catch (const std::exception& e) {
      ++errors;
      std::cerr << path << ": " << e.what() << '\n';
    }
  }
  trace.close();
  files.close();
  counts.close();
  std::cout << paths.size() << " DSC files, " << errors << " errors\n";
  return errors ? 1 : 0;
}

}  // namespace
}  // namespace anydiva

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "Usage: dsc_coverage ROM OUTPUT [TRACE_OPCODE ...]\n";
    return 2;
  }
  try {
    std::set<int> filter;
    for (int i = 3; i < argc; ++i) {
      std::string_view arg = argv[i];
      int op{};
      const auto last = arg.data() + arg.size();
      const auto result = std::from_chars(arg.data(), last, op);
      if (result.ec != std::errc{} || result.ptr != last || op < 0 || op > 106)
        throw std::invalid_argument("Expected opcode 0..106");
      filter.insert(op);
    }
    return anydiva::Audit(argv[1], argv[2], filter);
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
