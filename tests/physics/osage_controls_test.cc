#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "physics/osage_motion.h"
#include "physics/osage_profiles.h"
#include "physics/solver_force.h"
#include "platform/number.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
namespace fs = std::filesystem;
using anydiva::ChartTimeline;
using anydiva::DscCommand;
using anydiva::DscScript;
using anydiva::rig::OsageMotion;

// 与 survey.py 的导出列严格对应。表头重排时需要一并更新。
enum Column : std::size_t {
  kFile,
  kTick,
  kSeconds,
  kOffset,
  kBranch,
  kBeforeEnd,
  kOpcode,
  kName,
  kActor,
  kP1,
  kP2,
  kFirstScale,
  kSecondScale,
  kFieldOrder,
  kFields,
  kOperations,
  kColumnCount
};

using Row = std::array<std::string, kColumnCount>;
using Reference = std::map<std::string, std::vector<Row>>;

// 失败时由外层补上脚本名，指令级错误另带原始字节偏移。
void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// transition/survey.py 的输出不含带引号字段。保留空通道及同刻重复写入。
Reference ReadReference(const fs::path& path) {
  std::ifstream input(path);
  std::string line;
  auto read_line = [&] {
    if (!std::getline(input, line))
      return false;
    if (line.ends_with('\r'))
      line.pop_back();
    return true;
  };
  Check(read_line(), "Missing controls.csv");
  if (line.starts_with("\xef\xbb\xbf"))
    line.erase(0, 3);
  Check(line ==
            "file,tick,seconds,offset,branch,before_first_end,opcode,name,"
            "actor,p1,p2,channel1_if_71,p2_scaled,relative_to_field,fields,"
            "ordered_ops",
        "Unexpected controls.csv header");
  Reference result;
  while (read_line()) {
    std::istringstream stream(line);
    Row row;
    for (auto& field : row)
      Check(bool(std::getline(stream, field, ',')), "Short controls.csv row");
    Check(stream.eof(), "Extra controls.csv field");
    result[row[kFile]].push_back(row);
  }
  Check(input.eof() && result.size() == 49, "Incomplete controls.csv");
  return result;
}

// 按字段本来的精度解析，特别保留乘 0.001f 产生的单精度末位。
template <typename T>
T Number(std::string_view text) {
  T value{};
  const char* end = text.data() + text.size();
  auto [pos, error] = anydiva::platform::FromChars(text.data(), end, value);
  Check(error == std::errc{} && pos == end, "Invalid reference number");
  return value;
}

// 同刻上下文只包括当前分支和公共段。只以正场号判定前后关系，
// ordered_ops 则保留原始场次、镜头、动作及物理指令顺序。
void CheckContext(const DscScript& script, const DscCommand& cue, int stop,
                  const Row& row) {
  bool before = false, after = false;
  std::string fields, operations;
  auto append = [](std::string& text, int value) {
    if (!text.empty())
      text += ' ';
    text += std::to_string(value);
  };
  for (const auto& other : script.commands) {
    if (other.offset >= stop)
      break;
    if (other.tick != cue.tick || (other.branch && other.branch != cue.branch))
      continue;
    if (other.op == 14 && script.Args(other)[0] > 0) {
      before |= other.offset > cue.offset;
      after |= other.offset < cue.offset;
      append(fields, script.Args(other)[0]);
    }
    if (other.op == 7 || other.op == 13 || other.op == 14 ||
        (other.op >= 69 && other.op <= 71))
      append(operations, other.op);
  }
  std::string relation = before ? "before" : "";
  if (after)
    relation += "after";
  Check(row[kFieldOrder] == relation && row[kFields] == fields &&
            row[kOperations] == operations,
        row[kOffset] + " same-tick order mismatch");
}

