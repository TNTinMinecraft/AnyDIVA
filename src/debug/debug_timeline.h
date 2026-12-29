#ifndef ANYDIVA_SRC_DEBUG_DEBUG_TIMELINE_H_
#define ANYDIVA_SRC_DEBUG_DEBUG_TIMELINE_H_

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <optional>
#include <vector>

#include "resources/dsc.h"

namespace anydiva {

/// 演出专属的调试游标，所有秒数以 MUSIC_PLAY 为原点。只在主线程读写。
struct DebugTimeline {
  enum Kind { kField = 1, kCamera, kMotion, kLyric, kMovie, kPhoto, kFocus };

  struct Event {
    double time;
    Kind kind;
    int id, slot = -1;
  };

  struct Stop {
    double time;
    bool pause;  // 真为切镜或切场断点，假为不停播的循环回跳。
  };

  static constexpr double kFps = 60.;
  // 声卡刚恢复时可能先报告目标之前的一个 PCM 样本。此容差只用于时钟回退和书签，
  // 不用于向前取事件，以免吞掉只相隔一个 DSC tick（10 μs）的两组指令。
  static constexpr double kSampleTolerance = .00005;
  std::vector<Event> events;
  std::vector<double> bookmarks;
  double a{}, b{}, previous{}, duration{};
  bool loop{}, cut{}, scene{};
  int filter{};

  /// 重建当前分支的事件索引，丢弃上首歌的断点、书签和等待中的回跳。
  void Collect(const ChartTimeline& chart, double length) {
    *this = DebugTimeline{};
    duration = std::isfinite(length) ? std::max(0., length) : 0.;
    b = duration;
    for (const auto& e : chart.fields)
      events.push_back({e.time, kField, e.index});
    for (const auto& e : chart.cameras)
      events.push_back({e.time, kCamera, e.index});
    for (const auto& e : chart.edit_cameras)
      events.push_back({e.time, kCamera, -1});
    for (const auto& e : chart.motions)
      events.push_back({e.time, kMotion, e.index, e.performer});
    for (const auto& e : chart.lyrics)
      events.push_back({e.time, kLyric, e.id});
    for (const auto& e : chart.movies)
      events.push_back({e.time, kMovie, e.value});
    for (const auto& e : chart.captures)
      events.push_back({e.time, kPhoto, e.slot});
    for (const auto& e : chart.dof)
      events.push_back({e.time, kFocus, e.id});
    // 负时间仍保留供检查脚本预置，点击时只能跳回音频原点。
    std::erase_if(events, [&](const Event& e) {
      return !std::isfinite(e.time) || e.time >= duration;
    });
    std::stable_sort(
        events.begin(), events.end(),
        [](const Event& x, const Event& y) { return x.time < y.time; });
  }

  /// 返回严格晚于 t 的第一条事件。所有同刻指令共用一次暂停。
  auto After(double t) const {
    return std::upper_bound(
        events.begin(), events.end(), t,
        [](double time, const Event& e) { return time < e.time; });
  }

  /// 非零 kind 强制指定类别，使上下键和翻页不受列表筛选影响。
  bool Matches(const Event& e, int kind = 0) const {
    const int selected = kind ? kind : filter;
    return !selected || selected == e.kind;
  }

  /// 从当前时刻跳到相邻的不同时间组。没有可跳事件时返回 −1。
  double Neighbor(double t, bool forward, int kind = 0) const {
    auto it = After(t + (forward ? 1.e-7 : -1.e-7));
    if (forward) {
      for (; it != events.end(); ++it)
        if (Matches(*it, kind))
          return std::max(it->time, 0.);
    } else if (t > 0) {
      while (it != events.begin()) {
        --it;
        if (Matches(*it, kind))
          return std::max(it->time, 0.);
      }
    }
    return -1;
  }

  /// 只允许定位到有实际音频的整帧，沿用 C# 对末端 1/10 帧的舍入保护。
  int LastFrame() const {
    const double frame = std::floor(duration * kFps - .1);
    return int(std::clamp(frame, 0., double(std::numeric_limits<int>::max())));
  }

  /// 帧滑块与快捷键共用同一个读数，音频终点映射到最后可显示的帧。
  int FrameAt(double t) const {
    // 默认浮点舍入方式下，恰在半帧时和 C# Math.Round 一致，向偶数帧对齐。
    return int(std::clamp(std::nearbyint(std::max(0., t) * kFps), 0.,
                          double(LastFrame())));
  }

  /// 在最近的 60 Hz 整帧上加减步数，避免从视频或切镜的分数帧累积偏移。
  double StepFrame(double t, int direction) const {
    return std::clamp(double(FrameAt(t)) + direction, 0., double(LastFrame())) /
           kFps;
  }

  /// 书签按秒排序。相同 PCM 样本附近的重复点击只记一次。
  bool Mark(double t) {
    if (!std::isfinite(t) || t < 0 || t > duration)
      return false;
    const auto next = std::lower_bound(bookmarks.begin(), bookmarks.end(), t);
    if ((next != bookmarks.end() && *next - t < kSampleTolerance) ||
        (next != bookmarks.begin() && t - *std::prev(next) < kSampleTolerance))
      return false;
    bookmarks.insert(next, t);
    return true;
  }

  /// 循环区间左闭右开，至少容纳一帧；B 可以恰好是音频末尾。
  bool Valid() const {
    return a >= 0 && b <= duration && b - a >= 1. / kFps - 1.e-8;
  }

  /// 保留精确秒数，允许先设置任一端点。无效区间暂时关闭循环。
  void Range(double start, double end) {
    a = std::clamp(start, 0., duration);
    b = std::clamp(end, 0., duration);
    if (!Valid())
      loop = false;
  }

  /// 用户主动定位后立即重设游标，不回放跨过的暂停事件。
  void Reset(double t) { previous = t; }

  /// 连续播放时检查 (previous, now] 内每个切点，加载慢帧也不会跳过首个断点。
  std::optional<Stop> Poll(double now) {
    if (!std::isfinite(now))
      return {};
    if (now < previous && previous - now < kSampleTolerance)
      now = previous;
    const bool looping = loop && Valid();
    // 走到音频末尾时优先按播放器规则结束或循环，避免在结束后倒回去暂停。
    if ((cut || scene) && now < duration) {
      for (auto it = After(previous); it != events.end() && it->time <= now;
           ++it) {
        if (looping && it->time >= b)
          break;
        if (it->time < 0 || (looping && it->time < a))
          continue;
        if ((cut && it->kind == kCamera) || (scene && it->kind == kField)) {
          Reset(it->time);
          return Stop{it->time, true};
        }
      }
    }
    if (looping && (now >= b || now + kSampleTolerance < a)) {
      Reset(a);
      return Stop{a, false};
    }
    Reset(now);
    return {};
  }
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_DEBUG_DEBUG_TIMELINE_H_
