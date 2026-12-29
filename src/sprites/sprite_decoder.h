#ifndef ANYDIVA_SRC_SPRITES_SPRITE_DECODER_H_
#define ANYDIVA_SRC_SPRITES_SPRITE_DECODER_H_

#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <system_error>
#include <thread>
#include <utility>

#include "scene/scene.h"
#include "sprites/sprites.h"
#include "sprites/sprites_canvas.h"

namespace anydiva::sprites {

/// 可见图块始终走同一条解码路径。预取只提前做解码和预乘，不改变 GPU/CPU 的混合选择。
inline SceneImage DecodeSprite(const Tile& tile, Pixels usage,
                               std::stop_token stop = {}) {
  try {
    auto image = tile.Decode(true, stop);
    if (stop.stop_requested())
      return {};
    if (!Premultiply(image, usage, stop))
      return {};
    return image;
  } catch (const std::runtime_error&) {
    // 损坏的单个图块沿用同步路径的缺图语义，其余图层继续播放。
    return {};
  }
}

/// 单个演出至多一个工作线程。Tile 副本共享不可变压缩文件，后台从不访问播放器、GPU 或缓存表。
class SpriteDecoder {
 public:
  class Job {
    Tile tile_;
    Pixels usage_;
    std::once_flag started_;
    std::stop_source cancelled_;
    std::atomic<bool> complete_{};
    SceneImage image_;

   public:
    /// 工作项持有源文件，缓存淘汰尚未开始的任务时，队列中的弱引用自然失效。
    Job(const Tile& input, Pixels variant) : tile_(input), usage_(variant) {}

    /// 已离开预测窗口的任务即使正在工作线程运行，也应在下一行或下一块像素释放源文件。
    void Cancel() { cancelled_.request_stop(); }

    /// 未排到的当前帧图块由调用方立即接管，绝不排在无关的远期解码之后。
    void Run(std::stop_token stop = {}) {
      std::call_once(started_, [this, stop] {
        std::stop_callback on_exit(stop, [this] { Cancel(); });
        image_ = DecodeSprite(tile_, usage_, cancelled_.get_token());
        complete_.store(true, std::memory_order_release);
      });
    }

    /// 只有主线程取结果。预取只轮询，真正绘制时才允许等待这个图块本身。
    bool Consume(SceneImage& result, bool wait) {
      if (!complete_.load(std::memory_order_acquire)) {
        if (!wait)
          return false;
        Run();
      }
      result = std::move(image_);
      return true;
    }
  };

  /// 跳转后不再遍历已过期的弱引用。正在运行的一项由缓存独立请求取消。
  void DiscardPending() {
    std::lock_guard lock(mutex_);
    pending_.clear();
  }

  /// 首项到达时才启动线程。系统资源不足时保留按需解码，不因此丢失演出。
  std::shared_ptr<Job> Request(const Tile& tile, Pixels usage) {
    if (!thread_.joinable()) {
      try {
        thread_ = std::jthread([this](std::stop_token stop) { Work(stop); });
      } catch (const std::system_error&) {
        return {};
      }
    }
    auto job = std::make_shared<Job>(tile, usage);
    {
      std::lock_guard lock(mutex_);
      pending_.emplace_back(job);
    }
    signal_.notify_one();
    return job;
  }

 private:
  std::mutex mutex_;
  std::condition_variable_any signal_;
  std::deque<std::weak_ptr<Job>> pending_;
  std::jthread
      thread_;  // 必须最后声明，析构时先取消并等待工作线程，再释放同步对象。

  /// 等待可取消。持锁仅用于移出一项，整张图解码时主线程仍可提交新的请求。
  void Work(std::stop_token stop) {
    while (!stop.stop_requested()) {
      std::unique_lock lock(mutex_);
      signal_.wait(lock, stop, [this] { return !pending_.empty(); });
      if (stop.stop_requested())
        return;
      auto job = pending_.front().lock();
      pending_.pop_front();
      lock.unlock();
      if (job) {
        try {
          job->Run(stop);
        } catch (const std::exception&) {
          // 预取失败不终止线程。call_once 允许真正可见时重试并沿播放器的错误路径上报。
        }
      }
    }
  }
};

}  // namespace anydiva::sprites

#endif  // ANYDIVA_SRC_SPRITES_SPRITE_DECODER_H_