// 在按分支投影之前检查每个物理偏移一次，保留原始时间和全部三项输入。
void CheckCommand(const DscScript& script, const DscCommand& cue, int stop,
                  const Row& row) {
  std::ostringstream offset;
  offset << "0x" << std::hex << cue.offset;
  const auto args = script.Args(cue);
  Check(cue.tick == Number<int>(row[kTick]) &&
            *cue.tick / 100000. == Number<double>(row[kSeconds]) &&
            offset.str() == row[kOffset] &&
            cue.branch == Number<int>(row[kBranch]) && cue.offset < stop &&
            row[kBeforeEnd] == "1" && cue.op == Number<int>(row[kOpcode]) &&
            cue.Name() == row[kName],
        row[kOffset] + " DSC location, time or branch mismatch");
  Check(args.size() == 3 && args[0] == Number<int>(row[kActor]) &&
            args[1] == Number<int>(row[kP1]) &&
            args[2] == Number<int>(row[kP2]) &&
            (cue.op == 71 ? args[1] * .001f == Number<float>(row[kFirstScale])
                          : row[kFirstScale].empty()) &&
            args[2] * .001f == Number<float>(row[kSecondScale]),
        row[kOffset] + " actor, raw input or scaled channel mismatch");
  CheckContext(script, cue, stop, row);
}

// 按参考表独立选择分支并换算到音频时钟。跟随和步长保留所有写入；
// 风力只有采样接口，逐演员检查每次写入的前一个 tick 和生效 tick。
int CheckBranch(const DscScript& script, const std::vector<Row>& rows,
                const std::vector<std::size_t>& indices, int branch) {
  const auto timeline = ChartTimeline::Project(script, branch);
  int music = 0;
  for (const auto& cue : script.commands)
    if (cue.op == 25 && (cue.branch == 0 || cue.branch == branch))
      music = cue.tick.value_or(0);
  int count = 0;
  std::size_t step = 0, follow = 0;
  std::array<float, 6> wind;
  wind.fill(1);
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows[i];
    const int route = Number<int>(row[kBranch]);
    const bool enabled = route == 0 || route == branch;
    Check(timeline.routed.at(indices[i]) == enabled,
          row[kOffset] + " branch routing");
    if (!enabled)
      continue;
    ++count;
    const int tick = Number<int>(row[kTick]) - music;
    const double time = tick / 100000.;
    const int actor = Number<int>(row[kActor]);
    const float second = Number<float>(row[kSecondScale]);
    if (row[kOpcode] == "69") {
      auto& previous = wind.at(actor);
      Check(timeline.WindScale(actor, (tick - 1) / 100000.) == previous &&
                timeline.WindScale(actor, time) == second,
            row[kOffset] + " wind scale");
      previous = second;
    } else if (row[kOpcode] == "70") {
      const auto& key = timeline.osage_steps.at(step++);
      Check(key.time == time && key.slot == actor && key.scale == second &&
                timeline.OsageStep(actor, time) == second,
            row[kOffset] + " osage step");
    } else {
      const auto& key = timeline.osage_follow.at(follow++);
      Check(key.time == time && key.slot == actor &&
                key.hair == Number<float>(row[kFirstScale]) &&
                key.outer == second,
            row[kOffset] + " follow channels");
    }
  }
  Check(step == timeline.osage_steps.size() &&
            follow == timeline.osage_follow.size(),
        "Extra step or follow events");
  return count;
}

// 扫描整个原始 script 目录，避免额外控制指令因不在参考文件列表而被漏掉。
void Compare(const fs::path& directory, Reference reference) {
  int scanned = 0;
  std::array<int, 3> counts{};
  std::array<int, 2> projected{};
  for (const auto& entry : fs::directory_iterator(directory)) {
    const auto& path = entry.path();
    if (!entry.is_regular_file() || path.extension() != ".dsc")
      continue;
    const auto file = path.filename().string();
    try {
      const auto script = DscScript::Load(path);
      ++scanned;
      const auto stop = std::find_if(
          script.commands.begin(), script.commands.end(),
          [](const DscCommand& cue) { return cue.op == 0 || cue.op == 32; });
      Check(stop != script.commands.end(), "Missing END");
      auto it = reference.find(file);
      std::vector<std::size_t> indices;
      for (std::size_t i = 0; i < script.commands.size(); ++i) {
        const auto& cue = script.commands[i];
        if (cue.op < 69 || cue.op > 71)
          continue;
        Check(it != reference.end() && indices.size() < it->second.size(),
              "Unexpected physics control");
        CheckCommand(script, cue, stop->offset, it->second[indices.size()]);
        ++counts[cue.op - 69];
        indices.push_back(i);
      }
      if (it == reference.end())
        continue;
      Check(indices.size() == it->second.size(), "Missing physics controls");
      for (int branch : {1, 2})
        projected[branch - 1] +=
            CheckBranch(script, it->second, indices, branch);
      reference.erase(it);
    } catch (const std::exception& e) {
      throw std::runtime_error(file + " " + e.what());
    }
  }
  Check(reference.empty() && counts == std::array{76, 46, 350} &&
            projected == std::array{424, 456},
        "Incomplete controls or branch coverage");
  std::cout << scanned << " scripts, 49 with 472 controls, " << projected[0]
            << " normal and " << projected[1] << " success events checked\n";
}

