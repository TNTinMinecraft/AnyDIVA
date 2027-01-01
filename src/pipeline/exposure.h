#ifndef ANYDIVA_SRC_PIPELINE_EXPOSURE_H_
#define ANYDIVA_SRC_PIPELINE_EXPOSURE_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>

namespace anydiva::pipeline_detail {

/// 色调映射的两支共享同一曝光参数。仅自动测光使用历史亮度和半幅倍率。
inline float ExposureFactor(float exposure, bool automatic, float luminance) {
  if (!automatic)
    return exposure;
  return .5f * exposure * (2.9f * std::exp2(-1.8f * luminance) + .4f);
}

// fs_bloom 的高斯项乘两次强度，锥形项乘一次。三通道全零时不必生成这些纹理。
// 检查器仍可查看各层中间结果，关闭后不再生成。
inline constexpr bool NeedsBloom(bool enabled, bool inspecting, float gain,
                                 const std::array<float, 3>& intensity) {
  return enabled &&
         (inspecting || (gain > 0 && (intensity[0] > 0 || intensity[1] > 0 ||
                                      intensity[2] > 0)));
}

/// 亮度提取前最多三次预缩。采样步长以源纹素计，最后一轮也决定后续四级缩图的偏移。
struct BrightnessPlan {
  struct Level {
    int width, height;
    float pitch;
  };

  std::array<Level, 3> levels{};
  int count{};
  float pitch = 1.f;
};

/// 4A21B7 按原始内部分辨率向上折半。4A2F2A 从中扣去提亮和固定尺寸的层级，
/// MM 再将各输出宽高减半。原版第二次预缩会把采样步长恢复到一个纹素。
constexpr BrightnessPlan PlanBrightness(int width, int height, bool toon) {
  BrightnessPlan result;
  int levels = 1;
  for (int w = width, h = height; levels < 5; ++levels) {
    w = (w + 1) / 2;
    h = (h + 1) / 2;
    if (w <= 256 && h <= 144)
      break;
  }
  result.count = std::max(0, levels - 2);
  result.pitch = toon ? .5f : 1.f;
  const int scale = toon ? 2 : 1;
  for (int i = 0; i < result.count; ++i) {
    width = (width + 1) / 2;
    height = (height + 1) / 2;
    if (i == 1)
      result.pitch = 1.f;
    result.levels[i] = {std::max(1, width / scale), std::max(1, height / scale),
                        result.pitch};
  }
  return result;
}

/// 将头部骨骼在相机中的位置转为原版七点测光的首个 UV、纵向步长和权重。
/// 坐标原点随 bgfx 后端变化。facing 是脸部正轴在视空间 Z 轴上的分量。
inline std::array<float, 4> FaceMeter(float x, float y, float depth,
                                      float focal, float facing,
                                      float orientation) {
  if (!(depth > 0) || std::abs(x) >= 1 || std::abs(y) >= 1)
    return {};
  // 0x49D477–0x49D527 用 0.25 / (3.4 * tan(fov/2) * depth) 定义脸部范围。
  // 过远、过近、背向及刚出画时逐渐减小权重。间距取该范围的五分之一。
  const float span = .25f * focal / (3.4f * depth);
  const float scale = span < .055f ? (span - .035f) * 50.f
                      : span > .5f ? 1.f - (span - .5f) * (10.f / 3.f)
                                   : 1.f;
  const float edge =
      std::min(1.f, .5f + 2.5f * (1.f - std::max(std::abs(x), std::abs(y))));
  const float front = std::min(.8f, .5f * (1.f + facing));
  const float weight =
      front < .2f ? 0.f : 1.6f * edge * front * std::max(0.f, scale);
  return {.5f + .5f * x, .5f + .5f * orientation * (y + .1f * span), .2f * span,
          weight};
}

/// 原版逐槽判断六个演员的遮挡，测光常量只使用固定的前四槽。
/// 出画、缺少头关节或权重为零都要留下空位，不能将后面的演员向前移动。
struct ExposureFaces {
  static constexpr std::size_t kActors = 6;
  static constexpr std::size_t kSpots = 4;
  using Spot = std::array<float, 4>;
  std::array<Spot, kSpots> spots{};
  std::array<float, kActors> weights{};

  /// 按掩码中低于当前槽的置位数索引紧密排列的关节矩阵。缺席返回槽数。
  static constexpr std::size_t HeadIndex(unsigned mask, std::size_t slot) {
    if (slot >= kActors || !(mask & (1u << slot)))
      return kActors;
    return std::popcount(mask & ((1u << slot) - 1u));
  }

  /// 49D690 在六槽循环内判断遮挡，49D828–49D856 仅上传物理槽 0–3。
  void Record(std::size_t slot, const Spot& spot) {
    if (slot >= kActors || !(spot[3] > 0))
      return;
    weights[slot] = spot[3];
    if (slot < spots.size())
      spots[slot] = spot;
  }
};

/// 保存采样时的有效镜头、视点和注视点。离屏预览的相机不参与主视口判定。
struct ExposureView {
  int cue = -1;  // DSC 镜头指令的文件偏移。固定镜头使用负值。
  std::array<float, 3> eye{};
  std::array<float, 3> target{};
  int stage_row = -1;  // 5C0B90 无活动舞台时返回 -1。

