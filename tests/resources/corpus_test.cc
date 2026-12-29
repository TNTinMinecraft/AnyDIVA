#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "resources/dsc.h"
#include "resources/edit_camera_clock.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
namespace fs = std::filesystem;

void Require(bool success, const std::string& reason) {
  if (!success)
    throw std::runtime_error(reason);
}

/// 用合成镜头验证首帧、半毫秒余量、历史取景、暂停及跳转的互斥语义。
void CheckCameraClock() {
  ChartTimeline timeline;
  EditCamera cue{};
  cue.time = 1.;
  cue.duration = 1.;
  cue.speed = 1.f;
  cue.offset = 19;
  timeline.edit_cameras.push_back(cue);
  EditCameraClock clock;
  clock.Advance(timeline, .99);
  clock.Advance(timeline, 1.012);
  Require(clock.Weight(cue, 1.012) == 0.f,
          "First dispatched frame must start at zero");
  clock.Advance(timeline, 1.0231);
  const auto weight = clock.Weight(cue, 1.0231);
  Require(weight && std::abs(*weight - .0115f) < 1e-6f,
          "Camera integration grid");
  clock.Advance(timeline, 1.0231);
  Require(!clock.Weight(cue, 1.012) && clock.Weight(cue, 1.0231) == weight,
          "Offscreen capture or paused frame advanced camera");
  clock.Advance(timeline, 1.02345);
  Require(clock.Weight(cue, 1.02345) == weight,
          "Camera sub-step double counted");
  ChartTimeline short_timeline;
  EditCamera short_cue = cue;
  short_cue.time = 3.;
  short_cue.duration = .1;
  short_cue.offset = 21;
  short_timeline.edit_cameras.push_back(short_cue);
  clock.Reset();
  clock.Advance(short_timeline, 2.99);
  clock.Advance(short_timeline, 3.);
  clock.Advance(short_timeline, 3.0167);
  const auto short_weight = clock.Weight(short_cue, 3.0167);
  Require(short_weight && std::abs(*short_weight - .17f) < 1.e-6f,
          "Camera integration lost the last half-millisecond tick");
  clock.Advance(timeline, 2.012);
  Require(!clock.Weight(cue, 2.012),
          "Direct camera seek must not invent dispatch history");
  clock.Advance(timeline, 1.6);
  Require(!clock.Weight(cue, 1.6), "Reverse seek inherited dispatch history");
  clock.Reset();
  clock.Advance(timeline, 1.75);
  Require(!clock.Weight(cue, 1.75),
          "Independent capture inherited dispatch history");
  // 1.005 - 1.0 略小于 5 ms。单步镜头在首步的左端速度恰为零。
  cue.duration = .005;
  cue.pivot = 1.f;
  cue.speed = 0.f;
  timeline.edit_cameras.front() = cue;
  clock.Advance(timeline, 1.);
  clock.Advance(timeline, 1.005);
  Require(clock.Weight(cue, 1.005) == 1.f, "Short camera rounded below end");
  clock.Advance(timeline, 1.005);
  Require(clock.Weight(cue, 1.005) == 1.f, "Short camera changed on pause");
  cue.duration = 0.;
  cue.time = 2.;
  timeline.edit_cameras.push_back(cue);
  clock.Advance(timeline, 2.);
  Require(clock.Weight(cue, 2.) == 1.f, "Instant edit camera");
}

/// 绝对秒数的相邻单精度值跨过大小步边界。每次从相同派发时刻独立积分。
void CheckCameraSteps() {
  ChartTimeline timeline;
  EditCamera cue{};
  cue.time = 64.;
  cue.duration = 1.;
  cue.speed = 1.f;
  timeline.edit_cameras.push_back(cue);
  const auto check = [&](double seconds, float expected) {
    EditCameraClock clock;
    clock.Advance(timeline, cue.time);
    clock.Advance(timeline, seconds);
    const auto actual = clock.Weight(cue, seconds);
    Require(actual && std::abs(*actual - expected) < 1.e-7f,
            "Camera step boundary");
    clock.Advance(timeline, seconds);
    Require(clock.Weight(cue, seconds) == actual, "Camera advanced on pause");
  };
  check(std::nextafter(64.0005f, 64.f), .0005f);
  check(64.0005, .001f);
  check(64.005, .005f);
  check(std::nextafter(64.005f, 65.f), .0055f);
}