// deep 的四张原始表都是不含引号的 ASCII 数据。按列名访问，保留末尾空字段。
using Fields = std::map<std::string, std::string>;

std::vector<Fields> ReadTable(const fs::path& path, std::size_t count) {
  std::ifstream input(path);
  std::string line;
  std::vector<std::string> names;
  std::vector<Fields> rows;
  while (std::getline(input, line)) {
    if (line.ends_with('\r'))
      line.pop_back();
    if (line.starts_with("\xef\xbb\xbf"))
      line.erase(0, 3);
    std::istringstream stream(line + ',');
    std::string value;
    if (names.empty()) {
      while (std::getline(stream, value, ','))
        names.push_back(value);
      continue;
    }
    auto& row = rows.emplace_back();
    for (const auto& name : names) {
      Check(bool(std::getline(stream, value, ',')),
            "Short row in " + path.string());
      row.emplace(name, value);
    }
    Check(stream.peek() == EOF && row.size() == names.size(),
          "Invalid column count");
  }
  Check(input.eof() && rows.size() == count,
        "Missing rows in " + path.string());
  return rows;
}

// 仅缓存本次需要的动作，表中所有样本都必须实际读到对应的 MOTHEAD。
struct MotionData {
  anydiva::Rom rom;
  std::map<int, OsageMotion> cache;

  const OsageMotion& Get(const Fields& row) {
    const auto& file = row.at("file");
    const int id = Number<int>(row.at("motion"));
    Check(file.starts_with("mothead_") && file.ends_with(".bin"),
          "Unexpected MOTHEAD name");
    if (!cache.contains(id))
      cache.emplace(
          id, OsageMotion::Load(rom, file.substr(8, file.size() - 12), id));
    return cache.at(id);
  }
};

// 0x40 仅零帧抑制普通候选。0x41 用事件帧查快照，不使用调用方跨过事件后的帧号。
void CheckTriggers(MotionData& data, const fs::path& deep) {
  std::map<int, std::size_t> counts;
  std::set<int> suppressed;
  int total = 0;
  for (const auto& row : ReadTable(deep / "triggers.csv", 893)) {
    const auto& motion = data.Get(row);
    const int id = Number<int>(row.at("motion"));
    const int frame = Number<int>(row.at("event_frame"));
    auto& index = counts[id];
    if (row.at("type_hex") == "40") {
      if (!frame)
        suppressed.insert(id);
      continue;
    }
    const auto events = motion.Preparations();
    Check(row.at("type_hex") == "41" && index < events.size() &&
              events[index].frame == frame &&
              events[index].iterations == Number<int>(row.at("steps_if_41")),
          "Missing 0x41 request for " + row.at("motion"));
    OsageMotion::Playback last;
    last.motion_id = id;
    last.frame = frame - .5f;
    const auto due = motion.DuePreparations(last, frame + .5);
    Check(due.size() == 1 && due.front().frame == frame,
          "Late 0x41 used current time");
    last.frame = frame;
    Check(motion.DuePreparations(last, frame).empty(),
          "Repeated 0x41 on pause");
    ++index;
    ++total;
  }
  for (const auto& [id, count] : counts) {
    const auto& motion = data.cache.at(id);
    Check(motion.Preparations().size() == count &&
              motion.SuppressDefaultZero() == suppressed.contains(id),
          "Unexpected zero suppression or preparation count");
  }
  Check(total == 853 && suppressed.size() == 5, "Incomplete 0x40/41 coverage");
}

