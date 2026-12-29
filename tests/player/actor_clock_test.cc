#include "player/actor_clock.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>

#include "player/camera_timer.h"

namespace {
using anydiva::player::ActorClock;
using namespace std::chrono_literals;

/// 检查一次主画面更新的计时。运行时倍率必须来自音频秒差，不能受墙钟影响。
void Expect(float observed, float expected) {
  if (std::abs(observed - expected) > 1.e-4f) {
    std::cerr << "observed=" << observed << " expected=" << expected << '\n';
    throw std::runtime_error("Actor clock dispatched an unexpected step");
  }
}

/// 模拟重复取景、暂停后恢复、暂停前的最终音轨采样和不均匀墙钟间隔。
void Interactive() {
  ActorClock clock;
  const auto start = ActorClock::Clock::time_point{};
  clock.Begin(1., true, 0., start);
  Expect(clock.Ratio(1.), 0.f);
  clock.Begin(1.01, true, 0., start + 25000us);
  Expect(clock.Ratio(1.01), .6f);
  Expect(clock.Ratio(.98), 0.f);
  clock.Begin(1.01, true, 0., start + 26000us);
  Expect(clock.Ratio(1.01), 0.f);
  clock.Begin(1.02, false, 0., start + 30000us);
  Expect(clock.Ratio(1.02), .6f);
  clock.Reset();
  clock.Begin(1.02, false, 0., start + 5s);
  Expect(clock.Ratio(1.02), 0.f);
  clock.Begin(1.03, true, 0., start + 6s);
  Expect(clock.Ratio(1.03), .6f);
  clock.Begin(1.031, true, 0., start + 6s + 5us);
  Expect(clock.Ratio(1.031), .06f);
  clock.Reset(true);
  clock.Begin(120., true, 0., start + 7s);
  Expect(clock.Ratio(120.), 0.f);
  clock.Begin(0., true, 0., start + 8s);
  Expect(clock.Ratio(0.), 0.f);
}

/// 墙钟交替 14/20 ms，但音频每次稳定前进 1/60 秒时，倍率必须保持 1。
void WallClockJitter() {
  ActorClock clock;
  const auto start = ActorClock::Clock::time_point{};
  clock.Begin(10., true, 0., start);
  clock.Begin(10. + 1. / 60., true, 0., start + 14ms);
  Expect(clock.Ratio(10. + 1. / 60.), 1.f);
  clock.Begin(10. + 2. / 60., true, 0., start + 34ms);
  Expect(clock.Ratio(10. + 2. / 60.), 1.f);
  clock.Begin(10. + 3. / 60., true, 0., start + 48ms);
  Expect(clock.Ratio(10. + 3. / 60.), 1.f);
  // 音频游标重复时不能推进物理，即使渲染线程已经过了 30 ms。
  clock.Begin(10. + 3. / 60., true, 0., start + 80ms);
  Expect(clock.Ratio(10. + 3. / 60.), 0.f);
}

/// 对比一次长拍与中间多次呈现却漏采演员的差别。验证挂起保护与原始倍率回放。
void StallsAndHistory() {
  ActorClock clock;
  clock.Begin(10., true, 0.);
  clock.Begin(10.1, true, 0.);
  int calls = 0;
  auto step = [&](double time, float ratio) {
    ++calls;
    Expect(float(time - 10.), calls / 60.f);
    Expect(ratio, 1.f);
  };
  Expect(clock.AdvancePose(10., step), 6.f);
  if (calls)
    throw std::runtime_error("Split an adjacent live presentation");
  ActorClock hidden;
  for (int i = 0; i <= 6; ++i)
    hidden.Begin(10. + i / 60., true, 0.);
  Expect(hidden.AdvancePose(10., step), 1.f);
  if (calls != 5 || clock.IsCurrent(10.08))
    throw std::runtime_error("Incomplete actor clock or historical capture");
  clock.Begin(10.09, true, 0.);
  if (clock.Time() != 10.1 || !clock.IsCurrent(10.1))
    throw std::runtime_error("Small rewind escaped to the camera");
  clock.Reset(true);
  clock.BeginMeasured(10.09, 2.937f);
  Expect(clock.Ratio(10.09), 2.937f);
  clock.BeginMeasured(10.09, 2.937f);
  Expect(clock.Ratio(10.09), 0.f);
  clock.BeginMeasured(10.19, 5.9f);
  Expect(clock.AdvancePose(10.09, step), 5.9f);
  if (calls != 5)
    throw std::runtime_error("Split measured presentation");
  ActorClock observed;
  observed.Begin(0., true, 0.);
  double t = 0;
  for (double m : {4.005, 4.44402, 9.06284656, 12.76008, 14.9157}) {
    double previous = t;
    t += m / 60.;
    observed.Begin(t, true, 0.);
    Expect(observed.AdvancePose(previous, step), static_cast<float>(m));
  }
  if (calls != 5)
    throw std::runtime_error("Unexpected intermediate updates");
  observed.Begin(t + .5, true, 0.);
  int catchup = 0;
  Expect(observed.AdvancePose(t, [&](double, float) { ++catchup; }), 1.f);
  if (catchup != 29)
    throw std::runtime_error("Long suspension was not recovered");
  clock.Begin(16., true, 0.);
  Expect(clock.AdvancePose(10.19, step), 0.f);
}

/// 连续抽帧只按给定的更新频率推进，单点抽帧与预热不推进实时状态。
void Offline() {
  ActorClock clock;
  clock.Begin(50., false, 30.);
  Expect(clock.Ratio(50.), 0.f);
  clock.Begin(50.03, false, 30.);
  Expect(clock.Ratio(50.03), 2.f);
  clock.Begin(50.04, false, 120.);
  Expect(clock.Ratio(50.04), .5f);
  clock.Begin(52., false, 0.);
  Expect(clock.Ratio(52.), 0.f);
  clock.Reset(true);
  clock.BeginRecorded(8.);
  Expect(clock.Ratio(8.), 0.f);
  clock.BeginRecorded(8.025);
  Expect(clock.Ratio(8.025), 1.5f);
  clock.BeginRecorded(8.025);
  Expect(clock.Ratio(8.025), 0.f);
  clock.BeginRecorded(8.075);
  Expect(clock.Ratio(8.075), 3.f);
}

/// 摄像机仅消费正常播放的单拍时长，定位、停顿、刷新不能泄漏到后续积分。
void CameraTiming() {
  using anydiva::player::CameraTimer;
  CameraTimer timer;
  const auto t = CameraTimer::Clock::time_point{};
  Expect(timer.Sample(1., true, t), 0.f);
  Expect(timer.Sample(1.017, true, t + 16453900ns), .016453f);
  Expect(timer.Sample(1.017, true, t + 17ms), 0.f);
  Expect(timer.Sample(1.017, false, t + 18ms), 0.f);
  Expect(timer.Sample(1.019, true, t + 10s), 0.f);
  Expect(timer.Sample(1.04, true, t + 11s), 0.f);
  Expect(timer.Sample(.5, true, t + 12s), 0.f);
  timer.Reset();
  Expect(timer.Sample(.55, true, t + 12s + 48ms), 0.f);

  // 重复读到同一个音频块时保留计时原点。真正的长等待由时钟偏差保护。
  timer.Reset();
  Expect(timer.Sample(2., true, t), 0.f);
  Expect(timer.Sample(2., true, t + 16ms), 0.f);
  Expect(timer.Sample(2.032, true, t + 32ms), .032f);
  Expect(timer.Sample(2.032, true, t + 1s), 0.f);
  Expect(timer.Sample(2.048, true, t + 1016ms), 0.f);
  Expect(timer.Sample(2.064, true, t + 1032ms), .016f);
}
}  // namespace

int main() {
  try {
    Interactive();
    WallClockJitter();
    CameraTiming();
    Offline();
    StallsAndHistory();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
