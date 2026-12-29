#ifndef ANYDIVA_SRC_ANIMATION_AUTO_BLINK_H_
#define ANYDIVA_SRC_ANIMATION_AUTO_BLINK_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <random>
#include <vector>

#include "resources/dsc.h"

namespace anydiva::mot {

// 509AA0 测试的是禁止位。未写入 56 时默认允许，仍须有睁眼和可眨眼的表情。
struct BlinkGate {
  bool enabled{true}, open{}, eligible{};
  float timer{};

  // 509B40/509B50 只改使能。手动眼睑或表情重置计时，周期是否重发另判。
  bool ChangeGate(const FaceCue& cue, bool permits) {
    if (cue.command == 56) {
      enabled = cue.index != 0;
      return false;
    }
    timer = 0;
    if (cue.command == 18)
      open = cue.index == 2 || (cue.index == 3 && cue.weight == 0);
    else
      eligible = permits;
    return true;
  }

  // 509AB7–509AEC 每次合格更新只读一个高 24 位样本。step 是本拍经过的
  // 60 Hz 帧数，不能按整数帧拆成多抽。实播普通速度下 A+1C 的倍率为 1。
  bool Trigger(std::mt19937& stream, float step) {
    if (!enabled || !open || !eligible)
      return false;
    const float sample = float(stream() >> 8) * (1.f / 16777216.f);
    timer += (sample * (1.f / 30.f)) * step;
    if (timer < 5.f)
      return false;
    timer = 0;
    return true;
  }
};

// 自动闭合与重新睁开各用 3 帧。509A76 的睁眼先于 56 的禁止位检查。
// 两个阶段均从 1/4 开始，先显示本拍权重再推进，越过终点保留完整端点一拍。
struct BlinkCycle {
  enum class Phase { kIdle, kClosing, kOpening };
  Phase phase{};
  float elapsed{};

  /// 返回双眼闭合量，0 为完全睁开，1 为完全闭合。
  float Step(float step) {
    if (phase == Phase::kIdle)
      return 0;
    const float fraction = std::min(1.f, (elapsed + 1.f) * .25f);
    const bool closing = phase == Phase::kClosing;
    if (elapsed >= 3.f) {
      phase = closing ? Phase::kOpening : Phase::kIdle;
      elapsed = 0;
    } else {
      elapsed += step;
    }
    return closing ? fraction : 1.f - fraction;
  }
};

// 每个播放器独立重放同一份六槽事件和 MT[1]，使求值顺序、后台装配或
// 其他播放器的历史补算不改变本角色的结果。只在主姿态实播时推进。
class RuntimeBlinks {
 public:
  /// 保存必要字段，不借用加载时的时间轴或角色指针。
  void Add(const FaceCue& cue, bool permits) {
    if (static_cast<unsigned>(cue.performer) < actors_.size())
      keys_.push_back({cue, permits});
  }

  /// 仅记录本地可复现的流起点。原程序进入歌曲前的随机消耗不在 ROM 内。
  void Bind(unsigned seed, int slot, double end,
            bool open_on_expression = false) {
    keys_.clear();
    seed_ = seed;
    slot_ = slot;
    open_on_expression_ = open_on_expression;
    end_ = end;
    Reset();
  }

  /// 预排和实播使用同一求值器。只保存闭合量变化的拍，回跳不读写实播游标。
  template <class Emit>
  void Schedule(Emit emit) {
    if (keys_.empty())
      return;
    std::stable_sort(
        keys_.begin(), keys_.end(),
        [](const Key& a, const Key& b) { return a.cue.time < b.cue.time; });
    for (double tick = std::ceil(keys_.front().cue.time * 60.);
         tick / 60. < end_; ++tick) {
      const float previous = value_;
      Advance(tick / 60., 1.f);
      if (value_ != previous)
        emit(tick / 60., value_);
    }
    Reset();
  }

  /// 清除时钟、状态和读游标，避免重播沿用上次的半闭眼。
  void Reset() {
    stream_.seed(seed_);
    actors_ = {};
    next_ = 0;
    time_.reset();
    value_ = 0;
  }

  /// 实际派发间隔为正时调用。重复绘制不消耗随机数，首次定位缺失的历史
  /// 按 60 Hz 重建。眼睑手动轨另由姿态层读取，不能被这一步回写。
  float At(double seconds, float step) {
    if (time_ && *time_ > seconds)
      Reset();
    if (keys_.empty() || seconds < keys_.front().cue.time || seconds >= end_)
      return 0;
    if (time_ && *time_ == seconds)
      return value_;
    if (!time_) {
      for (double tick = std::ceil(keys_.front().cue.time * 60.);
           (tick + 1.) / 60. <= seconds; ++tick)
        Advance(tick / 60., 1.f);
    }
    Advance(seconds, step);
    time_ = seconds;
    return value_;
  }

 private:
  struct Key {
    FaceCue cue;
    bool permits;
  };

  struct Actor : BlinkGate {
    BlinkCycle cycle;
    std::optional<float> lids, face;

    // 5074C0 用模式位决定新表情是否重发睁眼。编辑模式保留手动眼睑；
    // 处于自动开合时，5074D9–5074FB 会从当前方向重新派发三帧过渡。
    void Change(const Key& key, bool open_on_expression) {
      if (!ChangeGate(key.cue, key.permits))
        return;
      if (key.cue.command != 18) {
        if (!open_on_expression && cycle.phase != BlinkCycle::Phase::kIdle) {
          cycle.elapsed = 0;
          return;
        }
        if (open_on_expression) {
          open = true;
          lids.reset();
        }
      }
      cycle = {};
      auto& delay = key.cue.command == 18 ? lids : face;
      const float span = static_cast<float>(key.cue.BlendSeconds() * 60.);
      if (span > 0)
        delay = span;
      else
        delay.reset();
    }

    // 手动过渡达到终点的那一拍仍属于作者，自下一拍起才恢复自动计时。
    static void AdvanceDelay(std::optional<float>& delay, float step) {
      if (!delay)
        return;
      if (*delay > 0)
        *delay -= step;
      else
        delay.reset();
    }

    // 过渡期间只推进两条手动轨，禁止位不打断已派发的闭眼。
    float Step(float step, std::mt19937& stream) {
      if (lids || face) {
        AdvanceDelay(lids, step);
        AdvanceDelay(face, step);
        return 0;
      }
      if (cycle.phase == BlinkCycle::Phase::kIdle && Trigger(stream, step))
        cycle.phase = BlinkCycle::Phase::kClosing;
      return cycle.Step(step);
    }
  };

  // 4CC680(1) 是共享流。DSC 同一拍先按原顺序写状态，再按角色槽号抽样。
  void Advance(double seconds, float step) {
    while (next_ < keys_.size() && keys_[next_].cue.time <= seconds) {
      const auto& key = keys_[next_++];
      actors_[key.cue.performer].Change(key, open_on_expression_);
    }
    for (int i = 0; i < int(actors_.size()); ++i) {
      float blink = actors_[i].Step(step, stream_);
      if (i == slot_)
        value_ = blink;
    }
  }

  unsigned seed_{};
  int slot_{};
  bool open_on_expression_{};
  double end_{};
  std::vector<Key> keys_;
  std::size_t next_{};
  std::mt19937 stream_;
  std::array<Actor, 6> actors_{};
  std::optional<double> time_;
  float value_{};
};

}  // namespace anydiva::mot

#endif  // ANYDIVA_SRC_ANIMATION_AUTO_BLINK_H_