/// 派发时刻由累计钟给出。活跃时只消耗独立秒数，暂停不得借累计钟提前收尾。
void CheckMeasuredCameraClock() {
  ChartTimeline timeline;
  EditCamera cue{};
  cue.time = 1.;
  cue.duration = .02;
  cue.speed = 1.f;
  timeline.edit_cameras.push_back(cue);
  EditCameraClock clock;
  clock.Advance(timeline, .99, .017f);
  clock.Advance(timeline, 1.01, .02f);
  Require(clock.Weight(cue, 1.01) == 0.f, "Consumed step on camera dispatch");
  clock.Advance(timeline, 1.031, .0148f);
  const auto weight = clock.Weight(cue, 1.031);
  Require(weight && std::abs(*weight - .75f) < 1.e-6f,
          "Cumulative clock replaced the measured camera step");
  clock.Advance(timeline, 1.031, .017f);
  clock.Advance(timeline, 1.031);
  Require(clock.Weight(cue, 1.031) == weight,
          "Paused camera reused an independent step");
  clock.Advance(timeline, 1.0365, .0055f);
  Require(clock.Weight(cue, 1.0365) == 1.f, "Measured camera did not finish");
  clock.Advance(timeline, 1.005, .015f);
  Require(!clock.Weight(cue, 1.005), "Rewind kept the previous step");
}

/// 近乎同向时保持方向但仍插值半径。超过门限时才绕叉积旋转。
void CheckCameraOrbit() {
  ChartTimeline timeline;
  EditCamera cue{};
  cue.duration = 1.;
  cue.speed = 1.f;
  cue.orbit = true;
  cue.eye = {1, 0, 0};
  cue.up = cue.to_up = {0, 1, 0};
  cue.to_eye = {2, 0, .001f};
  timeline.edit_cameras.push_back(cue);
  auto view = timeline.CameraAt(.5);
  Require(view && std::abs(view->eye.x - 1.5f) < 1.e-6f && view->eye.z == 0,
          "Sub-threshold orbit changed direction");
  timeline.edit_cameras.front().to_eye = {2, 0, .004f};
  view = timeline.CameraAt(.5);
  Require(view && std::abs(view->eye.z - .0015f) < 1.e-7f,
          "Small camera rotation lost precision");
  timeline.edit_cameras.front().to_eye = {-2, 0, 0};
  view = timeline.CameraAt(.5);
  Require(view && view->eye.x == 1.5f && view->eye.z == 0,
          "Degenerate orbit used an arbitrary axis");
}

/// 将 mmA.csv 的时刻送入 ROM 脚本。用 GPU Scene 常量中的前一拍、
/// 当前拍 g_view_position 分别验收，不用末帧位置推算派发时刻。
void CheckCapturedCamera(const ChartTimeline& timeline,
                         std::initializer_list<double> stamps,
                         DscVector previous, DscVector current) {
  EditCameraClock clock;
  for (auto it = stamps.begin(); it != stamps.end(); ++it) {
    clock.Advance(timeline, *it);
    if (stamps.end() - it > 2)
      continue;
    const auto frame = timeline.CameraAt(*it, &clock);
    const auto expected = it + 1 == stamps.end() ? current : previous;
    Require(frame &&
                std::hypot(frame->eye.x - expected.x, frame->eye.y - expected.y,
                           frame->eye.z - expected.z) < .000001f,
            "Recorded MM camera position mismatch");
  }
}

