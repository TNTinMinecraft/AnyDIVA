// 用播放器的 ActorRig 在固定步复核原始发束的接触、折角和速度。无窗口，无音频设备。
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "debug/rig_debug.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using namespace anydiva::rig;
namespace fs = std::filesystem;

// 默认组覆盖近镜、切换、快速移动及多人演出。每首只用默认造型的第一个槽位。
constexpr int kSampleIds[]{219, 625, 266, 269, 208, 268, 604,
                           739, 619, 41,  45,  832, 214};
constexpr int kRecoveryTicks = 13;

// 角度只比较方向，不让骨架缩放改变折角的统计口径。
float Degrees(Vec a, Vec b) {
  return std::acos(std::clamp(Dot(Unit(a), Unit(b)), -1.f, 1.f)) *
         57.295779513f;
}

// 计数以节点为单位，位移和穿入用米，输出时统一转为毫米。
struct Stats {
  int steps{}, remaps{}, links{}, body1{}, body10{}, stage1{}, bends{}, turns{},
      near_cut{}, large_steps{};
  float body{}, stage{}, speed{}, tip{};

  void Add(const Stats& step) {
    ++steps;
    remaps += step.remaps;
    links += step.links;
    body1 += step.body1;
    body10 += step.body10;
    stage1 += step.stage1;
    bends += step.bends;
    turns += step.turns;
    near_cut += step.near_cut;
    large_steps += step.large_steps;
    body = std::max(body, step.body);
    stage = std::max(stage, step.stage);
    speed = std::max(speed, step.speed);
    tip = std::max(tip, step.tip);
  }
};

// 三张表共享同一批采样。异常表保留原始链名和节点序号，以便在调试界面中复查。
struct Csv {
  std::ofstream summary, steps, issues;

  explicit Csv(const fs::path& folder)
      : summary(folder / "summary.csv"),
        steps(folder / "steps.csv"),
        issues(folder / "issues.csv") {
    for (auto* file : {&summary, &steps, &issues}) {
      file->exceptions(std::ios::failbit | std::ios::badbit);
      *file << std::setprecision(9);
    }
    summary << "pv,outfit,steps,remaps";
    steps << "pv,tick60,seconds,remapped";
    for (auto* file : {&summary, &steps})
      *file
          << ",links,body_gt1,body_gt10,stage_gt1,bend_gt100,turn_gt90,post_body_gt1,tip_gt100,"
             "body_mm,stage_mm,speed_mm_per_step,tip_mm\n";
    issues
        << "pv,tick60,seconds,strand,node,count,body_idx,body_mm,stage_type,stage_mm,bend_deg,"
           "turn_deg,speed_mm_per_step,tip_mm,post_remap\n";
  }

  // 保留每步和总表相同的列顺序，峰值逐列独立取最大，不能视为同一节点。
  static void Metrics(std::ostream& out, const Stats& s) {
    out << ',' << s.links << ',' << s.body1 << ',' << s.body10 << ','
        << s.stage1 << ',' << s.bends << ',' << s.turns << ',' << s.near_cut
        << ',' << s.large_steps << ',' << s.body * 1000 << ',' << s.stage * 1000
        << ',' << s.speed * 1000 << ',' << s.tip * 1000 << '\n';
  }
};

// 发梢用头部局部坐标比较，跳过隐藏间隔和回放模式切换，避免把不同链的两端相减。
struct History {
  struct Tip {
    std::string_view name;
    Vec local;
  };

  std::vector<Tip> tips;
  int tick{-2}, remap{-kRecoveryTicks - 1};

  Stats Measure(int pv, const HairReport& frame, const Mat& local, Csv& csv) {
    Stats stats;
    stats.remaps = frame.remapped;
    if (frame.remapped)
      remap = frame.tick;
    const bool recent = frame.tick - remap <= kRecoveryTicks;
    const bool consecutive =
        frame.tick == tick + 1 && tips.size() == frame.links.size();
    tips.resize(frame.links.size());
    for (std::size_t i = 0; i < frame.links.size(); ++i) {
      const auto& n = frame.links[i];
      const float bend = n.index ? Degrees(frame.links[i - 1].axis, n.axis) : 0;
      const float turn = Degrees(n.previous, n.axis);
      float jump = 0;
      if (n.index + 1 == n.count) {
        const Vec end = TransformPoint(local, n.end);
        if (consecutive && tips[i].name == n.strand)
          jump = Length(end - tips[i].local);
        tips[i] = {n.strand, end};
      }
      if (!std::isfinite(bend + turn + n.body + n.stage + n.speed + jump))
        throw std::runtime_error("Non-finite hair measurement");
      ++stats.links;
      stats.body1 += n.body > .001f;
      stats.body10 += n.body > .010f;
      stats.stage1 += n.stage > .001f;
      stats.bends += bend > 100;
      stats.turns += turn > 90;
      stats.near_cut += recent && n.body > .001f;
      stats.body = std::max(stats.body, n.body);
      stats.stage = std::max(stats.stage, n.stage);
      stats.speed = std::max(stats.speed, n.speed);
      stats.tip = std::max(stats.tip, jump);
      if (n.body > .001f || n.stage > .001f || bend > 100 || turn > 90 ||
          jump > .1f)
        csv.issues << pv << ',' << frame.tick << ',' << frame.tick / 60. << ','
                   << std::quoted(n.strand, '"', '"') << ',' << n.index << ','
                   << n.count << ',' << n.body_index << ',' << n.body * 1000
                   << ',' << n.stage_type << ',' << n.stage * 1000 << ','
                   << bend << ',' << turn << ',' << n.speed * 1000 << ','
                   << jump * 1000 << ',' << recent << '\n';
    }
    tick = frame.tick;
    stats.large_steps = stats.tip > .1f;
    return stats;
  }
};

