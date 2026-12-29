// 使用与播放器相同的 ActorRig，对一条演出位置的全曲运动做帧率和定位复核。
// 只读 ROM，无窗口、音频设备或额外中间格式。用法见 main。
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>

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

struct Endpoint {
  Vec root, tip;
};

struct Snapshot {
  int key{};  // 音频起点后的第几个 1/120 秒
  Mat head = Identity();
  std::vector<Endpoint> ends;
  int contacts{}, recorded{}, profile{-1};
  bool held{};
};

struct Distance {
  float root{}, tip{}, world{};
};

// 只在装载时需要网格。与正式版使用同一套装备绑定、历史采样、衣料驱动和物理输入。
ActorRig LoadRig(const Rom& rom, const Song& song, const ChartTimeline& tl,
                 int slot, const WindTrack& wind, const std::string& outfit) {
  StageScene scene;
  ModelLoader loader(rom, scene);
  std::vector<Part> parts;
  return ActorRig(slot, outfit, loader, parts, rom, song, tl, wind);
}

// 隐藏的演员没有可比较的关节。只保留值类型，避免缓存中残留报告里的借用字符串。
std::optional<Snapshot> Capture(ActorRig& actor, int key,
                                PhysicsReport& report) {
  if (!actor.Sample(key / 120.))
    return std::nullopt;
  const auto& pose = actor.Pose();
  actor.Physics().Inspect(pose, report);
  Snapshot frame;
  frame.key = key;
  frame.head = Mul(pose.model, pose.joints.at("j_kao_wj"));
  frame.profile = report.skin_frame;
  frame.held = !pose.layers.empty() && pose.layers.front().held;
  const auto local = Inverse(frame.head);
  for (const auto& strand : report.strands) {
    if (!strand.hair || strand.count < 1)
      continue;
    const auto& root = report.links.at(strand.start);
    const auto& tip = report.links.at(strand.start + strand.count - 1);
    frame.ends.push_back(
        {TransformPoint(local, root.a), TransformPoint(local, tip.b)});
    frame.recorded += strand.recorded;
    frame.contacts += strand.contacts;
  }
  if (frame.ends.empty())
    throw std::runtime_error("No OSG hair on selected costume");
  return frame;
}

// 按同一装备的固定链序比较每一根发束。局部差值排除整个人的转身，世界差值保留舞台位移。
Distance Compare(const Snapshot& a, const Snapshot& b) {
  if (a.ends.size() != b.ends.size())
    throw std::runtime_error("Strand topology changed");
  Distance result;
  for (std::size_t i = 0; i < a.ends.size(); ++i) {
    const auto& p = a.ends[i];
    const auto& q = b.ends[i];
    const float root = 1000 * Length(p.root - q.root),
                tip = 1000 * Length(p.tip - q.tip);
    const float world = 1000 * Length(TransformPoint(a.head, p.tip) -
                                      TransformPoint(b.head, q.tip));
    if (!std::isfinite(root + tip + world))
      throw std::runtime_error("Non-finite strand");
    result.root = std::max(result.root, root);
    result.tip = std::max(result.tip, tip);
    result.world = std::max(result.world, world);
  }
  return result;
}

// 只把真实事件标到对应的第一个显示时刻，切镜本身不影响求解器。
std::map<int, std::string> Cues(const ChartTimeline& tl, int slot) {
  std::map<int, std::string> result;
  auto add = [&](double time, std::string_view name) {
    auto& line = result[std::max(0, int(std::ceil(time * 120. - 1.e-6)))];
    if (!line.empty())
      line += '+';
    line += name;
  };
  for (auto& cue : tl.fields)
    add(cue.time, "field");
  for (auto& cue : tl.cameras)
    add(cue.time, "camera");
  for (auto& cue : tl.edit_cameras)
    add(cue.time, "editcam");
  for (auto& cue : tl.motions)
    if (cue.performer == slot)
      add(cue.time, "motion");
  for (auto& cue : tl.placements)
    if (cue.performer == slot)
      add(cue.time, cue.visible ? "place" : "hide");
  for (auto& cue : tl.osage_steps)
    if (cue.slot == slot)
      add(cue.time, "step");
  return result;
}

