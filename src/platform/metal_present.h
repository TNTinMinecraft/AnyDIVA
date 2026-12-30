#ifndef ANYDIVA_SRC_PLATFORM_METAL_PRESENT_H_
#define ANYDIVA_SRC_PLATFORM_METAL_PRESENT_H_

#include <chrono>
#include <cstdint>
#include <memory>
#include <unordered_map>

namespace anydiva::platform {

struct MetalPresentSample {
  // 仅 presented 的时间有效。编号 0 本身是合法的 drawableID。
  const char* status = "timeout";
  std::uint64_t drawable_id{};
  double host_seconds{};
  std::chrono::steady_clock::time_point steady{};
};

using MetalPresentRecords =
    std::unordered_map<std::uint32_t, MetalPresentSample>;

/// 一个 bgfx 会话最多启用一次并行采集。构造即开始，异常退出时析构停止收集。
class MetalPresentTrace {
 public:
  enum class Mode { kPacing, kRecord };
  explicit MetalPresentTrace(Mode mode = Mode::kRecord);
  ~MetalPresentTrace();
  MetalPresentTrace(const MetalPresentTrace&) = delete;
  MetalPresentTrace& operator=(const MetalPresentTrace&) = delete;

  /// 调用方先用 bgfx::frame(BGFX_FRAME_FLUSH) 排空末帧。键是 bgfx::frame()
  /// 返回的原始编号。只在此处等待尚未到达的呈现通知，超时保留 timeout。
  MetalPresentRecords Finish(std::chrono::milliseconds timeout);

  /// 实播取样前限制排队深度，返回是否额外等待过呈现通知。
  bool Pace(bool fullscreen);

  /// 仅供渲染线程调用。借用主交换链 drawable，绝不持有到下一帧。
  static void Observe(std::uint32_t frame, void* drawable);

 private:
  struct State;
  std::shared_ptr<State> state_;
};

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_METAL_PRESENT_H_