// 网格只在装备绑定时需要。时间轴与风场在整首采样结束前保持有效。
ActorRig Load(const Rom& rom, const Song& song, const ChartTimeline& tl,
              const WindTrack& wind, const std::string& outfit) {
  StageScene scene;
  ModelLoader loader(rom, scene);
  std::vector<Part> parts;
  return ActorRig(0, outfit, loader, parts, rom, song, tl, wind);
}

// 按播放器的默认谱面读取，演员隐藏时跳过。异常阈值仅作定位，未假设所有动作都应平滑。
void Run(const Rom& rom, const Wardrobe& wardrobe, int pv, Csv& csv) {
  const auto* source = rom.Find(pv);
  if (!source || !source->Choose())
    throw std::runtime_error("Missing chart for PV " + std::to_string(pv));
  const auto& chart = *source->Choose();
  const auto song = source->ForChart(chart);
  const auto timeline = ChartTimeline::Load(chart.path);
  if (!std::isfinite(timeline.end_time) || timeline.end_time <= 0 ||
      timeline.end_time > 3600)
    throw std::runtime_error("Invalid chart duration");
  const auto outfit = ResolveCast(song, wardrobe, "").at(0);
  WindTrack wind(rom, song, timeline);
  auto actor = Load(rom, song, timeline, wind, outfit);
  Stats total;
  History history;
  HairReport report;
  const int last = int(std::ceil(timeline.end_time * 60.));
  for (int k = 0; k <= last; ++k) {
    if (!actor.Sample(k / 60.))
      continue;
    actor.Physics().InspectHair(report);
    if (report.tick != k)
      throw std::runtime_error("Unexpected physics tick");
    const auto& pose = actor.Pose();
    const auto local = Inverse(Mul(pose.model, pose.joints.at("j_kao_wj")));
    const auto stats = history.Measure(pv, report, local, csv);
    total.Add(stats);
    csv.steps << pv << ',' << k << ',' << k / 60. << ',' << report.remapped;
    Csv::Metrics(csv.steps, stats);
  }
  if (!total.links)
    throw std::runtime_error("No live OSG hair in PV " + std::to_string(pv));
  csv.summary << pv << ',' << std::quoted(outfit, '"', '"') << ','
              << total.steps << ',' << total.remaps;
  Csv::Metrics(csv.summary, total);
  std::cout << "PV" << pv << " steps=" << total.steps
            << " links=" << total.links << " body_gt1=" << total.body1
            << " bend_gt100=" << total.bends << '\n';
}
}  // namespace

// 传入 ROM 根目录、输出目录及可选的一组十进制 PV 编号。未指定编号时运行默认组。
int main(int argc, char** argv) try {
  if (argc < 3)
    throw std::runtime_error("hair_contacts ROM output [pv ...]");
  std::vector<int> ids;
  if (argc == 3)
    ids.assign(std::begin(kSampleIds), std::end(kSampleIds));
  for (int i = 3; i < argc; ++i) {
    const std::string_view token(argv[i]);
    int value{};
    const auto [end, error] =
        std::from_chars(token.data(), token.data() + token.size(), value);
    if (error != std::errc{} || end != token.data() + token.size() || value < 1)
      throw std::runtime_error("Invalid PV number");
    ids.push_back(value);
  }
  const auto rom = Rom::Open(argv[1]);
  const auto outfits = LoadWardrobe({}, rom.root);
  fs::create_directories(argv[2]);
  Csv csv(argv[2]);
  for (int id : ids)
    Run(rom, outfits, id, csv);
  csv.summary.close();
  csv.steps.close();
  csv.issues.close();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
