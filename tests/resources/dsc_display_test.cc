#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "actors/assets.h"
#include "app/load_cancel.h"
#include "pipeline/stage_bounds.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/alpha_order.h"
#include "scene/capture_sizes.h"
#include "scene/render_params.h"

namespace {
using namespace anydiva;

void Require(bool ok, const char* why) {
  if (!ok)
    throw std::runtime_error(why);
}

bool Near(double value, double target) {
  return std::abs(value - target) < 1e-5;
}

// 通过实际解码和分支投影，防止漏测同一 TIME 内的覆写与 MUSIC_PLAY 原点。
ChartTimeline Project(std::initializer_list<int> words, int branch = 1) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint32_t>(word) >> shift);
  return ChartTimeline::Project(DscScript::Decode(bytes), branch);
}

// 两次手动拍照共用屏障，越界照片不占纹理槽，但仍会暂停下一条 TIME。
void Captures() {
  auto chart =
      Project({0x16030121, 1, 3000, 25,     1,  103000, 98, 0,      98, 4,
               97,         1, 1,    104000, 98, 5,      1,  105000, 97, 0,
               65,         2, 98,   3,      65, 0,      1,  110000, 0});
  const auto& gates = chart.capture_boundaries;
  Require(gates.size() == 2 && chart.captures.size() == 2 &&
              chart.captures[1].slot == 4 && Near(gates[0].time, 1.) &&
              Near(gates[0].next_time, 1.01) && Near(gates[1].time, 1.01),
          "98 grouping, branch or slot validation");
  CaptureClock clock;
  clock.Advance(gates, .99);
  const auto first = clock.Advance(gates, 1.03);
  Require(Near(first, 1.) && chart.AutoCaptureAt(first) &&
              clock.Advance(gates, 1.03) == first,
          "97/98 lost first boundary on slow or duplicate presentation");
  Require(Near(clock.Advance(gates, 1.04), 1.01) &&
              Near(clock.Advance(gates, 1.05), 1.05) &&
              !chart.AutoCaptureAt(1.05),
          "98 must block exactly one dispatch per group");
  clock.Reset();
  Require(Near(clock.Advance(gates, 1.07), 1.07), "98 seek consumed backlog");
  clock.Advance(gates, .995);
  Require(Near(clock.Advance(gates, 1.006), 1.006) &&
              Near(clock.Advance(gates, 1.011), 1.011),
          "98 early TIME must not hold the next frame");
}

// 两条独立过渡都先采样再加 G。重新派发时保留上次已完成的目标，不能沿用插值。
void Transparency() {
  const auto chart = Project(
      {0x16030121, 1,      0,      25, 96,  0, 800, 0,  0,    101, 0,    600, 0,
       0,          1,      100000, 96, 0,   0, 4,   2,  101,  0,   1000, 4,   1,
       1,          104000, 96,     0,  500, 2, 1,   96, 6,    0,   0,    2,   1,
       110000,     96,     0,      0,  -1,  2, 101, 0,  3000, 0,   0,    0});
  DscAlphaClock c;
  c.Advance(chart, .9);
  c.Advance(chart, 1.011, 2);
  Require(Near(c.Actor(0).value, .8) && c.Actor(0).mode == 2 &&
              Near(c.Item(0).value, .6) && c.Item(0).mode == 1 &&
              c.Actor(6).value == 1.f && c.Item(-1).value == 1.f,
          "96/101 first write, invalid slot or mode");
  c.Advance(chart, 1.011, 3);
  c.Advance(chart, 1.027);
  Require(Near(c.Actor(0).value, .4) && Near(c.Item(0).value, .8),
          "96/101 reused a paused frame or the audio delta");
  c.Advance(chart, 1.04);
  Require(Near(c.Actor(0).value, .8) && Near(c.Item(0).value, .9) &&
              Near(chart.ActorAlpha(0, 1.04), .8),
          "96 restarted from uncommitted interpolation");
  c.Advance(chart, 1.052);
  c.Advance(chart, 1.076);
  Require(Near(c.Actor(0).value, .5) && Near(c.Item(0).value, 1.),
          "96/101 terminal write");
  c.Advance(chart, 1.11);
  Require(Near(c.Actor(0).value, .5) && c.Item(0).value == 1.f,
          "negative period and output saturation");
  c.Advance(chart, 1.025);
  Require(Near(c.Actor(0).value, .5) && Near(c.Item(0).value, .75),
          "96/101 rewind lost nominal frame origin");
}

