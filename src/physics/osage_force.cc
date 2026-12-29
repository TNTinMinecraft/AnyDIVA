#include <algorithm>
#include <cmath>
#include <numbers>

#include "physics/osage_motion.h"
#include "physics/step_units.h"

namespace anydiva::rig {
namespace {
// 4DDAD1 和 4DDB45 的第一个有效步已占 1/(duration+1)，零时长直接使用新值。
float Transition(float time, int duration, bool& advancing) {
  if (duration - time <= 1.e-6f)
    return 1.f;
  advancing = true;
  return (time + 1.f) / (duration + 1.f);
}

// 4DD875 的频率以 Hz 计，相位以半圈计。未识别的类型只应用静态偏置。
float Waveform(int wave, float time, float frequency, float phase) {
  constexpr float pi = std::numbers::pi_v<float>;
  const float angle =
      (time * (2.f * pi * (1.f / solver::kStepsPerSecond))) * frequency +
      pi * phase;
  if (wave == 1)
    return std::cos(angle);
  if (wave == 2)
    return std::sin(angle);
  return 0;
}
}  // namespace

OsageMotion::Effector OsageMotion::Playback::Get(int part) const {
  if (static_cast<unsigned>(part) >= channels.size())
    return {};
  const auto& own = channels[part].current;
  if (own.active)
    return own;

  // 4E1844 按组号递增写入。主组先覆盖以下子组，启用的子组稍后独立改写。
  // 只在查询时回退，避免把父组的世界向量写入子组的混合参考或下轮事件状态。
  switch (part) {
    case 4:  // SHORT_L
    case 6:  // APPEND_L
      return channels[0].current;
    case 5:  // SHORT_R
    case 7:  // APPEND_R
      return channels[1].current;
    case 9:  // WHITE_ONE_L
      return channels[3].current;
    default:
      return {};
  }
}

// 旧开始帧、两项过渡长度、m、q 均不参加匹配。原版逐项比较有限数，不加容差。
bool OsageMotion::Cue::SameSignal(const Cue& old) const {
  const auto same = [](Vec a, Vec b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
  };
  return value.space == old.value.space && wave == old.wave &&
         compensate_gravity == old.compensate_gravity &&
         same(value.force, old.value.force) && same(amplitude, old.amplitude) &&
         same(bias, old.bias) && frequency == old.frequency &&
         phase == old.phase;
}

void OsageMotion::Cue::Evaluate(Playback::Channel& channel,
                                const Spaces& spaces, float delta,
                                float frequency_scale) const {
  if (!value.active)
    return;
  const auto& previous = channel.previous;
  Effector out = value;
  const float wave_value =
      Waveform(wave, channel.phase_age, frequency * frequency_scale, phase);
  channel.phase_age += delta;
  auto component = [wave_value](float base, float amplitude, float bias) {
    return base + (base * amplitude) * (wave_value + bias);
  };
  Vec v{component(value.force.x, amplitude.x, bias.x),
        component(value.force.y, amplitude.y, bias.y),
        component(value.force.z, amplitude.z, bias.z)};
  // 4DD935 在腰骨空间额外交换 X/Z。重力补偿发生在世界空间，不能跟着头部一起翻转。
  if (out.space > 0 && static_cast<unsigned>(out.space) < spaces.size() &&
      spaces[out.space] != Mat{}) {
    if (out.space == 5)
      v = {-v.z, v.y, v.x};
    v = TransformVector(spaces[out.space], v);
  }
  if (compensate_gravity)
    v.y += solver::kGravity;

  // 4DDA7E…4DDB76 两路过渡共用年龄。都完成后冻结，只有波形时钟继续前进。
  bool advancing = false;
  const float t = Transition(channel.blend_age, duration, advancing);
  const float q = Transition(channel.blend_age, gain_duration, advancing);
  out.force = previous.force * (1.f - t) + v * t;
  out.strength = previous.strength * (1.f - t) + value.strength * t;
  out.gain = previous.gain * (1.f - q) + value.gain * q;
  channel.current = out;
  if (advancing)
    channel.blend_age += delta;
}

// 18FB6078 每次安装都保存当前输出。同批事件之间不求值，下一键继承的中间记录
// 是零向量和单位倍率，即使两条事件的开始帧不同。0x4B 使用独立的第十四个通道。
OsageMotion::Playback::Channel& OsageMotion::InstallDue(Playback& state,
                                                        std::size_t group,
                                                        float at,
                                                        bool wrapped) const {
  const auto& track = tracks_[group];
  auto& channel =
      group == kGroupCount ? state.gravity_override : state.channels[group];
  // 4C6E88 回绕只重建游标。若该组没有零帧事件，沿用上轮的当前记录。
  if (wrapped)
    channel.next = 0;
  while (channel.next < track.size() && track[channel.next].frame <= at) {
    const auto& cue = track[channel.next];
    if (!cue.value.active || cue.frame != 0 || !channel.installed ||
        !cue.SameSignal(track[channel.installed - 1])) {
      channel.phase_age = channel.blend_age =
          cue.value.active ? at - cue.frame : 0.f;
    }
    channel.previous = channel.current;
    channel.current = {cue.value.space, {}, 1.f, 1.f, cue.value.active};
    channel.installed = ++channel.next;
  }
  return channel;
}

// 4C6DB2 → 4F5BC0 → 18CBA17A/182 只重建游标和安装键。准备帧可能是末帧，
// 保留 frame = −1 表示尚未求值，避免首个零帧被普通回跳逻辑清空。
void OsageMotion::PrimeSequence(Playback& state, int previous_frame) const {
  state = {};
  if (motion_id_ < 0 || previous_frame < 0 || previous_frame > 65535)
    return;
  state.motion_id = motion_id_;
  for (std::size_t group = 0; group < tracks_.size(); ++group)
    if (!tracks_[group].empty())
      InstallDue(state, group, static_cast<float>(previous_frame), false);
}

void OsageMotion::Advance(Playback& state, double frame, const Spaces& spaces,
                          float delta, bool wrapped, int frames,
                          bool edit_loop) const {
  // 与 MOT 解码器使用相同的单精度局部帧号。不能让 DSC 的微秒量化把一个通道推迟一步。
  const float at = static_cast<float>(frame);
  if (state.motion_id != motion_id_ || (at < state.frame && !wrapped) ||
      !std::isfinite(at))
    state = {};
  if (motion_id_ < 0 || !std::isfinite(at))
    return;
  if (!std::isfinite(delta) || delta < 0)
    delta = 0;
  // 18BAEF0F…1A 的演员 +19D0 在模式 1 下等于 MOT 帧数减一。4DD83D…56
  // 只调整当前求值用的频率，原始键、相位偏置和两路过渡时钟保持不变。
  // 508440 在 77/91 派发后把当前演员模式设为 1，同样使用重复末帧前的周期。
  const bool periodic = Sequential() || edit_loop;
  const float frequency_scale = periodic && frames > 1 && frames <= 65535
                                    ? solver::kStepsPerSecond / (frames - 1)
                                    : 1.f;
  for (std::size_t group = 0; group < tracks_.size(); ++group) {
    const auto& track = tracks_[group];
    if (track.empty())
      continue;
    auto& channel = InstallDue(state, group, at, wrapped);
    if (channel.installed)
      track[channel.installed - 1].Evaluate(channel, spaces, delta,
                                            frequency_scale);
  }
  state.motion_id = motion_id_;
  state.frame = at;
}

OsageMotion::Effector OsageMotion::Sample(int group, double frame) const {
  const float at = static_cast<float>(frame);
  if (static_cast<unsigned>(group) >= kGroupCount || !std::isfinite(at))
    return {};
  static const Spaces kLocal{Identity(), Identity(), Identity(),
                             Identity(), Identity(), Identity()};
  // 离线连续采样只需计算每段最后一次有效输出。不同于直接从片段中段
  // 调用 Advance，此处假设此前每步都执行过，故打断过渡时能保留旧世界值。
  Playback state;
  for (std::size_t i = 0; i < kGroupCount; ++i) {
    auto& channel = state.channels[i];
    const auto& track = tracks_[i];
    for (std::size_t j = 0; j < track.size() && track[j].frame <= at; ++j) {
      const auto& cue = track[j];
      channel.previous = channel.current;
      channel.current = {};
      const float last = j + 1 < track.size() && track[j + 1].frame <= at
                             ? track[j + 1].frame - 1.f
                             : at;
      if (last < cue.frame)
        continue;
      channel.phase_age = channel.blend_age = last - cue.frame;
      cue.Evaluate(channel, kLocal, 0.f, 1.f);
    }
  }
  return state.Get(group);
}
}  // namespace anydiva::rig
