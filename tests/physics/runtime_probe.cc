#include <array>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/model.h"
#include "physics/solver_internal.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::rig {
namespace {
// 写世界坐标的三个分量。输出时保留单精度有效位，缩放和误差计算由离线脚本负责。
void WriteVec(std::ostream& out, Vec v) {
  out << ',' << v.x << ',' << v.y << ',' << v.z;
}
}  // namespace

struct OsageFixture {
  // 固定步可能一次补多步，仅末步的积分初值和结果可见。不能取显示插值后的蒙皮点。
  static void Dump(const Physics& physics, int record, std::ostream& out) {
    const auto& sim = *physics.impl_;
    const auto& state = sim.current;
    if (state.last_visible < 0) {
      throw std::runtime_error("Missing visible physics step");
    }
    constexpr std::array<std::string_view, 2> kNames{"c_tail_l_osg",
                                                     "c_tail_r_osg"};
    for (std::size_t side = 0; side < kNames.size(); ++side) {
      bool found = false;
      for (std::size_t index = 0; index < sim.chains.size(); ++index) {
        const auto& chain = sim.chains[index];
        if (!chain.head || chain.external != kNames[side]) {
          continue;
        }
        if (found || chain.recorded || chain.nodes.size() != 20) {
          throw std::runtime_error("Expected one live 20-node tail per side");
        }
        found = true;
        const Vec anchor =
            TransformPoint(state.parents.at(index), Pos(chain.frame));
        for (std::size_t i = 0; i < chain.nodes.size(); ++i) {
          const auto slot = chain.first + i;
          const auto& s = sim.scratch.at(slot);
          const auto& p = state.particles.at(slot);
          out << record << ',' << state.last_visible << ',' << state.snapshot
              << ',' << "LR"[side] << ',' << i + 1;
          WriteVec(out, anchor);
          WriteVec(out, s.input_tip);
          WriteVec(out, s.input_velocity);
          WriteVec(out, s.dv);
          WriteVec(out, p.tip);
          WriteVec(out, p.velocity);
          out << '\n';
        }
      }
      if (!found) {
        throw std::runtime_error("Missing live chain " +
                                 std::string(kNames[side]));
      }
    }
  }
};
}  // namespace anydiva::rig

namespace {
using namespace anydiva;

// 按抓取时的难度读取原始 ROM，避免默认难度改变动作入口。
Song SelectSong(const Rom& rom, int pv, std::string_view difficulty,
                ChartTimeline& timeline) {
  if (const auto* song = rom.Find(pv)) {
    for (const auto& chart : song->charts) {
      if (chart.exists && chart.label == difficulty) {
        timeline = ChartTimeline::Load(chart.path);
        return song->ForChart(chart);
      }
    }
  }
  throw std::runtime_error("Missing requested PV chart");
}

// 探针只接受记录编号、DSC 秒数和计时倍率 M。参考姿态、碰撞体与快照键不传入解算器。
void Replay(ActorRig& actor, double music_start, std::istream& schedule,
            std::ostream& out) {
  out << std::setprecision(std::numeric_limits<float>::max_digits10)
      << "record,tick,snapshot,side,node,anchor_x,anchor_y,anchor_z,p0_x,p0_y,p0_z,"
         "v0_x,v0_y,v0_z,dv_x,dv_y,dv_z,final_p_x,final_p_y,final_p_z,final_v_x,final_v_y,final_v_z\n";
  double last = -1;
  int previous = -1;
  while ((schedule >> std::ws).peek() != std::char_traits<char>::eof()) {
    int record;
    double seconds;
    float ratio;
    if (!(schedule >> record >> seconds >> ratio) || record <= previous ||
        !std::isfinite(seconds) || seconds <= last || !std::isfinite(ratio) ||
        ratio < 0) {
      throw std::runtime_error("Invalid time schedule after record " +
                               std::to_string(previous));
    }
    if (actor.Sample(seconds - music_start, ratio) ||
        (ratio > 0.f && actor.PoseValid())) {
      rig::OsageFixture::Dump(actor.Physics(), record, out);
    } else {
      // 部分 DSC 段隐藏演员，原版仍在后台积分。用单行缺样标记，绝不复用上帧。
      out << record << ",-1,0,-,0,,,,,,,,,,,,,,,,,,\n";
    }
    previous = record;
    last = seconds;
  }
  if (previous < 0 || schedule.bad() || !out.flush()) {
    throw std::runtime_error("Empty schedule or file I/O failure");
  }
}
}  // namespace

// 独立离线工具，配合 runtime_compare.py 使用。可单独输入纯文本时钟序列排查任意双马尾动作。
int main(int argc, char** argv) try {
  if ((argc != 7 && argc != 8) ||
      (argc == 8 && std::string_view(argv[7]) != "--raw-osage")) {
    throw std::runtime_error(
        "Usage: runtime_probe ROM PV CHART OUTFIT schedule.txt output.csv [--raw-osage]");
  }
  std::ifstream schedule(argv[5]);
  std::ofstream out(argv[6]);
  if (!schedule || !out) {
    throw std::runtime_error("Cannot open schedule or output");
  }
  const auto rom = Rom::Open(argv[1]);
  ChartTimeline timeline;
  const auto song = SelectSong(rom, std::stoi(argv[2]), argv[3], timeline);
  const rig::WindTrack wind(rom, song, timeline);
  StageScene scene;
  ModelLoader loader(rom, scene);
  std::vector<Part> parts;
  ActorRig actor(0, argv[4], loader, parts, rom, song, timeline, wind);
  actor.SetRawOsage(argc == 8);
  Replay(actor, timeline.music_start, schedule, out);
  return 0;
} catch (const std::exception& e) {
  std::cerr << "Runtime probe failed: " << e.what() << '\n';
  return 1;
}