// 检验真实管线使用的排序键，不能只验证解析出了模式号。
void Queues() {
  using pipeline_detail::BlendOrder;
  const auto early = AlphaOrder::ForBatch(.5f, 2, false, false);
  const auto middle = AlphaOrder::ForBatch(.5f, 1, true, false);
  const auto late = AlphaOrder::ForBatch(.5f, 0, false, true);
  const auto ordinary = AlphaOrder::ForBatch(1.f, 2, false, true);
  Require(early.queue == 0x1a && middle.queue == 0x18 && late.queue == 0x16 &&
              early.bucket == 127 && Near(early.opacity, .5) &&
              !early.Blended() && !middle.Blended() && late.Blended() &&
              !ordinary.queue,
          "96/101 queue IDs or truncation");
  Require(BlendOrder{1, 0, false, early.Key()} < BlendOrder{99, 1, true} &&
              ordinary.Key() < middle.Key() && middle.Key() < late.Key() &&
              AlphaOrder::ForBatch(.51f, 0, false, true).Key() < late.Key() &&
              AlphaOrder::ForBatch(.5f, 0, true, false).Key() < late.Key(),
          "96/101 group, coverage or subqueue order");
}

// 模式 1 改衣料镜面增益，其他模式只改轮廓。nonsss 有效 ADP 优先。
void Toon() {
  const auto chart = Project({0x16030121, 1,  0, 25,     99, 1, 9,      4,  1,
                              100000,     99, 0, 12,     0,  1, 200000, 99, 1,
                              5,          17, 1, 300000, 99, 1, 9,      1,  0});
  const DscRenderTrack track(Song{}, chart);
  RenderParams params;
  params.script = track.Sample(1.);
  Require(!params.DrawContour(false) && Near(params.ClothSpecularGain(), .3) &&
              track.Sample(2.).toon_gain == 1 &&
              track.Sample(3.).toon_gain == 0,
          "99 persisted gain, clamp or p2");
  params.additional_light = true;
  params.npr[1][1] = .5f;
  Require(Near(params.ClothSpecularGain(), .5), "ADP 14 override");
  params.npr[1][1] = -.1f;
  Require(Near(params.ClothSpecularGain(), .3), "negative ADP 14 fallback");
}

ChartTimeline Extreme(const Rom& rom, int id) {
  const auto* song = rom.Find(id);
  Require(song, "missing display test song");
  const auto name = "pv_" + std::to_string(id) + "_extreme.dsc";
  for (const auto& chart : song->charts)
    if (chart.exists && chart.path.filename() == name)
      return ChartTimeline::Load(chart.path);
  throw std::runtime_error("missing " + name);
}

// 读取实际 dof.txt。移除数据镜头以确认 95 可单独生效，并用不同步长检验推进顺序。
void Focus(const Rom& rom) {
  auto timeline = Extreme(rom, 710);
  timeline.cameras.clear();
  timeline.dof = {{0., true, 1, 0},
                  {1., false, -1, -1},
                  {2., true, 2, 4},
                  {3., true, 99999, 0}};
  RenderParamTrack track(rom, *rom.Find(710), timeline);
  PostProcessClock clock;
  auto sample = [&](double seconds, float step = 1.f) {
    track.AdvancePost(clock, seconds, step);
    return track.Sample("", seconds, false, false, false, &clock);
  };
  Require(Near(sample(0.).dof_distance, 56.2) && sample(1.).dof_ratio == 0.f &&
              Near(sample(2.009, 2.f).dof_distance, 56.2) &&
              Near(sample(2.009).dof_distance, 56.2) &&
              Near(sample(2.037).dof_distance, 28.1),
          "95 off, retained start, duplicate sample or variable G");
  const auto missing = sample(3.1);
  Require(missing.dof_range == 100 && missing.dof_fuzz == 2 &&
              missing.dof_ratio == 0 &&
              Near(sample(2. + 1. / 60.).dof_distance, 42.15),
          "95 missing row or rewind");
  // 2E088F 在指令后每拍更新活动镜头。缺轨的同场关闭由 95 保持。
  auto camera = Extreme(rom, 728);
  camera.dof = {{10., false, -1, -1}};
  RenderParamTrack with_lens(rom, *rom.Find(728), camera);
  Require(Near(with_lens.Sample("", 10.).dof_ratio, .500254),
          "95 camera gate did not override script switch");
  auto bare = Extreme(rom, 740);
  bare.dof = {{0., true, 1, 0}, {10., false, -1, -1}};
  RenderParamTrack without_lens(rom, *rom.Find(740), bare);
  Require(without_lens.Sample("", 10.).dof_ratio == 0,
          "95 switch ignored without a lens track");
}