// EDT 182 第 300 帧同组有两条记录。第二条只能读到第一条尚未求值的默认输出。
void CheckBlend(const anydiva::Rom& rom, const fs::path& path) {
  const auto motion = OsageMotion::Load(rom, "EDT", 182);
  OsageMotion::Spaces axes;
  axes.fill(anydiva::rig::Identity());
  OsageMotion::Playback state;
  motion.Advance(state, 299, axes);
  for (const auto& row : ReadTable(path / "blend.csv", 22)) {
    motion.Advance(state, Number<int>(row.at("frame")), axes);
    const auto& c = state.channels[2];
    Check(c.phase_age == Number<float>(row.at("phase_age_out")) &&
              c.blend_age == Number<float>(row.at("age_out")) &&
              c.current.force.x == Number<float>(row.at("out_x")) &&
              c.current.force.y == Number<float>(row.at("out_y")) &&
              c.current.force.z == Number<float>(row.at("out_z")) &&
              c.current.strength == Number<float>(row.at("out_m")) &&
              c.current.gain == Number<float>(row.at("out_q")),
          "EDT blend mismatch on frame " + row.at("frame"));
  }
}

// 先核对同帧追加，再从末键模拟回到零帧。六对符合首尾条件的记录随后又
// 被零帧另一条记录覆盖，最终输出的时钟由最后一次安装决定。
void CheckWrap(MotionData& data, const fs::path& path) {
  OsageMotion::Spaces axes;
  axes.fill(anydiva::rig::Identity());
  std::set<std::pair<int, int>> overwritten;
  for (const auto& row : ReadTable(path / "same-frame.csv", 130)) {
    const int group = Number<int>(row.at("group"));
    const int frame = Number<int>(row.at("frame"));
    const auto& motion = data.Get(row);
    OsageMotion::Playback state;
    if (frame > 0)
      motion.Advance(state, frame - 1, axes);
    motion.Advance(state, frame, axes);
    const auto& history = state.channels.at(group).previous;
    Check(anydiva::rig::Length2(history.force) == 0.f &&
              history.strength == 1.f && history.gain == 1.f,
          "Same-frame dispatch fabricated an output");
    if (frame == 0 && row.at("keep_clocks") == "0")
      overwritten.emplace(Number<int>(row.at("motion")), group);
  }
  int inherited = 0;
  for (const auto& row : ReadTable(path / "wrap.csv", 1426)) {
    const int id = Number<int>(row.at("motion"));
    const int group = Number<int>(row.at("group"));
    const auto& motion = data.Get(row);
    OsageMotion::Playback state;
    motion.Advance(state, Number<int>(row.at("old_start")) + 42.5, axes, 0.f);
    const auto& channel = state.channels.at(group);
    Check(channel.phase_age == 42.5f && channel.blend_age == 42.5f,
          "Invalid wrap source");
    motion.Advance(state, 0, axes, 0.f, true);
    const bool keep = !overwritten.contains({id, group});
    const float age = keep ? 42.5f : 0.f;
    Check(
        channel.phase_age == age && channel.blend_age == age,
        "Wrap clock mismatch for " + row.at("motion") + "/" + row.at("group"));
    inherited += keep;
  }
  Check(inherited == 1420, "Incorrect overlapping wrap cases");
}

