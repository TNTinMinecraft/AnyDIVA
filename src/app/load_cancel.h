#ifndef ANYDIVA_SRC_APP_LOAD_CANCEL_H_
#define ANYDIVA_SRC_APP_LOAD_CANCEL_H_

#include <atomic>
#include <exception>

namespace anydiva {
/// 取消不是资源损坏。可选素材的 runtime_error 回退不能吞掉退出请求。
struct LoadCancelled final : std::exception {
  const char* what() const noexcept override { return "Cancelled"; }
};

/// 标记由请求方持有，仅在本次读取调用中借用。无标记的离线读取保持原有同步行为。
inline void CheckLoadCancelled(const std::atomic_bool* stop) {
  if (stop && stop->load(std::memory_order_relaxed))
    throw LoadCancelled{};
}
}  // namespace anydiva

#endif  // ANYDIVA_SRC_APP_LOAD_CANCEL_H_
