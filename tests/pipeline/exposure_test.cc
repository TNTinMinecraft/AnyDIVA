#include "pipeline/exposure.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "pipeline/face_probe.h"

namespace {
using anydiva::pipeline_detail::ExposureView;

// 用 CPU 模拟 fs_expose 的槽位变更。生产端只提供节拍与硬切决定，
// 实际的遮挡、写指针和时间序号由 GPU 回读测试另行核对。
struct ExposureHistory : anydiva::pipeline_detail::ExposureHistory {
  static constexpr int kHold = kWidth;
  static constexpr int kSeed = -1;
  int next = 0;
  std::array<double, kWidth> timestamps{};

  int Advance(double seconds, const ExposureView& camera, int hz = 0,
              bool occluded = false, unsigned meter_event = 0) {
    const auto action = Schedule(seconds, camera, hz, meter_event);
    if (action == Action::kSeed) {
      next = restart_seed ? 0 : (next + 1) % kWidth;
      timestamps.fill(seconds);
      return kSeed;
    }
    if (action == Action::kHold || occluded)
      return kHold;
    const int slot = next;
    next = (slot + 1) % kWidth;
    timestamps[slot] = seconds;
    return slot;
  }
};

// 在 Release 模式下也要验证重测边界，避免暂停漂移和切镜继承上一镜头。
void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 复核两个原版内部分辨率、临界尺寸、奇数输入和预缩上限。
void TestBrightnessPlan() {
  using anydiva::pipeline_detail::PlanBrightness;
  using anydiva::pipeline_detail::NeedsBloom;
  Check(!NeedsBloom(false, true, 1, {1, 1, 1}) &&
            !NeedsBloom(true, false, 0, {1, 1, 1}) &&
            !NeedsBloom(true, false, 1, {0, -1, 0}) &&
            NeedsBloom(true, false, 1, {0, 0, .001f}) &&
            NeedsBloom(true, true, 0, {}),
        "Bloom filtering did not follow effective RGB gain or preview");
  for (bool toon : {false, true}) {
    const int factor = toon ? 2 : 1;
    const auto hd = PlanBrightness(1920, 1088, toon);
    Check(hd.count == 1 && hd.levels[0].width == 960 / factor &&
              hd.levels[0].height == 544 / factor && hd.pitch == 1.f / factor,
          "1088p bright pass input");
    const auto large = PlanBrightness(2560, 1440, toon);
    Check(large.count == 2 && large.levels[0].pitch == 1.f / factor &&
              large.levels[1].pitch == 1 && large.pitch == 1 &&
              large.levels[1].width == 640 / factor,
          "1440p second reduction");
    const auto odd = PlanBrightness(1025, 577, toon);
    Check(PlanBrightness(1024, 576, toon).count == 0 && odd.count == 1 &&
              odd.levels[0].width == 513 / factor &&
              odd.levels[0].height == 289 / factor &&
              PlanBrightness(8192, 4608, toon).count == 3,
          "brightness plan boundaries");
  }
}

// 原版 MM 采样点的 Y 方向在上下原点后端相反，纵向间距和权重不变。
void TestFaceMeter() {
  using anydiva::pipeline_detail::FaceMeter;
  const auto a = FaceMeter(0, 0, 1, 1, .9f, -1);
  const auto b = FaceMeter(0, 0, 1, 1, .9f, 1);
  Check(std::abs(a[1] + b[1] - 1) < 1e-6f && a[1] < .5f &&
            std::abs(a[2] - .05f / 3.4f) < 1e-6f && a[2] == b[2] &&
            std::abs(a[3] - 1.28f) < 1e-6f,
        "spot projection");
  Check(FaceMeter(1, 0, 1, 1, 1, 1)[3] == 0 &&
            FaceMeter(0, 0, -1, 1, 1, 1)[3] == 0 &&
            FaceMeter(0, 0, 1, 1, -1, 1)[3] == 0,
        "hidden head");
  Check(FaceMeter(0, 0, 4, 1, 1, 1)[3] == 0 &&
            FaceMeter(0, 0, .05f, 1, 1, 1)[3] == 0 &&
            FaceMeter(.95f, 0, 1, 1, 1, 1)[3] < a[3],
        "spot falloff");
}

// 7 mm 方片以像素中心为准。纹理原点和 NDC 范围彼此独立，
// 两种深度源都必须在同一组像素上比较。
void TestFaceProbeProjection() {
  using anydiva::pipeline_detail::FaceProbeRect;
  using anydiva::pipeline_detail::ProjectFaceProbe;
  using V = std::array<float, 4>;
  const auto upper =
      ProjectFaceProbe({0, .5f, .25f, 1}, 1, 2, 1920, 1088, false, -1);
  const auto lower =
      ProjectFaceProbe({0, .5f, -.5f, 1}, 1, 2, 1920, 1088, true, 1);
  Check(upper.bounds == V{957, 268, 963, 276} &&
            lower.bounds == V{957, 812, 963, 820},
        "probe footprint or texture origin");
  Check(upper.info == V{.25f, 1, 1, 0} && upper.info == lower.info,
        "probe reversed depth conversion");
  const auto half = ProjectFaceProbe({0, 0, 1, 2}, 1, 2, 1920, 1088, false, 1);
  Check(half.bounds == V{958, 542, 962, 546} && half.info == V{.5f, 2, 1, 0},
        "probe size and aux depth must use perspective w");
  const auto corner =
      ProjectFaceProbe({-1, -1, 1, 1}, 1, 1, 1024, 1024, false, -1);
  Check(corner.bounds == V{0, 1022, 2, 1024} && corner.info[0] == 1,
        "probe straddling texture boundary");
  const auto beyond =
      ProjectFaceProbe({1.001f, 0, -1, 1}, 1, 1, 1024, 1024, true, 1);
  Check(beyond.bounds == V{1023, 510, 1024, 514} && beyond.info[0] == 0,
        "partially visible probe at far plane");
  // 同样的极小方片在偶数宽高时位于像素之间，奇数宽高时覆盖中心。
  Check(ProjectFaceProbe({0, 0, 1, 100}, 1, 1, 101, 101, false, 1).bounds ==
            V{50, 50, 51, 51},
        "subpixel probe at pixel center");
  Check(FaceProbeRect{}.info[2] == 0, "absent actor submitted a probe");
  for (const V& clip : {V{0, 0, 1, 100}, V{0, 0, 0, 0}, V{0, 0, 0, -1},
                        V{1.1f, 0, 1, 1}, V{0, 0, -.1f, 1}, V{0, 0, 1.1f, 1},
                        V{std::numeric_limits<float>::infinity(), 0, 0, 1}}) {
    const auto hidden = ProjectFaceProbe(clip, 1, 1, 1920, 1088, false, -1);
    Check(hidden.bounds == V{} && hidden.info[2] == 1,
          "clipped probe must be submitted without any visible pixel");
  }
}

// 原版 p02 FT/MM 的 sun_no_textured 查询分别是 draw 113 和 87。
// 从 VS b0 的末列取裁剪坐标，横纵缩放由同一矩阵的方片基向量反推。
void TestCapturedFaceProbe() {
  using anydiva::pipeline_detail::ProjectFaceProbe;
  using V = std::array<float, 4>;
  const auto ft =
      ProjectFaceProbe({.17982081f, -.48436308f, .009996782f, 1.94108617f},
                       1.944537f, 3.456955f, 1920, 1088, false, -1);
  const auto mm =
      ProjectFaceProbe({.18387283f, -.47817063f, .009996768f, 1.94970167f},
                       1.944537f, 3.456956f, 1920, 1088, false, -1);
  Check(ft.bounds == V{1046, 676, 1052, 683} &&
            mm.bounds == V{1047, 674, 1054, 681} &&
            std::abs(ft.info[0] - .005150097f) < 1.e-8f,
        "captured occlusion quad disagrees with its pixel footprint");
}

void TestCuts() {
  const ExposureView start{1, {0, 0, 0}, {0, 0, 1}};
  ExposureView next{2, {.39f, 0, 0}, {.39f, 0, 1}};
  Check(!next.BreaksContinuity(start),
        "short edit must keep the previous exposure");
  next.eye[0] = next.target[0] = .4f;
  Check(next.BreaksContinuity(start), "threshold must reset");
  next.cue = 1;
  Check(!next.BreaksContinuity(start), "continuous tracking is not a cut");
  next = {2, {0, 0, 0}, {1, 0, .1f}};
  Check(next.BreaksContinuity(start), "rotated cut retained old luminance");
  next = {2, {.3f, 0, 0}, {1.3f, 0, 1}};
  Check(next.BreaksContinuity(start),
        "oblique view did not scale the threshold");
}

// 4A57CB 的舞台切换分支不依赖位移，固定相机与连续跟拍均须立即重测。
// 同帧另有镜头派发时则走角度和位移判据，不能将两条路径简单取并集。
void TestStageTransition() {
  for (int cue : {-1, 100}) {
    ExposureHistory meter;
    ExposureView view{cue, {0, 0, 0}, {0, 0, 1}, 0};
    meter.Advance(0, view, 30);
    view.stage_row = 24;
    Check(meter.Advance(.01, view, 30, true) == ExposureHistory::kSeed &&
              meter.cut_seed && !meter.restart_seed && meter.next == 1,
          "stage transition did not bypass cadence and occlusion");
    Check(meter.Advance(.01, view, 30) == ExposureHistory::kHold &&
              meter.Advance(.02, view, 30) == ExposureHistory::kHold,
          "same stage repeatedly refilled history");
    view.stage_row = -1;
    Check(meter.Advance(.03, view, 30) == ExposureHistory::kSeed,
          "stage removal retained stale luminance");
    view.stage_row = 0;
    ++view.cue;
    Check(meter.Advance(.04, view, 30) == ExposureHistory::kHold,
          "stage comparison overrode continuous camera transition");
  }
}

// 硬切首拍始终只测全局亮度，但丢帧不重置环游标。独立跳转没有前一机位。
void TestDelayedCut() {
  const ExposureView wide{1, {0, 1, 3}, {0, 1, 0}};
  const ExposureView close{2, {0, 1, 1}, {0, 1, 0}};
  for (double gap : {.249, .25, .251, .4}) {
    ExposureHistory meter;
    meter.Advance(0, wide);
    Check(meter.Advance(gap, close) == ExposureHistory::kSeed &&
              meter.cut_seed && !meter.restart_seed && meter.next == 1,
          "delayed cut enabled face spots on the first frame");
    Check(
        meter.Advance(gap, close) == ExposureHistory::kHold && !meter.cut_seed,
        "paused redraw repeated a delayed cut");
    Check(meter.Advance(.1, wide) == ExposureHistory::kSeed &&
              !meter.cut_seed && meter.restart_seed,
          "rewind treated a future view as a camera cut");
    meter.valid = false;
    Check(meter.Advance(1, close) == ExposureHistory::kSeed &&
              !meter.cut_seed && meter.restart_seed,
          "explicit seek inherited a delayed cut");
  }
}

// 间隔超过一拍时保留上个有效样本。被遮挡的慢帧不写，ADP 仍须重测两次。
void TestStalledPresentation() {
  const ExposureView camera{1, {0, 1, 2}, {0, 1, 0}};
  for (int hz : {0, 30, 60}) {
    ExposureHistory meter;
    meter.Advance(0, camera, hz);
    Check(meter.Advance(.4, camera, hz, true) == ExposureHistory::kHold &&
              meter.next == 0 && !meter.restart_seed,
          "occluded slow frame reset the meter");
    Check(meter.Advance(.8, camera, hz) == 0 && meter.next == 1 &&
              meter.timestamps[0] == .8 && meter.timestamps[1] == 0,
          "slow frame fabricated skipped samples");
    Check(
        meter.Advance(1.2, camera, hz, true, 1) == ExposureHistory::kSeed &&
            meter.repeat_meter && meter.next == 2 &&
            meter.Advance(1.6, camera, hz, true, 1) == ExposureHistory::kSeed &&
            !meter.repeat_meter && meter.next == 3,
        "slow frame lost the second ADP measurement");
  }
}

// 30、60、120 Hz 绘制须覆盖同一段演出时间。切镜、暂停及降帧不能制造亮度样本。
void TestCadence() {
  const ExposureView camera{8, {0, 0, 0}, {0, 0, 1}};
  for (int fps : {30, 60, 120, 144, 240}) {
    ExposureHistory meter;
    for (int i = 0; i <= 2 * fps; ++i)
      meter.Advance(10. + double(i) / fps, camera, 30);
    Check(meter.next == 28, "wrong sample count");
    for (int i = 0; i < 32; ++i) {
      const double actual = meter.timestamps[(meter.next + i) % 32];
      const double due = 12. - (31 - i) / 30.;
      Check(actual >= due - 1.e-6 && actual < due + 1. / fps,
            "display rate changed exposure window");
    }
    Check(meter.Advance(12., camera, 30) == ExposureHistory::kHold, "pause");
    Check(meter.Advance(12.15, camera, 30) == 28, "skipped samples");
    Check(meter.Advance(12.16, camera, 30) == ExposureHistory::kHold,
          "duplicate sample");
    Check(meter.Advance(12.16, camera, 0) == ExposureHistory::kSeed,
          "changed cadence");
    Check(meter.Advance(12.17, camera, 0) == 0, "uncapped write");
    meter.Advance(12.18, camera, 30);
    const ExposureView cut{9, {1, 0, 0}, {1, 0, 1}};
    Check(meter.Advance(12.19, cut, 30) == ExposureHistory::kSeed &&
              meter.cut_seed,
          "cut between metering ticks");
  }
}

// 交替早到十微秒和 48 kHz / 512 帧音频缓冲都不能让 30 Hz 测光退化到 15 Hz。
void TestAudioJitter() {
  const ExposureView camera{8, {0, 0, 0}, {0, 0, 1}};
  for (int fps : {30, 60, 120, 144}) {
    for (bool quantized : {false, true}) {
      ExposureHistory meter;
      int writes = 0;
      for (int i = 0; i <= 10 * fps; ++i) {
        const double t = double(i) / fps;
        const double clock = quantized
                                 ? std::floor(t * 48000 / 512) * 512 / 48000
                                 : t - (i % 2) * 1.e-5;
        const int slot = meter.Advance(clock, camera, 30);
        writes += slot >= 0 && slot < ExposureHistory::kHold;
      }
      Check(writes >= 299 && writes <= 300, "audio clock halved metering");
      Check(10 - meter.timestamps[meter.next] < 1.1, "stale history");
    }
  }
}

// 主镜头和离屏补拍可使用不同类型的镜头。
void TestMissingPresent() {
  using Step = ExposureHistory::ProbeStep;
  const ExposureView camera{8, {0, 0, 0}, {0, 0, 1}};
  ExposureHistory meter;
  meter.Advance(1., camera, 30);
  meter.Advance(1.04, camera, 30);
  meter.missing_present = true;
  meter.BeginView(false, true);
  Check(meter.valid && meter.missing_present, "photo consumed main view gap");
  meter.BeginView(true, false);
  Check(!meter.missing_present &&
            meter.NextProbeStep(1.04, 30, false) == Step::kHold &&
            meter.Advance(1.04, camera, 30) == ExposureHistory::kHold &&
            meter.Advance(1.08, camera, 30) == 1,
        "edit camera lost exposure after a missing present");
  meter.missing_present = true;
  meter.BeginView(true, true);
  meter.BeginView(false, false);
  Check(meter.NextProbeStep(1.12, 30, false) == Step::kRestart &&
            meter.Advance(1.12, camera, 30) == ExposureHistory::kSeed,
        "ordinary view retained pre-load exposure");
  meter.valid = false;
  meter.missing_present = true;
  meter.BeginView(true, false);
  Check(meter.Advance(1.16, camera, 30) == ExposureHistory::kSeed,
        "edit camera restored stale exposure after a seek");
}

// 无上限模式逐次推进写指针。
void TestCursor() {
  ExposureHistory meter;
  ExposureView camera{8, {0, 0, 0}, {0, 0, 1}};
  Check(meter.Advance(0, camera) == ExposureHistory::kSeed, "initial history");
  for (int i = 1; i <= 65; ++i) {
    Check(meter.Advance(i / 60., camera) == (i - 1) % 32, "ring write");
    Check(meter.Advance(i / 60., camera) == ExposureHistory::kHold,
          "paused write");
  }
  Check(meter.timestamps[meter.next] == 34 / 60. &&
            meter.timestamps[0] == 65 / 60.,
        "ring timestamps");
  Check(meter.Advance(.1, camera) == ExposureHistory::kSeed, "rewind");
  for (const double time : meter.timestamps)
    Check(time == .1, "rewind leaked a timestamp");
  Check(meter.Advance(1.9, camera) == 0 && !meter.restart_seed &&
            meter.timestamps[1] == .1,
        "a stalled presentation replaced the entire history");
  meter.valid = false;
  Check(meter.Advance(2, camera) == ExposureHistory::kSeed, "seek");
  camera = {21, {1, 2, 0}, {1, 2, 1}};
  Check(!meter.cut_seed, "seek discarded current face measurements");
  const int got = meter.Advance(2.01, camera);
  Check(got == ExposureHistory::kSeed && meter.cut_seed,
        "camera cut should seed global brightness");
  Check(meter.Advance(2.02, camera) == 1 && !meter.cut_seed, "write after cut");
  camera = {23, {0, 0, 0}, {1, 0, 0}};
  Check(meter.Advance(2.03, camera) == ExposureHistory::kSeed &&
            meter.cut_seed && meter.next == 3,
        "cut must preserve ring phase");
  Check(
      meter.Advance(2.03, camera) == ExposureHistory::kHold && !meter.cut_seed,
      "paused cut repeated");
}

// 6186A0 的 ADP 事件与相机切换在不同阶段触发。第一拍抑制脸点，
// 第二拍按新镜头的正常脸点重新填满历史行，随后只覆盖五个普通槽。
void TestMeterPulse() {
  constexpr auto kSeed = ExposureHistory::kSeed;
  constexpr auto kHold = ExposureHistory::kHold;
  ExposureHistory meter;
  const ExposureView first{1, {0, 0, 0}, {0, 0, 1}};
  const ExposureView next{2, {1, 0, 0}, {1, 0, 1}};
  Check(meter.Advance(14.280874, first, 0, false, 7) == kSeed &&
            meter.restart_seed && !meter.repeat_meter,
        "seek replayed a previous ADP request");
  Check(meter.Advance(14.304833, next, 0, true, 8) == kSeed && meter.cut_seed &&
            meter.repeat_meter && meter.next == 1,
        "hard cut suppressed the simultaneous ADP request");
  Check(
      meter.Advance(14.304833, next, 0, true, 8) == kHold && meter.repeat_meter,
      "pause consumed the repeat");
  Check(meter.Advance(14.324860, next, 0, true, 8) == kSeed &&
            !meter.cut_seed && !meter.restart_seed && !meter.repeat_meter &&
            meter.next == 2,
        "repeat discarded face points or changed ring phase");
  for (double t : {14.341028, 14.365855, 14.382475, 14.406564, 14.458710})
    Check(meter.Advance(t, next, 0, false, 8) != kSeed, "repeated stale ADP");
  Check(std::count(meter.timestamps.begin(), meter.timestamps.end(),
                   14.324860) == 27,
        "wrong MM meter history after ADP request");

  // 无相机切换时也独立生效。短间隔脉冲刷新倒计时，定位则丢弃待重测帧。
  meter.Advance(1., first, 30);
  for (unsigned cue : {1u, 2u}) {
    Check(meter.Advance(1. + cue * .005, first, 30, true, cue) == kSeed &&
              !meter.cut_seed && meter.repeat_meter,
          "ADP pulse lost to cadence or prior pulse");
  }
  Check(meter.Advance(1.015, first, 30, true, 2) == kSeed &&
            meter.Advance(1.020, first, 30, false, 2) == kHold,
        "ADP repeat duration");
  meter.Advance(1.025, first, 30, false, 3);
  meter.valid = false;  // 显式定位，与 Show::ResetTimelineHistory 保持一致。
  Check(meter.Advance(2., first, 30, false, 4) == kSeed && meter.restart_seed &&
            !meter.repeat_meter &&
            meter.Advance(2.01, first, 30, false, 4) == kHold,
        "seek retained a pending repeat");
}

// 切换点可落在环的任意槽。整行重测后应恰好轮转一次，不能重置
// 环相位或跳过新镜第一帧。短距离的下一条相机指令仍然走普通更新。
void TestCutAtEverySlot() {
  const ExposureView first{1, {0, 0, 0}, {0, 0, 1}};
  const ExposureView second{2, {1, 0, 0}, {1, 0, 1}};
  const ExposureView smooth{3, {1.01f, 0, 0}, {1.01f, 0, 1}};
  for (int i = 0; i < ExposureHistory::kHold; ++i) {
    ExposureHistory meter;
    for (int sample = 0; sample <= i; ++sample)
      meter.Advance(sample / 30., first, 30);
    const double cut = i / 30. + .001;
    const int next_slot = (i + 1) % ExposureHistory::kHold;
    Check(meter.next == i &&
              meter.Advance(cut, second, 30, true) == ExposureHistory::kSeed &&
              meter.cut_seed && meter.next == next_slot,
          "occlusion or cadence blocked a full-row cut");
    Check(meter.Advance(cut, second, 30) == ExposureHistory::kHold &&
              meter.Advance(cut + .01, second, 30) == ExposureHistory::kHold,
          "cut consumed an extra sample");
    Check(meter.Advance(cut + .04, smooth, 30) == next_slot && !meter.cut_seed,
          "smooth edit reset history");
    for (int n = 0; n < ExposureHistory::kHold; ++n)
      Check(meter.timestamps[n] == (n == next_slot ? cut + .04 : cut),
            "unexpected time remaining in the ring");
  }
}

// 人脸查询为异步。遮挡时保持 32 槽写入位置和时间戳，仍按时消耗测光
// 节拍。重现后仅补一个有效槽，硬切与回跳都优先清理过期结果。
void TestFaceOcclusion() {
  ExposureHistory meter;
  const ExposureView camera{1, {0, 0, 0}, {0, 0, 1}};
  Check(meter.Advance(1, camera, 30, true) == ExposureHistory::kSeed,
        "first frame must seed even without visibility");
  Check(meter.Advance(1.04, camera, 30) == 0, "first visible sample");
  const auto prior = meter.timestamps;
  for (int i = 3; i < 120; ++i)
    Check(
        meter.Advance(1 + i / 60., camera, 30, true) == ExposureHistory::kHold,
        "occluded face overwrote history");
  Check(prior == meter.timestamps && meter.next == 1,
        "occlusion advanced ring");
  Check(meter.Advance(3, camera, 30) == 1, "first sample after occlusion");
  Check(meter.Advance(3.01, camera, 30) == ExposureHistory::kHold,
        "attempted catch-up after occlusion");
  const ExposureView cut{2, {1, 0, 0}, {1, 0, 1}};
  Check(meter.Advance(3.02, cut, 30, true) == ExposureHistory::kSeed &&
            meter.cut_seed,
        "invisible query blocked camera cut");
  Check(meter.Advance(1, camera, 30, true) == ExposureHistory::kSeed &&
            !meter.cut_seed,
        "invisible query blocked seek");
}

// 原版 post/history.csv 的第一行，包含第 8 槽更新后的读回值。均值
// 不是半精度可表示的数，若再次量化就会偏离原版 R32F 的色调映射输入。
void TestExposurePrecision() {
  constexpr std::array<float, ExposureHistory::kHold> samples{
      .611328125f,  .615234375f,   .619140625f,   .61767578125f, .61328125f,
      .611328125f,  .61181640625f, .61865234375f, .61328125f,    .60009765625f,
      .5947265625f, .58544921875f, .58984375f,    .59619140625f, .6044921875f,
      .611328125f,  .611328125f,   .61279296875f, .61181640625f, .60986328125f,
      .6083984375f, .6083984375f,  .6064453125f,  .6083984375f,  .60693359375f,
      .6083984375f, .61083984375f, .609375f,      .6064453125f,  .61328125f,
      .6171875f,    .61376953125f};
  using anydiva::pipeline_detail::ExposureFactor;
  const auto value =
      ExposureHistory::Average([&](int i) { return samples[i]; });
  Check(value == .608673095703125f, "history average lost precision");
  Check(std::abs(ExposureFactor(2, true, value) - 1.75701938f) < 1.e-6f,
        "FT automatic exposure");
  Check(std::abs(ExposureFactor(2.2f, true, .7608642578125f) - 1.67456329f) <
            1.e-6f,
        "MM automatic exposure");
  Check(ExposureFactor(3, false, .19689178466796875f) == 3,
        "manual exposure changed with history");
}

// 枚举六槽的全部出场组合。缺骨、出画和零权重都不能改变下一位的物理槽。
void TestPhysicalFaceSlots() {
  using Faces = anydiva::pipeline_detail::ExposureFaces;
  for (unsigned mask = 0; mask < 64; ++mask) {
    Faces faces;
    std::size_t head = 0;
    for (std::size_t slot = 0; slot < Faces::kActors; ++slot) {
      const bool present = mask & (1u << slot);
      Check(Faces::HeadIndex(mask, slot) == (present ? head : Faces::kActors),
            "sparse head index changed actor slot");
      if (present) {
        ++head;
        faces.Record(slot, {float(slot + 1), 0, 0, 1});
      }
    }
    for (std::size_t slot = 0; slot < Faces::kSpots; ++slot) {
      const float value = mask & (1u << slot) ? float(slot + 1) : 0.f;
      Check(faces.spots[slot][0] == value, "meter compacted a physical slot");
    }
    for (std::size_t slot = 0; slot < Faces::kActors; ++slot)
      Check((faces.weights[slot] > 0) == bool(mask & (1u << slot)),
            "occlusion weight lost its actor slot");
  }
  Faces faces;
  faces.Record(0, {.5f, .5f, 0, 0});
  faces.Record(3, {.7f, .5f, .2f, .3f});
  faces.Record(5, {.2f, .1f, .5f, .8f});
  Check(faces.weights[0] == 0 && faces.weights[5] == .8f &&
            faces.spots[0] == Faces::Spot{} && faces.spots[3][3] == .3f,
        "zero-weight actor replaced a weighted slot or blocked history");
}

// 异步查询和曝光历史分开维护。硬切时保留在途查询，但旧亮度不得跨镜。
void TestProbeContinuity() {
  using Step = ExposureHistory::ProbeStep;
  ExposureHistory meter;
  const ExposureView first{1, {0, 0, 0}, {0, 0, 1}};
  const ExposureView cut{2, {2, 0, 0}, {2, 0, 1}};
  Check(meter.NextProbeStep(1, 60, false) == Step::kRestart,
        "initial query was not reset");
  meter.Advance(1, first, 60);
  Check(meter.NextProbeStep(1.02, 60, false) == Step::kAdvance &&
            meter.Advance(1.02, cut, 60, true) == ExposureHistory::kSeed &&
            meter.cut_seed,
        "camera cut discarded pending queries or retained old brightness");
  for (const double time : meter.timestamps)
    Check(time == 1.02, "camera cut retained stale samples");
  Check(meter.next == 1, "cut advanced the history by more than one slot");
  Check(meter.NextProbeStep(1.04, 60, false) == Step::kAdvance &&
            meter.Advance(1.04, cut, 60, true) == ExposureHistory::kHold,
        "post-cut query was not applied");
  Check(!meter.cut_seed && meter.next == 1,
        "occluded sample following a cut changed history");
  Check(meter.NextProbeStep(1.04, 60, false) == Step::kHold &&
            meter.NextProbeStep(.1, 60, true) == Step::kHold,
        "pause or offscreen preview consumed a query");
  Check(meter.NextProbeStep(.2, 60, false) == Step::kRestart &&
            meter.NextProbeStep(4, 60, false) == Step::kAdvance &&
            meter.NextProbeStep(1.05, 30, false) == Step::kRestart,
        "seek or cadence change reused a stale query");
  // Pipeline::ResetExposure、风格切换和主视口变化均通过 valid 使历史失效。
  meter.valid = false;
  Check(meter.NextProbeStep(1.04, 60, false) == Step::kRestart,
        "explicit reset did not invalidate queries");
}

// 对照 49C172、49CE17 的三个物理查询槽，逐拍核对 fs_face_probe 的
// R/G/A 移位。演员退场期间只转槽，不得写入可见或不可见的占位结果。
void TestFaceQueryRotation() {
  for (int phase = 0; phase < 3; ++phase) {
    for (int pattern = 0; pattern < 8; ++pattern) {
      for (int gap = 0; gap <= 8; ++gap) {
        std::array<bool, 3> slots{};
        std::array<bool, 4> rgba{};
        int read = phase;
        for (int frame = 0; frame < 10 + gap; ++frame) {
          read = (read + 1) % 3;
          const bool present = frame < 3 || frame >= 3 + gap;
          // 第三拍权重为零仍提交，复出后的第三拍模拟硬切，保留在途查询。
          const bool weighted = present && frame != 2;
          const bool seed = frame == 0 || frame == 5 + gap;
          const bool passed = pattern & (1 << (frame % 3));
          const bool write = seed || !weighted || slots[read];
          if (present)
            slots[(read + 2) % 3] = passed;

          rgba = {present ? passed : rgba[3], rgba[0], !weighted || rgba[1],
                  rgba[1]};
          Check((seed || rgba[2]) == write, "face query read the wrong slot");
          Check(rgba[0] == slots[(read + 2) % 3] &&
                    rgba[1] == slots[(read + 1) % 3] && rgba[3] == slots[read],
                "actor absence overwrote a pending face query");
          if (frame == 1)
            Check(!rgba[2], "unsubmitted cold-start query was visible");
        }
      }
    }
  }
}
}  // namespace

int main() {
  TestBrightnessPlan();
  TestFaceMeter();
  TestFaceProbeProjection();
  TestCapturedFaceProbe();
  TestCuts();
  TestStageTransition();
  TestDelayedCut();
  TestStalledPresentation();
  TestMissingPresent();
  TestCursor();
  TestMeterPulse();
  TestCadence();
  TestCutAtEverySlot();
  TestAudioJitter();
  TestFaceOcclusion();
  TestExposurePrecision();
  TestPhysicalFaceSlots();
  TestProbeContinuity();
  TestFaceQueryRotation();
  std::cout << "Exposure continuity and history passed\n";
}
