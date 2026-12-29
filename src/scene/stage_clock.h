#ifndef ANYDIVA_SRC_SCENE_STAGE_CLOCK_H_
#define ANYDIVA_SRC_SCENE_STAGE_CLOCK_H_

#include <cstddef>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

namespace anydiva {

class ChartTimeline;

/// 用 DSC 的时间精度对齐绝对帧。连续播放从定位时刻的同一帧开始。
double StageFrameAt(double seconds, double origin);

/// 一部分移植场次用 -1 保留同一个实例，同时用 UID 的独立 LOOP 字段标记片段循环。
/// 对明确给出长度的循环片段复用 -2 语义。切场续播，离场后重新起播。
/// upper_uid 来自注册表，已转大写。不能用归档内残留的旧文件名推断播放方式。
constexpr int StagePlaybackMode(int mode, std::string_view upper_uid,
                                double frames) {
  if (mode != -1 || !(frames > 1.))
    return mode;
  const bool loop = upper_uid == "LOOP" || upper_uid.starts_with("LOOP_") ||
                    upper_uid.ends_with("_LOOP") ||
                    upper_uid.find("_LOOP_") != std::string_view::npos;
  return loop ? -2 : mode;
}

/// A3DA 新实例从第一次实际派发的画面起播。按脚本事件存储派发时刻，
/// 同一 UID 跨场次续播、舞台重载或后台预取都不能另起一套时钟。
class StageClock {
 public:
  /// 只由主视口推进。首次定位不猜测历史，暂停重绘不重复派发。
  /// measured_step 是实测倍率，单位为 60 Hz 帧。普通播放沿用音频秒差。
  void Advance(const ChartTimeline& timeline, double seconds,
               float measured_step = 0);

  /// 返回起播原点。当前画面按派发后的实测步长修正，历史取景不使用未来增量。
  double Start(double cue, double seconds) const {
    const auto it = starts_.find(cue);
    if (it == starts_.end() || it->second.time > seconds)
      return cue;
    const auto& start = it->second;
    return start.time + (seconds == previous_ ? start.error - error_ : 0.);
  }

  /// 同一条时间线内定位。保留已经连续播放的步长，拖动产生的孤立采样不记入历史。
  void Seek() noexcept;

  /// 换曲、切分支或独立抽帧时清空全部历史，不让另一条时间线的步长参与定位。
  void Reset() noexcept {
    Seek();
    ticks_.clear();
    history_.clear();
  }

 private:
  friend class StageLoop;

  struct Tick {
    double time;
    float step;  // 从前一拍到本拍的增量。零表示一段新观测的起点。
  };

  /// 定位后第一次 Advance 才合并历史，保持 Seek 不分配内存。
  void Remember();

  std::vector<Tick> ticks_;
  std::vector<Tick> history_;
  std::size_t revision_ = 0;
  std::optional<double> previous_;
  // 实测积分与脚本秒差的累计偏差。仅为每个场次保留一次快照。
  double error_ = 0.;

  struct Origin {
    double time;
    double error;
  };

  std::map<double, Origin> starts_;
};

/// 同一 UID 的连续 -1/LOOP 片段按实测步长逐拍积分。上限在回绕前应用，
/// 截断的进度不能在切场后追回。每层只保留自己最后一次采样的游标。
class StageLoop {
 public:
  /// 在把原始模式折叠为普通循环前调用。按事件次序保留同场重申和离场重入。
  void Bind(const ChartTimeline& timeline, const std::map<int, int>& modes,
            std::string_view upper_uid, double frames);

  /// 主视口定位优先重放本会话观测，缺失区间按 60 Hz 估算。历史取景不移动游标。
  std::optional<double> Frame(const StageClock& clock, double origin,
                              double seconds) const;

 private:
  struct Cue {
    double time;
    float limit;
    bool inherited_loop;
  };

  struct Cursor {
    const StageClock* clock;
    std::size_t revision;
    double origin;
    std::size_t next;
    std::size_t cue;
    float frame;
  };

  /// 先派发场次，再按本拍增量推进并应用帧上限，最后回绕到片段内。
  bool Step(Cursor& c, double time, float step) const;
  /// 补演没有采样的区间，终点允许落在两个常规显示帧之间。
  bool Fill(Cursor& c, std::optional<double> from, double to) const;
  /// 只重放定位点以前的记录，避免读取当前时刻之后的倍率。
  bool Restore(Cursor& c, double to) const;

  float length_ = 0;
  double music_start_ = 0;
  std::vector<Cue> cues_;
  mutable std::optional<Cursor> cursor_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_STAGE_CLOCK_H_
