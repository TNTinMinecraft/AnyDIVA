#include "metal_present.h"
#include "metal_pacing.h"

#import <Metal/MTLDrawable.h>
#import <QuartzCore/CABase.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace anydiva::platform {
namespace {
using Clock = std::chrono::steady_clock;

// presentedTime 和 CACurrentMediaTime 都是宿主时间秒。用夹在两次 steady_clock
// 采样间的读数对齐时钟原点，不能把通知回调的到达时间当作画面呈现时间。
Clock::time_point ToSteady(double presented) {
  const auto before = Clock::now();
  const double host = CACurrentMediaTime();
  const auto midpoint = before + (Clock::now() - before) / 2;
  return midpoint + std::chrono::duration_cast<Clock::duration>(
                        std::chrono::duration<double>(presented - host));
}
}  // namespace

struct MetalPresentTrace::State {
  static inline std::mutex registry;
  static inline std::weak_ptr<State> active;
  explicit State(Mode mode) : record(mode == Mode::kRecord) {}
  const bool record;
  std::mutex mutex;
  std::condition_variable ready;
  std::uint64_t submitted{}, completed{};
  MetalCadence cadence;
  std::size_t pending{};
  MetalPresentRecords records;
};

MetalPresentTrace::MetalPresentTrace(Mode mode)
    : state_(std::make_shared<State>(mode)) {
  std::lock_guard lock(State::registry);
  if (!State::active.expired())
    throw std::logic_error("Metal presentation trace already active");
  State::active = state_;
}

MetalPresentTrace::~MetalPresentTrace() {
  if (state_) {
    std::lock_guard lock(State::registry);
    State::active.reset();
  }
}

MetalPresentRecords MetalPresentTrace::Finish(std::chrono::milliseconds timeout) {
  if (!state_)
    return {};
  {
    std::lock_guard lock(State::registry);
    State::active.reset();
  }
  auto state = std::move(state_);
  std::unique_lock lock(state->mutex);
  state->ready.wait_for(lock, timeout, [&] { return !state->pending; });
  return std::move(state->records);
}

bool MetalPresentTrace::Pace(bool fullscreen) {
  if (!state_)
    return false;
  std::unique_lock lock(state_->mutex);
  // 保留三缓冲。队列满时把等待放在输入和音频取样之前，避免带着旧时间
  // 阻塞在下一次提交上。窗口被遮挡或通知未到时也必须能继续处理事件。
  auto depth = [&] { return state_->submitted - state_->completed; };
  const auto queued = depth();
  const auto now = Clock::now();
  const auto deadline = state_->cadence.Deadline(now, queued, fullscreen);
  if (deadline <= now)
    return false;
  state_->ready.wait_until(lock, deadline, [&] {
    return depth() < std::min<std::uint64_t>(queued, 3);
  });
  return true;
}

void MetalPresentTrace::Observe(std::uint32_t frame, void* drawable) {
  std::unique_lock registry(State::registry);
  const auto state = State::active.lock();
  if (!state)
    return;
  std::unique_lock lock(state->mutex);
  registry.unlock();
  if (!drawable) {
    state->completed = state->submitted;
    state->cadence = {};
    state->ready.notify_one();
    if (state->record)
      state->records[frame].status = "no_drawable";
    return;
  }
  if (@available(macOS 10.15.4, *)) {
    id<MTLDrawable> surface = (__bridge id<MTLDrawable>)drawable;
    const auto ticket = ++state->submitted;
    if (state->record) {
      state->records[frame].drawable_id = surface.drawableID;
      ++state->pending;
    }
    const std::weak_ptr<State> weak = state;
    lock.unlock();
    // 不捕获 surface 或播放器。回调可在任意线程、超时返回或窗口关闭后到达。
    [surface addPresentedHandler:^(id<MTLDrawable> shown) {
      const auto session = weak.lock();
      if (!session)
        return;
      const double seconds = shown.presentedTime;
      const bool valid = std::isfinite(seconds) && seconds > 0;
      const auto steady = valid ? ToSteady(seconds) : Clock::time_point{};
      std::lock_guard guard(session->mutex);
      if (ticket > session->completed) {
        session->completed = ticket;
        if (valid)
          session->cadence.Presented(steady);
        else
          session->cadence = {};
      }
      session->ready.notify_one();
      if (!session->record)
        return;
      const auto it = session->records.find(frame);
      if (it == session->records.end())
        return;
      it->second.status = valid ? "presented" : "skipped";
      it->second.host_seconds = valid ? seconds : 0.;
      it->second.steady = steady;
      --session->pending;
    }];
  } else if (state->record) {
    state->records[frame].status = "unsupported";
  }
}

}  // namespace anydiva::platform