/// 原版连续近景前 12 拍。末拍的累计差约 183.502 ms，独立步长之和
/// 为 183.496 ms，两者恰好分处 0.5 ms 积分边界两侧。
void CheckRecordedSteps(const ChartTimeline& timeline) {
  struct Sample {
    double seconds;
    int microseconds;
  };

  constexpr Sample kSamples[] = {
      {14.275511741638184, 17597}, {14.291501998901367, 15990},
      {14.307954788208008, 16453}, {14.324440956115723, 16485},
      {14.341364860534668, 16923}, {14.358567237854004, 17201},
      {14.375532150268555, 16965}, {14.392532348632812, 16999},
      {14.408979415893555, 16447}, {14.424958229064941, 15978},
      {14.441911697387695, 16954}, {14.458245277404785, 16333},
      {14.475004196166992, 16758}};
  EditCameraClock live, fallback;
  for (const auto& sample : kSamples) {
    // 266541 先把整数微秒转成纳秒，再单精度换算为本轮秒数。
    live.Advance(timeline, sample.seconds, sample.microseconds * 1000 * 1.e-9f);
    fallback.Advance(timeline, sample.seconds);
  }
  const double seconds = std::end(kSamples)[-1].seconds;
  const auto error = [&](const EditCameraClock& clock) {
    const auto view = timeline.CameraAt(seconds, &clock);
    Require(view.has_value(), "Recorded camera missing");
    return std::hypot(view->eye.x + .323717684f, view->eye.y - 1.23998177f,
                      view->eye.z - .717909992f);
  };
  Require(error(live) < 1.e-6f && error(fallback) > 1.e-5f,
          "Captured camera tick crossed the wrong half-millisecond boundary");
}

// 测试脚本经过正式的字节解码、分支选择及 MUSIC_PLAY 时间换算。
DscScript Decode(std::initializer_list<std::int32_t> words) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint32_t>(word) >> shift);
  return DscScript::Decode(bytes);
}

// 两种同刻顺序都要验证，尤其是 TOON 写在切场之前的情况，当前 ROM 没有反向样例。
void CheckOrder() {
  Song song;
  song.field_length = 4;
  song.field_data[1] = {{"npr_type", "2"}, {"cam_blur", "1"}, {"sdw_off", "1"}};
  song.field_data[3] = {{"spr_set_back", "BACK"}};
  song.field_data[4] = {{"spr_set_back", "BACK"}, {"stage", "STG"}};
  auto script = Decode(
      {0x16030121, 1, 0,      99, 1, 0, 5,      14, 1,  1,  100000, 25, 14,
       -1,         1, 200000, 14, 5, 1, 300000, 14, 2,  1,  400000, 14, 1,
       65,         1, 99,     1,  0, 0, 65,     2,  99, 0,  0,      7,  65,
       0,          1, 500000, 14, 3, 1, 600000, 14, 4,  32, 14,     3,  99,
       1,          1, 3,      0});
  const DscRenderTrack normal(song, ChartTimeline::Project(script, 1));
  const DscRenderTrack success(song, ChartTimeline::Project(script, 2));
  auto before = normal.Sample(-1.01);
  Require(!before.field && !before.npr_type && !before.stage_hidden &&
              !before.shadow_off && !before.camera_blur &&
              before.toon_gain == 1,
          "initial state");
  auto first = normal.Sample(-1);
  Require(first.field == 1 && first.npr_type == 2 && first.shadow_off &&
              first.camera_blur && std::abs(first.toon_gain - .4f) < 1e-6f,
          "TOON followed by CHANGE_FIELD");
  auto clear = normal.Sample(0);
  auto invalid = normal.Sample(1);
  Require(!clear.field && clear.npr_type == 2 && clear.shadow_off &&
              clear.stage_hidden && invalid.field == 5 &&
              invalid.npr_type == 2 && invalid.stage_hidden &&
              invalid.shadow_off && invalid.camera_blur,
          "clear and unknown field keep the previous render switches");
  auto hole = normal.Sample(2.99999);
  Require(hole.field == 2 && !hole.npr_type && !hole.shadow_off &&
              !hole.camera_blur,
          "declared hole resets the previous field");
  auto on = normal.Sample(3);
  auto off = success.Sample(3);
  Require(on.npr_type == 1 && on.toon_gain == 1 && on.shadow_off &&
              !off.npr_type && std::abs(off.toon_gain - .4f) < 1e-6f,
          "CHANGE_FIELD followed by branch-specific TOON");
  auto end = normal.Sample(100);
  Require(end.field == 4 && !end.npr_type && !end.stage_hidden &&
              normal.Sample(4).stage_hidden &&
              !normal.Sample(3.99999).stage_hidden,
          "sprite-only background, PV_END and reverse seek");
}