  /// 4A5553 保存当前舞台号。未切镜时 4A57CB 直接比较前后舞台。
  /// 有切镜候选时走 4A5615 的几何判据，短距离平滑运镜仍可沿用历史。
  bool BreaksContinuity(const ExposureView& previous) const {
    if (cue == previous.cue)
      return stage_row != previous.stage_row;
    float distance_sq = 0, length_sq = 0, previous_sq = 0, dot = 0;
    for (int i = 0; i < 3; ++i) {
      const float step = eye[i] - previous.eye[i];
      const float a = target[i] - eye[i];
      const float b = previous.target[i] - previous.eye[i];
      distance_sq += step * step;
      length_sq += a * a;
      previous_sq += b * b;
      dot += a * b;
    }
    const float divisor = std::sqrt(length_sq * previous_sq);
    if (!(divisor > 0))
      return true;
    const float cosine = dot / divisor;
    return cosine < .5f || std::sqrt(distance_sq) >= .4f * cosine;
  }
};

/// CPU 决定是否发起测光。历史游标和遮挡判断由 fs_expose 在 GPU 上统一维护。
struct ExposureHistory {
  static constexpr int kWidth = 32;
  enum class Action { kHold, kSeed, kSample };
  bool valid = false;
  bool missing_present = false;
  // 硬切清脸点，历史失效重置环游标。ADP 可以单独要求整行重测。
  bool cut_seed = false;
  bool restart_seed = false;
  bool repeat_meter = false;
  unsigned last_meter_event{};
  double time = 0;
  double next_sample = 0;
  int sample_hz = 0;
  ExposureView view;

  /// 仅主镜头消费上一帧缺少 Present 的标记。编辑镜头可跨过短暂的空帧，
  /// 但不能恢复显式定位已清空的历史。离屏补拍的镜头类型与主镜头无关。
  void BeginView(bool edit_camera, bool offscreen) {
    if (offscreen)
      return;
    if (missing_present && !edit_camera)
      valid = false;
    missing_present = false;
  }

  /// 原版 2×2 R32F 目标存储 32 个半精度亮度的均值。回读时从历史行
  /// 直接还原，避免在复制到 RGBA16F 时对均值再次截断。
  template <class Sample>
  static float Average(Sample luminance) {
    float sum = 0;
    for (int i = 0; i < kWidth; ++i)
      sum += luminance(i);
    return sum / kWidth;
  }

  /// Show::ResetTimelineHistory 在显式定位时使历史失效。连续播放卡顿仍只呈现
  /// 一帧，49D7A6 按呈现次数写一格，不因间隔过长而丢弃在途的遮挡查询。
  bool Restarts(double seconds, int hz) const {
    return !valid || seconds < time || sample_hz != hz;
  }

  enum class ProbeStep { kHold, kAdvance, kRestart };

  /// 4A5B01 在处理亮度重测前独立轮转遮挡查询。连续播放中即使硬切，
  /// 也要保留此前在途的结果。离屏预热与暂停重绘不消耗主视口的查询。
  ProbeStep NextProbeStep(double seconds, int hz, bool offscreen) const {
    if (offscreen)
      return ProbeStep::kHold;
    if (Restarts(seconds, hz))
      return ProbeStep::kRestart;
    return seconds == time ? ProbeStep::kHold : ProbeStep::kAdvance;
  }

  /// hz 为零时每次推进都提交。遮挡仍消耗采样节拍，避免重现后补写。
  Action Schedule(double seconds, const ExposureView& camera, int hz = 0,
                  unsigned meter_event = 0) {
    restart_seed = Restarts(seconds, hz);
    // 实播丢帧跨过硬切时，即使停顿超过历史窗口，49D24F 仍须清除脸点。
    // 独立起播、主动跳转和换装已清 valid，倒退也不能拿后面的机位作比较。
    cut_seed = valid && seconds >= time && camera.BreaksContinuity(view);
    if (!restart_seed && !cut_seed && seconds == time)
      return Action::kHold;
    // 61804B 先递减，6186A0 收到新事件再置 2。49D750 在准备脸点后
    // 才检查此标志。两次重测都越过遮挡，暂停不消费，连续请求刷新时长。
    // 独立起播只同步事件序号，避免跳转时把早已结束的事件播放一遍。
    const bool pulse = meter_event && meter_event != last_meter_event;
    const bool remeasure =
        !restart_seed && meter_event && (pulse || repeat_meter);
    if (restart_seed || seconds != time) {
      repeat_meter = !restart_seed && pulse;
      last_meter_event = meter_event;
    }
    valid = true;
    view = camera;
    time = seconds;
    if (restart_seed || cut_seed || remeasure) {
      sample_hz = hz;
      next_sample = seconds + (hz > 0 ? 1. / hz : 0.);
      return Action::kSeed;
    }
    if (hz > 0) {
      // 计时抖动不应累积到下一格。错过采样点时只写本帧，不能用它补造过去的亮度。
      constexpr double kTolerance = 1.e-6;
      if (seconds + kTolerance < next_sample)
        return Action::kHold;
      // 音频回调会让相邻两帧在采样点两侧交替落下。保留半格以内的欠采样，
      // 避免稍早的一帧被跳过后，下一帧又跨过两格。长时间停顿仍直接跳到未来。
      const double late_ticks = (seconds + kTolerance - next_sample) * hz;
      const double steps = late_ticks < 1.5 ? 1 : 1 + std::floor(late_ticks);
      next_sample += steps / hz;
    }
    return Action::kSample;
  }
};

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_EXPOSURE_H_
