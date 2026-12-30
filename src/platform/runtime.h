#ifndef ANYDIVA_SRC_PLATFORM_RUNTIME_H_
#define ANYDIVA_SRC_PLATFORM_RUNTIME_H_

#include <chrono>
#include <cstdint>
#include <optional>

namespace anydiva::platform {

/// 当前进程的常驻内存字节数。系统不提供当前值时返回空。
std::optional<std::uint64_t> ResidentBytes() noexcept;

/// 在同一线程重复使用的单次等待计时器。原生计时器不可用时回退到标准库。
class WaitTimer {
 public:
  WaitTimer() noexcept;
  ~WaitTimer();
  WaitTimer(const WaitTimer&) = delete;
  WaitTimer& operator=(const WaitTimer&) = delete;

  void SleepUntil(std::chrono::steady_clock::time_point deadline);

 private:
#ifdef _WIN32
  void* handle_ = nullptr;
#elif defined(__APPLE__)
  int queue_ = -1;
#endif
};

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_RUNTIME_H_
