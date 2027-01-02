#include "media/audio_clock.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using anydiva::AudioOutputTiming;
using anydiva::ConsumedAudioTime;
using anydiva::EstimateAudioCursor;
using anydiva::kAudioBlockFrames;
using anydiva::ResolveAudioTiming;

void Require(bool ok) {
  if (!ok)
    throw std::runtime_error("Audio clock assertion failed");
}

/// 以固定块提交模拟正常播放和轻微硬件时钟漂移。设备仍是长期位置的基准。
void CheckRate(int rate, int fps, double speed, AudioOutputTiming output = {}) {
  const double block = ResolveAudioTiming(rate, output).Seconds();
  const double dt = 1. / fps;
  double previous = -1.;
  double residual = 0.;
  for (int i = 1; i <= 120 * fps; ++i) {
    const double device = -1. + std::floor(i * dt * speed / block) * block;
    const double now =
        EstimateAudioCursor(previous, device, dt, 180., rate, output);
    Require(now > previous && std::abs(now - device) <= block + 1.e-12);
    Require(now == EstimateAudioCursor(now, device, 0., 180., rate, output));
    residual += std::abs(now - previous - dt * speed);
    previous = now;
  }
  Require(residual / (120 * fps) < .0005);
}

/// 音轨为 44.1 kHz，设备每次提交 480 个 48 kHz 帧，单块为 10 ms。
void CheckDevicePeriod() {
  constexpr AudioOutputTiming output{48000, 480};
  Require(EstimateAudioCursor(2., 2., 3., 8., 44100, output) == 2.01);
  const auto resumed = EstimateAudioCursor(2., 5., .01, 8., 44100, output);
  Require(resumed >= 4.99 && resumed <= 5.01);
  const double fallback = double(kAudioBlockFrames) / 44100;
  Require(ResolveAudioTiming(44100, {0, 480}).Seconds() == fallback);
  Require(ResolveAudioTiming(44100, {48000, 0}).Seconds() == fallback);
}

/// 最后一块提交 480 帧，含 80 帧曲尾补零。先减队列，再决定能否结束。
void CheckSplitTail() {
  constexpr int rate = 48000, submitted = rate + 80;
  const auto position = ConsumedAudioTime(submitted, 4 * 480, rate, rate);
  Require(position == (rate - 400.) / rate);
  Require(EstimateAudioCursor(position, position, .02, 1., rate, {rate, 480}) <
          1.);
  Require(ConsumedAudioTime(submitted, 4 * 81, rate, rate) < 1.);
  Require(ConsumedAudioTime(submitted, 4 * 80, rate, rate) == 1.);
  Require(ConsumedAudioTime(submitted + 480, 4 * 480, rate, rate) == 1.);
  Require(ConsumedAudioTime(0, 4 * 480, rate, rate) == -.01);
}

/// 设备停顿时不持续漂移，重新提交后在一块内追上，显式定位可以回到曲首前。
void CheckBoundaries() {
  constexpr int kRate = 44100;
  const double block = double(kAudioBlockFrames) / kRate;
  const double stall = EstimateAudioCursor(2., 2., 3., 8., kRate);
  Require(stall == 2. + block);
  Require(stall == EstimateAudioCursor(stall, 1.99, .2, 8., kRate));
  const double resumed = EstimateAudioCursor(stall, 5., .01, 8., kRate);
  Require(resumed >= 5. - block && resumed <= 5. + block);
  Require(EstimateAudioCursor(-.25, -.25001, 0., 8., kRate) == -.25);
  Require(EstimateAudioCursor(7.993, 8., .001, 8., kRate) == 8.);
  Require(EstimateAudioCursor(8., 8., 3., 8., kRate) == 8.);
}
}  // namespace

int main() {
  for (int rate : {44100, 48000})
    for (int fps : {60, 120})
      for (double speed : {1., .999, 1.001}) {
        CheckRate(rate, fps, speed);
        CheckRate(rate, fps, speed, {48000, 480});
      }
  CheckDevicePeriod();
  CheckSplitTail();
  CheckBoundaries();
  std::cout << "Audio device clock tests passed\n";
}
