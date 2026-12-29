// 独立 CPU 采样器。标准输入仅含链标识和实测时钟，标准输出为世界坐标 CSV。
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/model.h"
#include "physics/solver_internal.h"
#include "physics/wind.h"
#include "player/actor_clock.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::rig {
namespace {
// 使用物件与链名做关联。外部索引只用于报表，不以数组下标定位当前求解器的链。
using Selection = std::map<std::pair<std::string, std::string>, int>;

// 保持与参考节点坐标相同的 XYZ 顺序，单位换算留给统计阶段。
void WriteVector(Vec value) {
  std::cout << ',' << value.x << ',' << value.y << ',' << value.z;
}
}  // namespace

struct OsageFixture {
  // 读取已完成的一次真实时钟更新，不修改求解器或再采样。父矩阵用于移除角色整体运动。
  static void Dump(const ActorRig& actor, int slot, const Selection& selection,
                   std::int64_t ns, int record) {
    const auto& sim = *actor.Physics().impl_;
    if (!actor.PoseValid() || !sim.runtime_step) {
      throw std::runtime_error("No runtime pose at " + std::to_string(ns));
    }
    std::size_t matches = 0;
    for (std::size_t i = 0; i < sim.chains.size(); ++i) {
      const auto& chain = sim.chains[i];
      const auto found = selection.find({chain.object, chain.external});
      if (found == selection.end())
        continue;
      ++matches;
      for (std::size_t j = 0; j < chain.nodes.size(); ++j) {
        const auto index = chain.first + j;
        const auto& point = sim.current.particles.at(index);
        const auto& draw = sim.scratch.at(index);
        std::cout << ns << ',' << record << ',' << slot << ',' << found->second
                  << ',' << j + 1 << ',' << draw.hit;
        WriteVector(point.tip);
        WriteVector(point.velocity);
        WriteVector(Pos(solver::Shifted(draw.world, draw.span)));
        for (float x : sim.current.parents.at(i))
          std::cout << ',' << x;
        std::cout << '\n';
      }
    }
    if (matches != selection.size())
      throw std::runtime_error("Unexpected observed chain count");
  }
};
}  // namespace anydiva::rig

namespace {
using namespace anydiva;

// 必须使用采集时的难度，缺档或多个同名谱面时不自动切换。
const Chart& SelectChart(const Song& song, std::string_view difficulty) {
  const Chart* chosen = nullptr;
  for (const auto& chart : song.charts) {
    if (chart.exists && chart.label == difficulty) {
      if (chosen)
        throw std::runtime_error("Ambiguous chart");
      chosen = &chart;
    }
  }
  if (!chosen)
    throw std::runtime_error("Missing chart");
  return *chosen;
}

// 两个观测窗之间仍逐时刻求解。只有 emit 控制输出，不能据此跳过 Sample。
void StepActors(std::deque<ActorRig>& actors, double music_start) {
  std::vector<rig::Selection> selections(actors.size());
  int count;
  if (!(std::cin >> count) || count <= 0)
    throw std::runtime_error("No chain selection");
  for (int i = 0; i < count; ++i) {
    int slot, label;
    std::string object, name;
    if (!(std::cin >> slot >> object >> name >> label) ||
        !selections.at(slot).emplace(std::pair{object, name}, label).second) {
      throw std::runtime_error("Invalid or duplicate chain");
    }
  }
  std::cout
      << std::setprecision(std::numeric_limits<float>::max_digits10)
      << "ns,record,actor,idx,node,hit,p_x,p_y,p_z,v_x,v_y,v_z,d_x,d_y,d_z,"
         "m0,m1,m2,m3,m4,m5,m6,m7,m8,m9,m10,m11,m12,m13,m14,m15\n";
  player::ActorClock clock;
  double sampled = -999.;
  std::int64_t last = -1;
  while ((std::cin >> std::ws).peek() != std::char_traits<char>::eof()) {
    int record;
    std::int64_t ns;
    float ratio;
    bool emit;
    if (!(std::cin >> record >> ns >> ratio >> emit) || ns <= last ||
        !std::isfinite(ratio) || ratio <= 0.f) {
      throw std::runtime_error("Invalid clock sequence");
    }
    last = ns;
    // 已记录的倍率属于一次真实更新。即使跨度很大，也不能拆成多个假想时刻。
    // 原版时钟和可选估算分支都显式提供每个步长，不能再由播放器修改。
    clock.BeginMeasured(double(ns) / 1e9 - music_start, ratio);
    const float step = clock.AdvancePose(sampled, [](double, float) {
      throw std::runtime_error("Measured frame was split");
    });
    if (step != ratio)
      throw std::runtime_error("Measured ratio changed");
    sampled = clock.Time();
    for (std::size_t i = 0; i < actors.size(); ++i) {
      actors[i].Sample(sampled, step);
      if (emit)
        rig::OsageFixture::Dump(actors[i], static_cast<int>(i), selections[i],
                                ns, record);
    }
  }
  if (last < 0 || std::cin.bad() || !std::cout.flush())
    throw std::runtime_error("Incomplete replay");
}
}  // namespace

// 只装配原始 ROM 演员和风场，无需创建窗口或 GPU 设备。
int main(int argc, char** argv) {
  try {
    if (argc < 5)
      throw std::runtime_error("Usage: probe ROM PV DIFFICULTY OUTFIT...");
    std::ios_base::sync_with_stdio(false);
    std::cin.tie(nullptr);
    const auto rom = Rom::Open(argv[1]);
    const auto* source = rom.Find(std::stoi(argv[2]));
    if (!source)
      throw std::runtime_error("Missing song");
    const auto& chart = SelectChart(*source, argv[3]);
    const auto timeline = ChartTimeline::Load(chart.path);
    const auto song = source->ForChart(chart);
    const rig::WindTrack wind(rom, song, timeline);
    StageScene scene;
    ModelLoader loader(rom, scene);
    std::deque<ActorRig> actors;
    for (int i = 4; i < argc; ++i) {
      std::vector<Part> unused_meshes;
      actors.emplace_back(i - 4, argv[i], loader, unused_meshes, rom, song,
                          timeline, wind);
    }
    StepActors(actors, timeline.music_start);
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
