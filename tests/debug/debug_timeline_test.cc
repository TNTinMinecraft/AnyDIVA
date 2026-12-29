#include "debug/debug_timeline.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace anydiva;

namespace {

// 失败消息直接标出哪一条定位语义发生了回归。
void Require(bool condition, const char* reason) {
  if (!condition)
    throw std::runtime_error(reason);
}

// 同一时刻场次、脚本镜头和编辑镜头会并存，重放只应暂停一次。
ChartTimeline Fixture() {
  ChartTimeline tl;
  tl.cameras = {{3, 2, 0, 0}, {5, 3, 0, 0}, {10, 99, 0, 0}};
  tl.fields = {{-1, 4}, {3, 7}, {4, 8}, {12, 9}};
  tl.edit_cameras.emplace_back().time = 3.5;
  tl.lyrics = {{3.15, 27}};
  return tl;
}

// 对应播放器的切镜、切场和带筛选的上一个/下一个事件。
void CheckBreakpoints() {
  DebugTimeline d;
  d.Collect(Fixture(), 10);
  d.cut = d.scene = true;
  auto stop = d.Poll(6);
  Require(stop && stop->time == 3 && stop->pause,
          "slow frame missed the first shared cue");
  Require(!d.Poll(3) && !d.Poll(3 - 1. / 44100) && !d.Poll(3.001),
          "same cue paused twice after audio restart");
  stop = d.Poll(3.9);
  Require(stop && stop->time == 3.5 && stop->pause, "missing edit camera");
  d.Reset(4);
  Require(!d.Poll(4.8) && d.Neighbor(4, true) == 5,
          "explicit seek executed intervening cues");
  d.filter = DebugTimeline::kField;
  Require(d.Neighbor(2, true) == 3 && d.Neighbor(4, false) == 3,
          "scene filter");
  Require(d.Neighbor(3, true, DebugTimeline::kCamera) == 3.5,
          "camera shortcut inherited the field filter");
  Require(d.Neighbor(3, true, DebugTimeline::kField) == 4,
          "same-tick event selected twice");
  Require(d.Neighbor(3, false) == 0 && d.Neighbor(0, false) < 0,
          "negative pre-roll did not stop at zero");
  Require(d.Neighbor(5, true) < 0 &&
              d.Neighbor(5, true, DebugTimeline::kCamera) < 0,
          "cue beyond audio end");
  d.Reset(5);
  Require(!d.Poll(10), "end marker paused playback");
  d.Reset(3);
  Require(!d.Poll(10), "audio end rewound playback to a crossed cue");
}

// 一个 DSC tick 内允许共享时间，连续两个 tick 的断点都应被检查。
void CheckCloseCues() {
  ChartTimeline tl;
  tl.cameras = {{.5, 1, 0, 0}, {.50001, 2, 0, 0}};
  DebugTimeline d;
  d.Collect(tl, 1);
  d.cut = true;
  auto first = d.Poll(.9);
  Require(first && first->time == .5, "first tick");
  auto second = d.Poll(.9);
  Require(second && second->time == .50001,
          "adjacent distinct DSC ticks were merged");
}

// 循环入口外的切点和右端点本身都不能阻止从 B 跳回 A。
void CheckLoop() {
  DebugTimeline d;
  d.Collect(Fixture(), 10);
  d.Range(3.25, 5);
  d.loop = d.cut = d.scene = true;
  auto stop = d.Poll(6);
  Require(stop && stop->pause && stop->time == 3.5,
          "cue before A masked an in-range breakpoint");
  stop = d.Poll(6);
  Require(stop && stop->pause && stop->time == 4,
          "scene breakpoint inside A/B");
  stop = d.Poll(6);
  Require(stop && !stop->pause && stop->time == d.a, "B is exclusive");
  Require(!d.Poll(d.a - 1. / 48000), "audio seek rounding caused a loop storm");
  d.Reset(0);
  stop = d.Poll(3.001);
  Require(stop && !stop->pause && stop->time == d.a,
          "pre-loop cue was allowed to pause");
  d.Range(2, 2 + 1. / 60);
  Require(d.Valid(), "one-frame interval rejected");
  d.Range(2, 2 + 1. / 120);
  Require(!d.Valid() && !d.loop, "invalid loop remained enabled");
  d.Range(-1, 12);
  Require(d.a == 0 && d.b == 10, "loop endpoint clamping");
  d.loop = true;
  d.Reset(2);
  stop = d.Poll(10);
  Require(stop && !stop->pause && stop->time == 0,
          "loop did not win at the audio end");
}

// 从分数帧定位必须先对齐最近的 60 Hz 整帧，书签仍保存用户看到的原始秒数。
void CheckFramesAndMarks() {
  DebugTimeline d;
  d.Collect(Fixture(), 10);
  Require(d.LastFrame() == 599 && d.StepFrame(10, 1) == 599. / 60,
          "frame passed the audio end");
  Require(d.FrameAt(10) == 599 && d.StepFrame(10, -1) == 598. / 60,
          "frame slider disagreed with stepping from the end");
  Require(d.FrameAt(4.5 / 60) == 4 && d.FrameAt(5.5 / 60) == 6,
          "half-frame alignment");
  Require(d.StepFrame(0, -1) == 0 && d.StepFrame(3.009, 1) == 182. / 60,
          "subframe step alignment");
  Require(d.StepFrame(3.009, -1) == 3, "backward subframe alignment");
  Require(d.Mark(5) && d.Mark(2) && !d.Mark(5 - 1. / 44100) &&
              !d.Mark(2 + 1. / 44100),
          "bookmark duplicate");
  Require(
      !d.Mark(-1) && !d.Mark(12) && d.bookmarks == std::vector<double>({2, 5}),
      "bookmark range or order");
  d.loop = d.cut = d.scene = true;
  d.filter = DebugTimeline::kMotion;
  d.Collect({}, .001);
  Require(!d.loop && !d.cut && !d.scene && !d.filter && d.bookmarks.empty() &&
              d.events.empty(),
          "state leaked into next song");
  Require(!d.Valid() && !d.LastFrame() && !d.StepFrame(0, 1), "short song");
}
}  // namespace

// 纯时间轴回归无需打开 SDL 设备或启动窗口。
int main() try {
  CheckBreakpoints();
  CheckCloseCues();
  CheckLoop();
  CheckFramesAndMarks();
  std::cout
      << "Timeline: shared/adjacent cues, seeks, 60 Hz steps, filters, bookmarks and A/B boundaries passed\n";
} catch (const std::exception& error) {
  std::cerr << "Timeline failure: " << error.what() << '\n';
  return 1;
}
