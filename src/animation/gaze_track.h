#ifndef ANYDIVA_SRC_ANIMATION_GAZE_TRACK_H_
#define ANYDIVA_SRC_ANIMATION_GAZE_TRACK_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>
#include <vector>

#include "animation/motion_internal.h"
#include "animation/rig_math.h"

namespace anydiva::mot {

/// 21、41、79 共用的眼球和高光轨道。片段只从公共库装载一次，扫视保留曲线，
/// 同步片段复用主动作局部帧，不把二者烘成首尾姿态。
class GazeTrack {
 public:
  static constexpr std::array<int, 4> kControls{17, 19, 21, 23};

  struct Sample {
    std::array<Vec, 4> angles{};
    float live = 1;
    float sync = 0;

    /// 活动权重为零时保留主动作的原始旋转矩阵，避免多一次欧拉角来回转换。
    bool Active() const { return live < 1; }

    /// 合并当前主姿态的眼球旋转，保留被打断的过渡中尚未淡出的原动作分量。
    Vec At(int index, Vec base) const { return angles[index] + base * live; }
  };

  /// 253164/25319A 以片段总帧数除以指定时间。反向从末帧开始，零时长用原速。
  void Sweep(double time, ClipPtr clip, int milliseconds, bool reverse) {
    Key key{};
    key.time = time;
    if (clip) {
      const float duration = milliseconds * .001f;
      const float speed = duration > 0 ? clip->frames / 60.f / duration : 1.f;
      key.speed = reverse ? -speed : speed;
      key.sweep = std::move(clip);
    }
    keys_.push_back(std::move(key));
  }

  /// 普通预设按权重取一帧。251502 仅为 224 槽置同步位，4F70AA 每步读取主帧。
  void Preset(const Skeleton& bank, const FaceCue& cue, ClipPtr clip,
              bool sync) {
    Key key{};
    key.time = cue.time;
    key.duration = cue.milliseconds * .001;
    if (key.duration > 0)
      key.from = Current(bank, cue.time);
    if (clip) {
      if (sync) {
        synced_ = std::move(clip);
        key.to.live = 0;
        key.to.sync = 1;
      } else {
        key.to = ReadClip(bank, *clip, cue.weight * .001f * (clip->frames - 1));
      }
    }
    keys_.push_back(std::move(key));
  }

  /// 主动作可能在相同歌曲时间被跳转或重新选段，因此在实际采样时才读取同步片段。
  Sample At(const Skeleton& bank, double seconds, double main_frame) const {
    Sample result = Current(bank, seconds);
    if (result.sync > 0 && synced_) {
      const auto sync = ReadClip(bank, *synced_, main_frame);
      for (std::size_t i = 0; i < kControls.size(); ++i)
        result.angles[i] += sync.angles[i] * result.sync;
    }
    return result;
  }

 private:
  struct Key {
    double time{}, duration{};
    Sample from, to;
    ClipPtr sweep;
    float speed{};
  };

  /// 只提取四个控制，避免公共片段附带的其他通道覆盖眼睑和头部。
  static Sample ReadClip(const Skeleton& bank, const Clip& clip, double frame) {
    Values values;
    clip.Sample(frame, values);
    Sample sample;
    sample.live = 0;
    for (std::size_t i = 0; i < kControls.size(); ++i)
      sample.angles[i] = Read(values, bank.controls[kControls[i]].offset);
    return sample;
  }

  /// 保留同步和底层权重。扫视被新预设打断时取打断处的真实曲线值。
  Sample Current(const Skeleton& bank, double time) const {
    auto next = std::upper_bound(
        keys_.begin(), keys_.end(), time,
        [](double at, const Key& key) { return at < key.time; });
    if (next == keys_.begin())
      return {};
    const auto& key = *std::prev(next);
    const double elapsed = time - key.time;
    if (key.sweep) {
      const double first = key.speed < 0 ? key.sweep->frames - 1 : 0;
      return ReadClip(bank, *key.sweep, first + elapsed * 60 * key.speed);
    }
    if (elapsed >= key.duration)
      return key.to;
    const float t = static_cast<float>(elapsed / key.duration);
    Sample result;
    result.live = key.from.live * (1 - t) + key.to.live * t;
    result.sync = key.from.sync * (1 - t) + key.to.sync * t;
    for (std::size_t i = 0; i < kControls.size(); ++i)
      result.angles[i] = rig::Lerp(key.from.angles[i], key.to.angles[i], t);
    return result;
  }

  std::vector<Key> keys_;
  ClipPtr synced_;
};

}  // namespace anydiva::mot

#endif  // ANYDIVA_SRC_ANIMATION_GAZE_TRACK_H_
