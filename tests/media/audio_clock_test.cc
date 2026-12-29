#include "media/audio_clock.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using anydiva::EstimateAudioCursor;
using anydiva::kAudioBlockFrames;

void Require(bool ok) {
  if (!ok)
    throw std::runtime_error("Audio clock assertion failed");
}

/// 以固定块提交模拟正常播放和轻微硬件时钟漂移。设备仍是长期位置的基准。
void CheckRate(int rate, int fps, double speed) {
  const double block = double(kAudioBlockFrames) / rate;
  const double dt = 1. / fps;
  double previous = -1.;
  double residual = 0.;
  for (int i = 1; i <= 120 * fps; ++i) {
    const double device = -1. + std::floor(i * dt * speed / block) * block;
    const double now = EstimateAudioCursor(previous, device, dt, 180., rate);
    Require(now > previous && std::abs(now - device) <= block + 1.e-12);
    Require(now == EstimateAudioCursor(now, device, 0., 180., rate));
    residual += std::abs(now - previous - dt * speed);
    previous = now;
  }
  Require(residual / (120 * fps) < .0005);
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
      for (double speed : {1., .999, 1.001})
        CheckRate(rate, fps, speed);
  CheckBoundaries();
  std::cout << "Audio device clock tests passed\n";
}