struct Totals {
  std::size_t visible{}, common{}, recorded{}, checks{}, failures{}, held{},
      compared_ends{};
  float max_local{}, max_world{};

  // 本项只比较同一时刻的复现性。不同帧的位移不能直接当成错误，尤其是原录 OPD 的硬切。
  void Measure(const Snapshot& reference, const Snapshot& sample,
               bool common_time) {
    const auto d = Compare(reference, sample);
    if (common_time) {
      ++common;
      compared_ends += sample.ends.size();
    } else
      ++checks;
    const float local = std::max(d.root, d.tip);
    max_local = std::max(max_local, local);
    max_world = std::max(max_world, d.world);
    if (local > .01f || d.world > .05f || reference.held != sample.held ||
        reference.recorded != sample.recorded ||
        reference.profile != sample.profile)
      ++failures;
  }
};

// 顺序采样、暂停、反向回跳及冷启动共享同一批基准。按绝对时间定位，不依赖渲染帧长。
void CheckSeeks(ActorRig& actor, const std::vector<Snapshot>& kept,
                Totals& totals, PhysicsReport& report) {
  if (kept.empty())
    throw std::runtime_error("No samples for seek checks");
  auto check = [&](const Snapshot& saved) {
    auto current = Capture(actor, saved.key, report);
    if (!current)
      throw std::runtime_error("Unexpectedly hidden on seek");
    totals.Measure(saved, *current, false);
  };
  actor.ResetPhysics();
  for (const auto& frame : kept) {
    check(frame);
    check(frame);
  }
  for (std::size_t skip = 0; skip < kept.size(); skip += 41)
    check(kept[kept.size() - 1 - skip]);
  actor.ResetPhysics();
  check(kept.back());
}

// 先用 60 Hz 顺播存下各端点，再清空物理状态按 120 Hz 逐帧复核。原始表、曲目及角色都不变。
Totals Sweep(ActorRig& actor, const ChartTimeline& tl, int slot,
             const fs::path& output) {
  if (!std::isfinite(tl.end_time) || tl.end_time <= 0 || tl.end_time > 3600)
    throw std::runtime_error("Unexpected duration");
  const int last = int(std::ceil(tl.end_time * 120));
  const auto markers = Cues(tl, slot);
  std::vector<std::optional<Snapshot>> even;
  PhysicsReport report;
  for (int k = 0; k <= last; k += 2)
    even.push_back(Capture(actor, k, report));
  actor.ResetPhysics();

  std::ofstream log(output);
  log.exceptions(std::ios::failbit | std::ios::badbit);
  log << std::setprecision(10)
      << "tick120,seconds,event,tick60,held,profile,opd,contacts,head_mm,turn_deg,root_mm,tip_mm,world_mm\n";
  std::vector<Snapshot> kept;
  std::optional<Snapshot> previous;
  Totals totals;
  for (int k = 0; k <= last; ++k) {
    auto next = Capture(actor, k, report);
    if (!(k % 2)) {
      const auto& baseline = even[k / 2];
      if (bool(baseline) != bool(next))
        throw std::runtime_error("Frame-rate visibility mismatch");
      if (next)
        totals.Measure(*baseline, *next, true);
      even[k / 2].reset();
    }
    if (!next)
      continue;
    const auto& current = *next;
    ++totals.visible;
    totals.held += current.held;
    totals.recorded += (current.recorded > 0);
    const auto& old = previous ? *previous : current;
    const auto delta = Compare(old, current);
    const float degrees =
        std::acos(std::clamp((RotationTrace(old.head, current.head) - 1) * .5f,
                             -1.f, 1.f)) *
        57.29578f;
    log << k << ',' << k / 120. << ',';
    if (auto m = markers.find(k); m != markers.end())
      log << m->second;
    if (previous && k != previous->key + 1)
      log << "+resume";
    log << ',' << report.tick << ',' << current.held << ',' << current.profile
        << ',' << current.recorded << ',' << current.contacts << ','
        << Length(Pos(current.head) - Pos(old.head)) * 1000 << ',' << degrees
        << ',' << delta.root << ',' << delta.tip << ',' << delta.world << '\n';
    // 覆盖切点前 3 步和后 4 步、较大的位移及常规步。抽查周期和时间轴的整秒互质。
    auto at = markers.lower_bound(k - 8);
    if ((at != markers.end() && at->first <= k + 6) || k % 29 == 0 ||
        delta.tip > 150 || k == last)
      kept.push_back(current);
    previous = std::move(next);
  }
  log.close();
  CheckSeeks(actor, kept, totals, report);
  return totals;
}

