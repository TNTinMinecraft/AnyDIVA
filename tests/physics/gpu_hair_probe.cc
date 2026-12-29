// 只装载指定演员和动作，按录制时间导出 CPU 关节原点。无需图形后端、音频或游戏进程。
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
namespace fs = std::filesystem;

struct Sample {
  int frame;
  double seconds;
  std::size_t batch;
};

/// 参数用十进制整数，拒绝部分解析、负槽位和无效的 PV 编号。
int Number(std::string_view token, int minimum, int maximum) {
  int result{};
  auto [end, error] =
      std::from_chars(token.data(), token.data() + token.size(), result);
  if (error != std::errc{} || end != token.data() + token.size() ||
      result < minimum || result > maximum)
    throw std::runtime_error("Invalid song or slot");
  return result;
}

/// 一个录帧允许多个网格。按歌曲时间推进同一位演员，避免为每个网格重放整段物理。
std::vector<Sample> ReadPlan(const fs::path& path) {
  std::ifstream input(path);
  std::vector<Sample> samples;
  std::map<int, double> times;
  std::set<std::pair<int, std::size_t>> visited;
  for (Sample s{}; input >> s.frame;) {
    if (!(input >> s.seconds >> s.batch) || s.frame < 1 ||
        !std::isfinite(s.seconds) || s.seconds < 0 || s.seconds > 86400 ||
        times.emplace(s.frame, s.seconds).first->second != s.seconds ||
        !visited.emplace(s.frame, s.batch).second)
      throw std::runtime_error("Invalid sample plan");
    samples.push_back(s);
  }
  if (!input.eof() || samples.empty())
    throw std::runtime_error("Missing or incomplete sample plan");
  std::sort(samples.begin(), samples.end(),
            [](const Sample& a, const Sample& b) {
              return std::tie(a.seconds, a.frame, a.batch) <
                     std::tie(b.seconds, b.frame, b.batch);
            });
  return samples;
}

/// 使用播放器同一套主骨、辅助骨、挂点回退次序。模型空间蒙皮矩阵只乘一次角色世界矩阵。
rig::Mat WorldSkin(const ActorRig& actor, const ModelBone& bone) {
  const auto& pose = actor.Pose();
  if (bone.id >= 0) {
    const auto& joint = pose.joints.at(actor.BoneKey(bone.id));
    return rig::Mul(pose.model, rig::Mul(joint, bone.inverse_bind));
  }
  auto it = pose.skin.find(bone.key);
  const auto& local = it != pose.skin.end()
                          ? it->second
                          : pose.skin.at(actor.BoneKey(bone.anchor));
  return rig::Mul(pose.model, local);
}

/// 原版 VS 常量是蒙皮变换。对照程序需要同一绑定点，因此同时传出绑定与世界位置，单位米。
void WriteJoints(std::ostream& out, const ActorRig& actor, const Part& part,
                 const Sample& s) {
  if (part.bones.empty() || part.bones.size() > 256)
    throw std::runtime_error("Invalid D3D11 palette size");
  for (std::size_t slot = 0; slot < part.bones.size(); ++slot) {
    const auto& bone = part.bones[slot];
    if (bone.key.find_first_of(",\"\r\n") != std::string::npos)
      throw std::runtime_error("Invalid skeletal identifier");
    const auto bind = rig::Pos(rig::Inverse(bone.inverse_bind));
    const auto joint = rig::TransformPoint(WorldSkin(actor, bone), bind);
    out << s.frame << ',' << s.seconds << ',' << s.batch << ',' << slot << ','
        << bone.key << ',' << bind.x << ',' << bind.y << ',' << bind.z << ','
        << joint.x << ',' << joint.y << ',' << joint.z << '\n';
  }
}

/// 读取与 --frame-times 相同的递增秒数序列。必须包含采样点，不能用邻帧替代。
std::vector<double> ReadFrameTimes(const fs::path& file) {
  if (file.empty())
    return {};
  std::ifstream input(file);
  std::vector<double> times;
  double seconds;
  for (;;) {
    if (!(input >> seconds) || !std::isfinite(seconds) || seconds < 0. ||
        seconds > 86400. || (!times.empty() && seconds <= times.back()))
      throw std::runtime_error("Invalid frame time");
    times.push_back(seconds);
    input >> std::ws;
    if (input.eof())
      return times;
    if (input.get() != ',')
      throw std::runtime_error("Expected comma between frame times");
  }
}