// 同一曲目各难度可能选用不同长度的专用表。用文件名取谱，避免依赖本地化标签。
const Chart& FindChart(const Song& song, const std::string& name) {
  for (const auto& chart : song.charts)
    if (chart.exists && chart.path.filename() == name)
      return chart;
  throw std::runtime_error("Missing chart " + name);
}

// 两个实测回归点分别涉及专有场表串用、纯背景场仍绘制上一场的三维网格。
void CheckRom(const Rom& rom) {
  const auto* tables = rom.Find(405);
  const auto* stages = rom.Find(413);
  Require(tables && stages, "Missing ROM test songs");
  auto easy = tables->ForChart(FindChart(*tables, "pv_405_easy.dsc"));
  Require(easy.field_length == 3 && easy.fields.at(1) == "STGNS033" &&
              !easy.field_data.at(1).contains("aet_front") &&
              !easy.fields.contains(4) && tables->field_length == 6 &&
              tables->field_data.at(1).contains("aet_front"),
          "PV405 difficulty table leaked common fields");
  const auto& hard = FindChart(*stages, "pv_413_hard.dsc");
  auto timeline = ChartTimeline::Load(hard.path);
  CheckRecordedSteps(timeline);
  CheckCapturedCamera(
      timeline,
      {4.0761909485, 4.0936741829, 4.1231942177, 4.1391620636, 4.1583452225,
       4.1752238274, 4.1960129738, 4.2150139809, 4.2749547958},
      {.106560282f, 3.53385639f, -.227161691f},
      {.114185840f, 3.37299442f, -.221607849f});
  CheckCapturedCamera(
      timeline,
      {14.2808742523, 14.3048334122, 14.3248596191, 14.3410282135,
       14.3658552170, 14.3824748993, 14.4065637589, 14.4587097168},
      {-.324985683f, 1.23858654f, .717341483f},
      {-.324187994f, 1.23946452f, .717699945f});
  // 该窗口始于派发后 4.23 ms。45.0 只建立切镜前的状态，不是额外捕获样本。
  CheckCapturedCamera(
      timeline,
      {45., 45.0101966858, 45.0276756287, 45.0545654297, 45.0720596313,
       45.1019935608, 45.1190605164, 45.1344604492, 45.1618385315,
       45.1805915833, 45.2289314270},
      {1.59352243f, 1.53916240f, 1.92489648f},
      {1.65751219f, 1.59745824f, 1.85243833f});
  DscRenderTrack track(stages->ForChart(hard), timeline);
  const double cut = 51.84596 - timeline.music_start;
  const double resume = 66.36595 - timeline.music_start;
  Require(!track.Sample(cut - .00001).stage_hidden &&
              track.Sample(cut).stage_hidden && track.Sample(cut).field == 2 &&
              !track.Sample(resume).stage_hidden,
          "PV413 sprite-only cut boundaries");
}

// corpus 的这两张索引只有未加引号的单行字段。遇到格式变更就报错，不错位读取。
using Row = std::vector<std::string>;

Row ReadRow(std::istream& in, std::size_t columns) {
  std::string line;
  if (!std::getline(in, line))
    return {};
  Require(line.find('"') == line.npos, "Unexpected quoting in render corpus");
  Row row;
  std::size_t first = 0;
  for (;;) {
    auto end = line.find(',', first);
    row.push_back(line.substr(first, end - first));
    if (end == line.npos)
      break;
    first = end + 1;
  }
  Require(row.size() == columns, "Unexpected column count in render corpus");
  return row;
}