// 复现 deep/case.py 的单位姿态。动作头、分组、偏移、逐点重量和轴向系数
// 全部读取本机 ROM。仅根骨、坐标空间取单位矩阵，风和初始速度取零。
void CheckFrame618(const anydiva::Rom& rom, const fs::path& deep) {
  namespace rig = anydiva::rig;
  namespace solver = anydiva::rig::solver;
  constexpr int kFrame = 618;
  constexpr int kCount = 5;
  const auto motion = OsageMotion::Load(rom, "PV219", 3022);
  OsageMotion::Spaces spaces;
  spaces.fill(rig::Identity());
  OsageMotion::Playback playback;
  motion.Advance(playback, kFrame, spaces);
  const auto& gravity = playback.gravity_override.current;
  Check(gravity.active && motion.Preparations().empty(),
        "Expected a 4B override without a 41 event");

  solver::Chain chain{};
  chain.object = "lukitm535_atam_atama_35__divskn";
  chain.external = "c_level_02_center_01_osg";
  const auto key = rig::OsageProfiles::MotionKey("PV219_GIRL", kFrame);
  std::istringstream input(rig::ReadSettings(rom, key, chain.object));
  solver::Parameters parameters;
  parameters.Parse(input);
  Check(parameters.Number(chain.external + ".node.length") == kCount,
        "Missing or incompatible LUKITM535 SKP member");
  chain.nodes.resize(kCount);
  for (auto& node : chain.nodes)
    node.rest = node.rotation = rig::Identity();
  chain.Prepare(rig::Identity(), parameters);
  chain.group =
      rig::OsageGroups(rom).Bind(chain.object, chain.external, 1).force;
  Check(chain.head && chain.nodes.size() == kCount && chain.group.part == 3 &&
            chain.group.start == 3 && playback.Get(chain.group.part).active,
        "Incorrect LONG_C group or first exponent");
  solver::DispatchChainForce(chain, playback);

  // 该算例中 W=M=1。分别保留轴向、外力和替代重力中的一项，
  // 用求力器实际输出核验各分量，避免在测试中另写一份计算公式。
  std::array<solver::Particle, kCount> particles{};
  std::array<solver::Scratch, kCount> full{}, external{}, axial{}, downward{};
  solver::AccumulateHairForces(chain, rig::Identity(), {}, gravity, particles,
                               full);
  auto isolated = chain;
  isolated.strength = 0;
  auto zero = gravity;
  zero.force = {};
  solver::AccumulateHairForces(isolated, rig::Identity(), {}, zero, particles,
                               external);
  isolated.push = {};
  solver::AccumulateHairForces(isolated, rig::Identity(), {}, gravity,
                               particles, downward);
  isolated.strength = chain.strength;
  solver::AccumulateHairForces(isolated, rig::Identity(), {}, zero, particles,
                               axial);

  const auto rows = ReadTable(deep / "frame618.csv", kCount);
  for (int i = 0; i < kCount; ++i) {
    const auto& row = rows[i];
    auto verify = [&](const std::string& field, float value) {
      Check(value == Number<float>(row.at(field)),
            "frame618 node " + std::to_string(i + 1) + " mismatch in " + field);
    };
    auto vector = [&](const std::string& prefix, rig::Vec v) {
      verify(prefix + "_x", v.x);
      verify(prefix + "_y", v.y);
      verify(prefix + "_z", v.z);
    };
    const auto prefix = chain.external + ".node." + std::to_string(i) + ".";
    const auto& node = chain.nodes[i];
    Check(node.mass == 1 && node.weight == 1 &&
              parameters.data.contains(prefix + "weight"),
          "Unexpected mass in unit-weight reference");
    verify("node", i + 1);
    verify("q_steps", chain.group.start + i);
    verify("W", node.weight);
    verify("I", parameters.Number(prefix + "inertial_cancel", -1));
    verify("axial", chain.settings.Axial(i));
    verify("m", chain.strength);
    verify("axis_x", axial[i].dv.x);
    Check(axial[i].dv.y == 0 && axial[i].dv.z == 0,
          "Non-axial acceleration under identity transform");
    verify("q", chain.gain);
    vector("external", external[i].dv);
    vector("G", downward[i].dv);
    vector("dv", full[i].dv);
  }
}
}  // namespace

// 参数为已解包的 ROM 根目录、physics/transition 与可选的 physics/deep。
int main(int argc, char** argv) try {
  Check(argc == 3 || argc == 4,
        "Usage: osage_controls_test ROM TRANSITION [DEEP]");
  Compare(fs::path(argv[1]) / "script",
          ReadReference(fs::path(argv[2]) / "controls.csv"));
  if (argc == 4) {
    MotionData data;
    data.rom.root = fs::absolute(argv[1]);
    const fs::path deep = argv[3];
    CheckTriggers(data, deep);
    CheckBlend(data.rom, deep / "event3e");
    CheckWrap(data, deep / "event3e");
    CheckFrame618(data.rom, deep);
    std::cout << "893 preparation records, 22 blend samples, 130 same-frame "
                 "writes, 1426 wrap pairs and 5 frame618 nodes checked\n";
  }
  return 0;
} catch (const std::exception& e) {
  std::cerr << "osage_controls_test " << e.what() << '\n';
  return 1;
}
