#include "debug/frame_rate.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using anydiva::FrameRate;

void Expect(float actual, float expected, const char* reason) {
  if (!std::isfinite(actual) || std::abs(actual - expected) > .001f)
    throw std::runtime_error(reason);
}

void CheckSampling() {
  FrameRate rate;
  Expect(rate.Fps(), 0, "Empty frame history");
  rate.Push(30);
  rate.Push(10);
  Expect(rate.Fps(), 50, "FPS must use total elapsed time");
  for (int i = 0; i < 97; ++i)
    rate.Push(10);
  rate.Push(0);
  rate.Push(-1);
  rate.Push(std::numeric_limits<float>::quiet_NaN());
  rate.Push(std::numeric_limits<float>::infinity());
  Expect(rate.Fps(), 100, "Old or invalid interval entered recent FPS");
  Expect(rate.Low(), 0, "Low must wait for 100 valid intervals");
  rate.Push(50);
  Expect(rate.Low(), 1000.f / 50, "Slowest of 100");
  rate.Push(10);
  Expect(rate.Low(), 1000.f / 40, "Slowest two of 101");
  Expect(rate.Fps(), 60000.f / 640, "Low reordered recent samples");
}

void CheckRollover() {
  FrameRate rate;
  rate.Push(70);
  for (int i = 0; i < 599; ++i)
    rate.Push(10);
  Expect(rate.Low(), 50, "Slowest six of 600");
  rate.Push(10);
  Expect(rate.Low(), 100, "Expired outlier still in low FPS");
  rate.Push(20);
  Expect(rate.Fps(), 60000.f / 610, "Recent samples across ring boundary");
  for (int i = 1; i < 60; ++i)
    rate.Push(20);
  Expect(rate.Fps(), 50, "Recent window must exclude the 61st frame");
  Expect(rate.Low(), 50, "Repeated long frames must count separately");
  rate.Clear();
  Expect(rate.Fps(), 0, "Reset retained recent samples");
  Expect(rate.Low(), 0, "Reset retained long frames");
  rate.Push(8);
  Expect(rate.Fps(), 125, "New playback inherited old samples");
}
}  // namespace

int main() try {
  CheckSampling();
  CheckRollover();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
