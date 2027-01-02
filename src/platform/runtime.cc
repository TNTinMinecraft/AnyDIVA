#include "platform/runtime.h"

#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <fcntl.h>
#include <mach/mach.h>
#include <sys/event.h>
#include <unistd.h>
#elif defined(__linux__) || defined(__ANDROID__)
#include <cstdio>
#include <limits>
#include <unistd.h>
#endif

namespace anydiva::platform {

std::optional<std::uint64_t> ResidentBytes() noexcept {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS counters{};
  counters.cb = sizeof(counters);
  if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
    return counters.WorkingSetSize;
#elif defined(__APPLE__)
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS &&
      count >= MACH_TASK_BASIC_INFO_COUNT)
    return info.resident_size;
#elif defined(__linux__) || defined(__ANDROID__)
  // statm 第二列是当前驻留页数。Android 设备的页大小可能不同。
  const long page_size = ::sysconf(_SC_PAGESIZE);
  if (page_size <= 0)
    return std::nullopt;
  if (auto* file = std::fopen("/proc/self/statm", "r")) {
    unsigned long long pages{};
    const bool read = std::fscanf(file, "%*s %llu", &pages) == 1;
    std::fclose(file);
    const auto bytes = static_cast<std::uint64_t>(page_size);
    if (read && pages <= std::numeric_limits<std::uint64_t>::max() / bytes)
      return pages * bytes;
  }
#endif
  return std::nullopt;
}

WaitTimer::WaitTimer() noexcept {
#ifdef __APPLE__
  queue_ = kqueue();
  if (queue_ >= 0)
    fcntl(queue_, F_SETFD, FD_CLOEXEC);
#endif
}

WaitTimer::~WaitTimer() {
#ifdef __APPLE__
  if (queue_ >= 0)
    close(queue_);
#endif
}

void WaitTimer::SleepUntil(std::chrono::steady_clock::time_point deadline) {
#ifdef __APPLE__
  // 仅在演出等待下一拍时申请一次低合并延迟的定时事件。普通 sleep 在
  // macOS 上可能与后续唤醒合并，导致每帧稳定多等约一毫秒。
  const auto remaining = std::chrono::ceil<std::chrono::nanoseconds>(
      deadline - std::chrono::steady_clock::now());
  if (remaining.count() <= 0)
    return;
  if (queue_ >= 0) {
    struct kevent timer{}, event{};
    EV_SET(&timer, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT,
           NOTE_NSECONDS | NOTE_CRITICAL, remaining.count(), nullptr);
    if (kevent(queue_, &timer, 1, &event, 1, nullptr) == 1 &&
        !(event.flags & EV_ERROR))
      return;
  }
#endif
  std::this_thread::sleep_until(deadline);
}

}  // namespace anydiva::platform