/// 资源、时间轴、风场均由本次核验持有。隐藏帧直接报错，不能沿用上一帧的有效姿态。
void Evaluate(const fs::path& root, int pv, int slot, const fs::path& plan,
              const fs::path& output, const std::string& cast, bool raw_osage,
              int runtime_hz, const fs::path& clock) {
  const auto samples = ReadPlan(plan);
  const auto times = ReadFrameTimes(clock);
  std::size_t next = 0;
  const auto rom = Rom::Open(root);
  const auto* entry = rom.Find(pv);
  if (!entry || !entry->Choose())
    throw std::runtime_error("ROM song or default chart not found");
  const auto song = entry->ForChart(*entry->Choose());
  const auto timeline = ChartTimeline::Load(entry->Choose()->path);
  const auto outfit =
      ResolveCast(song, LoadWardrobe({}, rom.root), cast).at(slot);
  const rig::WindTrack wind(rom, song, timeline);
  StageScene scene;
  ModelLoader loader(rom, scene);
  std::vector<Part> parts;
  ActorRig actor(slot, outfit, loader, parts, rom, song, timeline, wind);
  actor.SetRawOsage(raw_osage);
  std::ofstream out(output);
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out << std::setprecision(12)
      << "fid,time,batch,slot,name,bx,by,bz,cx,cy,cz\n";
  int previous = -1;
  double last = -1.;
  for (const auto& s : samples) {
    if (s.frame != previous) {
      // 等间隔整步加末尾余量，仅作更新频率敏感性检查。稀疏的 GPU 抓帧
      // 不含中间每步的 M，不能把两次抓帧的总时间当作一次实际更新。
      float ratio = 0.f;
      if (!times.empty()) {
        // 第一拍按定位处理。每一个后续呈现只积分一次，保留跨帧的长步长。
        while (next < times.size() && times[next] < s.seconds - 1.e-8) {
          const double time = times[next++];
          actor.Sample(time, last < 0. ? 0.f : float((time - last) * 60.));
          last = time;
        }
        if (next == times.size() || std::abs(times[next++] - s.seconds) > 1.e-8)
          throw std::runtime_error("Missing joint sample time in frame clock");
        ratio = last < 0. ? 0.f : float((s.seconds - last) * 60.);
      } else if (runtime_hz) {
        if (last < 0.) {
          actor.Sample(0., 1.f);
          last = 0.;
        }
        const double elapsed = (s.seconds - last) * runtime_hz;
        const int full =
            std::max(0, int(std::ceil(elapsed - 1.e-7 * runtime_hz)) - 1);
        for (int i = 1; i <= full; ++i)
          actor.Sample(last + i / double(runtime_hz), 60.f / runtime_hz);
        ratio = float((elapsed - full) * 60 / runtime_hz);
      }
      if (!actor.Sample(s.seconds, ratio))
        throw std::runtime_error("Actor hidden at frame " +
                                 std::to_string(s.frame));
      last = s.seconds;
    }
    WriteJoints(out, actor, parts.at(s.batch), s);
    previous = s.frame;
  }
  out.close();
  std::cout << "PV " << pv << " outfit " << outfit << " batches "
            << samples.size() << '\n';
}
}  // namespace

/// 由 gpu_hair.py 传入已校验的纯数字采样计划和临时目录，完成后仅保留误差报告。
int main(int argc, char** argv) try {
  int runtime_hz = 0;
  fs::path clock;
  if (argc > 2 && std::string_view(argv[argc - 2]) == "--frame-times-file") {
    clock = argv[argc - 1];
    argc -= 2;
  } else if (argc > 2 && std::string_view(argv[argc - 2]) == "--runtime-hz") {
    runtime_hz = Number(argv[argc - 1], 5, 360);
    argc -= 2;
  }
  const bool raw_osage =
      argc > 1 && std::string_view(argv[argc - 1]) == "--raw-osage";
  if (raw_osage)
    --argc;
  if (argc != 6 && argc != 7)
    throw std::runtime_error(
        "Usage: gpu_hair_probe ROM SONG SLOT PLAN OUTPUT [CAST] [--raw-osage] [--runtime-hz N | --frame-times-file CSV]");
  Evaluate(argv[1], Number(argv[2], 1, 9999), Number(argv[3], 0, 5), argv[4],
           argv[5], argc == 7 ? argv[6] : "", raw_osage, runtime_hz, clock);
  return 0;
} catch (const std::exception& e) {
  std::cerr << "GPU hair check failed: " << e.what() << '\n';
  return 1;
}