// 不接受带路径的造型或任意文件名。所有输出名由已验证的数字构成。
int Number(std::string_view token, int max_value) {
  int n = -1;
  auto [p, err] = std::from_chars(token.data(), token.data() + token.size(), n);
  if (err != std::errc{} || p != token.data() + token.size() || n < 0 ||
      n > max_value)
    throw std::invalid_argument("Expected a decimal PV number or slot");
  return n;
}

// 曲目编号和零起算槽位由命令行指定，未指定时跟随默认谱面与原始阵容。
bool Run(const Rom& rom, const Wardrobe& wardrobe, const fs::path& dir,
         std::string_view input, std::ofstream& result) {
  const auto separator = input.find('/');
  const int id = Number(input.substr(0, separator), 999999);
  const int slot =
      separator == input.npos ? 0 : Number(input.substr(separator + 1), 5);
  auto src = rom.Find(id);
  if (!src || !src->Choose())
    throw std::runtime_error("No chart for selected PV");
  const auto& chart = *src->Choose();
  auto song = src->ForChart(chart);
  auto timeline = ChartTimeline::Load(chart.path);
  const auto outfit = ResolveCast(song, wardrobe, "").at(slot);
  const WindTrack wind(rom, song, timeline);
  auto actor = LoadRig(rom, song, timeline, slot, wind, outfit);
  const auto name = std::to_string(id) + "-" + std::to_string(slot);
  const auto t = Sweep(actor, timeline, slot, dir / (name + ".csv"));
  result << id << ',' << slot << ',' << outfit << ',' << chart.label << ','
         << t.visible << ',' << t.common << ',' << t.compared_ends << ','
         << t.recorded << ',' << t.held << ',' << t.checks << ',' << t.failures
         << ',' << t.max_local << ',' << t.max_world << std::endl;
  std::cout << name << " " << outfit << " common=" << t.common
            << " seeks=" << t.checks << " failures=" << t.failures << std::endl;
  return t.failures == 0 && t.common > 0;
}
}  // namespace

// 检查任一槽失败时仍保留其他槽的报告，并以非零退出码通知调用者。
int main(int argc, char** argv) try {
  if (argc < 4)
    throw std::invalid_argument("hair_sweep ROM OUTPUT PV[/SLOT] ...");
  auto rom = anydiva::Rom::Open(argv[1]);
  auto outfits = anydiva::LoadWardrobe({}, rom.root);
  const std::filesystem::path dir = argv[2];
  std::filesystem::create_directories(dir);
  std::ofstream result(dir / "summary.csv");
  result.exceptions(std::ios::failbit | std::ios::badbit);
  result
      << "pv,slot,outfit,chart,samples120,common,compared_ends,opd_samples,held,seek_checks,failures,max_"
         "local_mm,max_world_mm\n";
  bool ok = true;
  for (int i = 3; i < argc; ++i) {
    try {
      if (!Run(rom, outfits, dir, argv[i], result))
        ok = false;
    } catch (const std::exception& e) {
      std::cerr << argv[i] << ": " << e.what() << '\n';
      ok = false;
    }
  }
  result.close();
  return ok ? 0 : 1;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 2;
}