// 使用原版连续派发时间检查无表预设与 A3DA 交错，以及暂停、末拍和切镜。
void LensOrder(const Rom& rom) {
  auto timeline = Extreme(rom, 728);
  RenderParamTrack track(rom, *rom.Find(728), timeline);
  PostProcessClock clock;
  auto take = [&](double t) {
    track.AdvancePost(clock, t);
    return track.Sample("", t, true, false, false, &clock);
  };
  take(60.28);
  Require(
      take(60.307337).dof_range == 100.f && Near(take(60.388925).dof_range, .1),
      "95 instant override lasted beyond dispatch");
  // 避免把前一段的即时指令和关闭挤到一次派发内。
  take(63.3495);
  take(65.3493);
  take(66.5129);
  Require(std::abs(take(67.670191).dof_ratio - .250127f) < .00001f,
          "95 simultaneous cut suppressed live DOF");
  take(74.972654);
  const auto prior = take(75.658882);
  const auto start = take(75.675499);
  Require(start.dof_distance == prior.dof_distance &&
              start.dof_ratio == prior.dof_ratio &&
              take(75.675499).dof_ratio == start.dof_ratio,
          "95 blend did not start from previous submitted lens");
  for (int i = 1; i <= 22; ++i) {
    const auto frame = take(75.675499 + .01845 * i);
    Require(Near(frame.dof_range, std::lerp(.1f, 100.f, i / 22.f)),
            "95 presentation step or end frame lost");
  }
  Require(Near(take(76.099534).dof_range, .1),
          "95 camera failed to regain control");
  const auto next = take(76.330250);
  Require(take(76.353736).dof_distance == next.dof_distance,
          "95 second transition used the wrong starting lens");
  for (int i = 1; i <= 20; ++i)
    take(76.353736 + .0182 * i);
  Require(std::abs(take(77.136906).dof_distance - 4.65171) < .0001,
          "95 new shot did not write distance");
  Require(Near(take(75.66666 + 11. / 60.).dof_range, 50.05),
          "95 rewind used stale playback clock");
}

// 可选的原版实播 CSV 回放。只读取秒数和五个观测字段，后面的误差列不参与求值。
void CompareLens(const Rom& rom, int id, const std::string& difficulty,
                 const std::string& filename) {
  const auto* song = rom.Find(id);
  Require(song, "no such song");
  const auto chart = std::find_if(
      song->charts.begin(), song->charts.end(),
      [&](const auto& c) { return c.exists && c.label == difficulty; });
  Require(chart != song->charts.end(), "no such difficulty");
  auto selected = song->ForChart(*chart);
  auto timeline = ChartTimeline::Load(chart->path, 1, selected.edit);
  RenderParamTrack track(rom, selected, timeline);
  PostProcessClock clock;
  std::ifstream input(filename);
  std::string line;
  Require(bool(std::getline(input, line)), "missing capture header");
  double last = -1., peak = 0., sum = 0.;
  int n = 0;
  while (std::getline(input, line)) {
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    double seconds, distance, range, fuzz, ratio;
    int gate;
    Require(
        bool(row >> seconds >> gate >> distance >> range >> fuzz >> ratio) &&
            seconds > last,
        "invalid capture order or missing field");
    last = seconds;
    const double t = seconds - timeline.music_start;
    track.AdvancePost(clock, t);
    const auto p = track.Sample("", t, true, false, false, &clock);
    const bool active = gate && ratio > 0;
    Require(active == (p.dof_ratio > 0), "95 DOF pass mismatch");
    const auto intensity = std::abs(p.dof_ratio - (active ? ratio : 0.));
    sum += intensity;
    peak =
        std::max({peak, intensity, std::abs(p.dof_distance - distance),
                  std::abs(p.dof_range - range), std::abs(p.dof_fuzz - fuzz)});
    ++n;
  }
  Require(n > 0, "empty capture");
  std::cout << "95 lens replay " << n << " ticks, max component error " << peak
            << ", mean effective ratio error " << sum / n << '\n';
  Require(peak < .002 && sum / n < 1e-5, "95 capture mismatch");
}

