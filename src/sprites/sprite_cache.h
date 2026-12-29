#ifndef ANYDIVA_SRC_SPRITES_SPRITE_CACHE_H_
#define ANYDIVA_SRC_SPRITES_SPRITE_CACHE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "scene/scene.h"
#include "sprites/sprite_decoder.h"
#include "sprites/sprites.h"
#include "sprites/sprites_canvas.h"

namespace anydiva::sprites {

/// 演出独占 CPU 图块缓存。前后景共用像素，遮罩、预乘方式不同的图块不能互换。
class SpriteCache {
  using Key = std::pair<const Tile*, Pixels>;

  struct Entry {
    SceneImage image;
    std::shared_ptr<SpriteDecoder::Job> job;
    std::uint64_t age{};
    std::array<double, 2> last{-1e10, -1e10};
    std::size_t bytes{};
  };

  struct Hint {
    Key key;
    double time{};
    bool front{};
  };

  static constexpr std::size_t kBudget = 192u << 20;
  std::map<Key, Entry> entries_;
  std::deque<Hint> hints_;
  std::size_t bytes_{};
  std::uint64_t generation_{}, next_image_{};
  SpriteDecoder decoder_;

  /// 只在实际可见时淘汰非本帧图块。预测不能挤掉当前帧，也不能使上一帧 Draw 的地址失效。
  void MakeRoom(std::size_t incoming) {
    while (bytes_ + incoming > kBudget) {
      auto victim = entries_.end();
      for (auto p = entries_.begin(); p != entries_.end(); ++p) {
        if (p->second.age < generation_ &&
            (victim == entries_.end() || p->second.age < victim->second.age))
          victim = p;
      }
      if (victim == entries_.end())
        break;
      prev_back.clear();
      prev_front.clear();
      if (victim->second.job)
        victim->second.job->Cancel();
      bytes_ -= victim->second.bytes;
      entries_.erase(victim);
    }
  }

  /// 只有调用线程发布 revision。后台完成顺序不能使正在绘制的图块换地址或重用旧版本。
  const SceneImage* Resolve(Entry& value, bool wait) {
    if (value.job) {
      if (!value.job->Consume(value.image, wait))
        return nullptr;
      value.job.reset();
      value.image.revision = ++next_image_;
    }
    return value.image.width ? &value.image : nullptr;
  }

 public:
  std::vector<Draw> prev_back, prev_front;

  /// 进入当前帧后，实际绘制引用过的图块都保护至下一次采样。
  void begin() { ++generation_; }

  /// 跳转仅取消未发布任务。已完成并使用过的像素保留，倒放或反复播放时仍能复用。
  void ResetForecast() {
    hints_.clear();
    decoder_.DiscardPending();
    std::erase_if(entries_, [&](auto& pair) {
      auto& value = pair.second;
      value.last.fill(-1e10);
      if (!value.job)
        return false;
      value.job->Cancel();
      bytes_ -= value.bytes;
      return true;
    });
  }

  /// time 为即将可见的演出秒数。只记录连续曝光的第一帧，小于 4 KiB 的图块按需上传。
  void Predict(const Tile& tile, Pixels usage, double time, bool front) {
    const std::size_t size = std::size_t(tile.width) * tile.height * 4;
    if (size < 4096)
      return;
    const Key key{&tile, usage};
    auto it = entries_.find(key);
    if (it == entries_.end()) {
      if (bytes_ + size > kBudget)
        return;
      auto job = decoder_.Request(tile, usage);
      if (!job)
        return;
      it = entries_.try_emplace(key).first;
      it->second.job = std::move(job);
      it->second.bytes = size;
      bytes_ += size;
    }
    double& previous = it->second.last[front];
    if (time - previous > .05)
      hints_.push_back({key, time, front});
    previous = time;
  }

  /// 按使用时间给渲染线程提供已就绪的图块，未完成任务不阻塞本帧。借用截止下次采样。
  void Ready(double time, std::vector<UpcomingSprite>& output) {
    output.clear();
    while (!hints_.empty() && hints_.front().time <= time)
      hints_.pop_front();
    for (auto& hint : hints_) {
      auto it = entries_.find(hint.key);
      if (it == entries_.end())
        continue;
      if (auto image = Resolve(it->second, false))
        output.push_back({image, hint.front});
    }
  }

  /// 首次定位或预测窗口之外的命中仍需完整显示，未命中时同步解码同一原始图块。
  const SceneImage* GetPixels(const Tile& tile, Pixels usage) {
    auto [it, first] = entries_.try_emplace(Key{&tile, usage});
    auto& value = it->second;
    value.age = generation_;
    if (first) {
      value.bytes = std::size_t(tile.width) * tile.height * 4;
      MakeRoom(value.bytes);
      value.image = DecodeSprite(tile, usage);
      value.image.revision = ++next_image_;
      bytes_ += value.bytes;
    }
    return Resolve(value, true);
  }
};

}  // namespace anydiva::sprites

#endif  // ANYDIVA_SRC_SPRITES_SPRITE_CACHE_H_