// 遇到语料标记未知的场次时，沿用上次已知的开关，不将缺表误报成原版零值。
void CheckScenario(const Song& song, const Row& scene, std::istream& events) {
  const auto& chart = FindChart(song, scene[2]);
  const int flag = std::stoi(scene[6]);
  auto timeline = ChartTimeline::Load(chart.path, flag + 1);
  auto selected = song.ForChart(chart);
  DscRenderTrack track(selected, timeline);
  const int count = std::stoi(scene[8]);
  bool shadow_off = false, camera_blur = false, hidden = false;
  std::size_t command = 0;
  Row event;
  auto check_sample = [&] {
    const double t = std::stoi(event[4]) / 100000. - timeline.music_start;
    const auto state = track.Sample(t);
    Require(state.field == std::stoi(event[9]) &&
                (event[12] == "?" || state.npr_type == std::stoi(event[12])) &&
                state.shadow_off == shadow_off &&
                state.camera_blur == camera_blur &&
                state.stage_hidden == hidden,
            scene[2] + " flag " + scene[6] + " state at " + event[5]);
  };
  for (int i = 0; i < count; ++i) {
    auto next = ReadRow(events, 20);
    Require(!next.empty() && next[0] == scene[0] && next[3] == scene[6],
            "Unmatched corpus row for " + scene[2]);
    // 同刻中间状态没有呈现时长，只在该时刻的最后一次写入之后检查采样结果。
    if (i && next[4] != event[4])
      check_sample();
    event = std::move(next);
    const auto& commands = timeline.script.commands;
    while (command < commands.size() &&
           commands[command].offset < std::stoi(event[5], nullptr, 16))
      ++command;
    Require(
        command < commands.size() &&
            commands[command].offset == std::stoi(event[5], nullptr, 16) &&
            commands[command].op == std::stoi(event[7]) &&
            commands[command].Enabled(flag + 1) &&
            timeline.script.Args(commands[command])[0] == std::stoi(event[8]),
        scene[2] + " mismatched command at " + event[5]);
    if (event[10] == "clear_keep") {
      hidden = true;
    } else if (event[7] == "14" && event[12] != "?") {
      camera_blur = event[16] == "1";
      shadow_off = event[17] == "1";
      hidden = event[15].empty() && !event[18].empty();
    }
  }
  if (!event.empty())
    check_sample();
}

// 逐条读取两条分支的原始引用，重复引用也按各自场表核验。
void CheckCorpus(const Rom& rom, const fs::path& root) {
  std::ifstream scenes(root / "data/scenarios.csv");
  std::ifstream events(root / "data/state_events.csv");
  Require(!ReadRow(scenes, 19).empty() && !ReadRow(events, 20).empty(),
          "Missing render corpus headers");
  int scenarios = 0, writes = 0;
  for (;;) {
    auto row = ReadRow(scenes, 19);
    if (row.empty())
      break;
    auto* song = rom.Find(std::stoi(row[1]));
    Require(song != nullptr, "Missing PV " + row[1]);
    CheckScenario(*song, row, events);
    ++scenarios;
    writes += std::stoi(row[8]);
  }
  Require(scenarios > 0 && writes > 0 && ReadRow(events, 20).empty(),
          "Incomplete render corpus");
  std::cout << "scenarios=" << scenarios << " writes=" << writes << '\n';
}
}  // namespace

int main(int argc, char** argv) {
  try {
    CheckOrder();
    CheckCameraClock();
    CheckCameraSteps();
    CheckMeasuredCameraClock();
    CheckCameraOrbit();
    if (argc >= 2) {
      auto rom = Rom::Open(argv[1]);
      CheckRom(rom);
      if (argc >= 3)
        CheckCorpus(rom, argv[2]);
    }
    std::cout << "DSC render state OK\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