// 先在 S06 捕获，到 S07 才显示。尺寸来自原始第一级，不能跟随窗口或显存预算。
void CaptureDimensions(const Rom& rom) {
  const auto& song = *rom.Find(253);
  const auto sizes = ReadCaptureSizes(rom, song);
  Require(sizes[0] == CaptureSize{1024, 1024} &&
              sizes[4] == CaptureSize{512, 512} && sizes[5] == CaptureSize{},
          "PV253 cross-stage capture size");
  Song reordered = song;
  std::swap(reordered.frame_textures[0], reordered.frame_textures[4]);
  reordered.frame_textures[1] = "NO_SUCH_TEXTURE";
  const auto remapped = ReadCaptureSizes(rom, reordered);
  Require(remapped[0] == sizes[4] && remapped[4] == sizes[0] &&
              remapped[1] == CaptureSize{},
          "Capture metadata must be matched by ROM name");
  const auto monitor = ReadCaptureSizes(rom, *rom.Find(739));
  Require(monitor[5] == CaptureSize{2048, 1024} &&
              monitor[0] == CaptureSize{2048, 2048},
          "PV739 independent monitor and photo dimensions");
  const std::atomic_bool stop{true};
  try {
    ReadCaptureSizes(rom, song, &stop);
  } catch (const LoadCancelled&) {
    return;
  }
  throw std::runtime_error("Capture metadata ignored cancellation");
}

// 一张照片交给道具，另一张交给舞台。保留和重建道具都必须继承拍摄槽号。
void PropCapture(const Rom& rom) {
  const auto& song = *rom.Find(737);
  const auto sizes = ReadCaptureSizes(rom, song);
  Require(
      sizes[0] == CaptureSize{2048, 2048} && sizes[1] == CaptureSize{1024, 512},
      "PV737 item bank or shared stage texture size");
  const auto chart = Extreme(rom, 737);
  auto visible = [](Actors& cast, double time) {
    cast.Sample(time);
    return std::any_of(cast.scene.batches.begin(), cast.scene.batches.end(),
                       [](const auto& batch) {
                         return batch.is_prop &&
                                batch.material.frame_slot == 0 &&
                                !batch.transforms.empty();
                       });
  };
  Actors original(rom, song, chart, "");
  constexpr double kDisplay = 29.6;
  Require(!visible(original, 28.64) && visible(original, kDisplay),
          "PV737 item must show the saved photo after capture");
  auto costume = original.PrepareCast(
      rom, song, {{0, "LEN:001"}, {1, "RIN:001"}}, kDisplay);
  Require(costume.Reuse().props, "Expected retained props");
  auto retained = std::move(costume).Commit();
  Require(visible(*retained, kDisplay), "Retained item lost capture slot");
  auto person = retained->PrepareCast(
      rom, song, {{0, "MIK:001"}, {1, "RIN:001"}}, kDisplay);
  Require(!person.Reuse().props, "Expected rebuilt props");
  auto rebuilt = std::move(person).Commit();
  Require(visible(*rebuilt, kDisplay), "Rebuilt item lost capture slot");
}

// 用原始时间轴复核最短的拍照间隔、自动捕获、装备淡出和两种着色参数。
void RealScripts(const Rom& rom) {
  const auto photos = Extreme(rom, 253);
  bool short_gap = false;
  for (const auto& gate : photos.capture_boundaries)
    short_gap |= Near(gate.next_time - gate.time, .00647);
  Require(short_gap, "PV253 missing original 647 tick photo boundary");
  const auto monitor = Extreme(rom, 739);
  Require(!monitor.AutoCaptureAt(7.799 - monitor.music_start) &&
              monitor.AutoCaptureAt(7.801 - monitor.music_start),
          "PV739 FB05 auto capture");
  const auto cloth = Extreme(rom, 434);
  const RenderParamTrack track(rom, *rom.Find(434), cloth);
  Require(Near(track.Sample("", 1., true, true).ClothSpecularGain(), .3),
          "PV434 SSS cloth gain");
  DscAlphaClock clock;
  const auto actor = Extreme(rom, 732);
  clock.Advance(actor, 110.7 - actor.music_start);
  Require(clock.Actor(0).mode == 2 && clock.Actor(0).value < 1,
          "PV732 early transparency group");
  const auto item = Extreme(rom, 733);
  clock.Reset();
  clock.Advance(item, 49.11 - item.music_start);
  Require(Near(clock.Item(1).value, .65) && Near(clock.Item(0).value, 1.),
          "PV733 independent prop alpha");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Require(argc > 1, "ROM root required");
    Captures();
    Transparency();
    Queues();
    Toon();
    const auto rom = Rom::Open(argv[1]);
    if (argc == 5)
      CompareLens(rom, std::stoi(argv[2]), argv[3], argv[4]);
    CaptureDimensions(rom);
    PropCapture(rom);
    Focus(rom);
    LensOrder(rom);
    RealScripts(rom);
    std::cout << "DSC 95/96/97/98/99/101: clocks, alpha groups, NPR and "
                 "8 ROM scripts passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
