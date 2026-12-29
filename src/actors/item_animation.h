#ifndef ANYDIVA_SRC_ACTORS_ITEM_ANIMATION_H_
#define ANYDIVA_SRC_ACTORS_ITEM_ANIMATION_H_

#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "resources/dsc.h"

namespace anydiva {

/// 61 的启用和显示相互独立。origin 是相对音轨起点的秒数，其余量为 A3DA 局部帧。
struct ItemAnimationState {
  bool enabled{}, visible = true;
  double origin{};
  float frame{}, limit = -1.f;
};

/// 单个演员和道具键的 ITEM_ANIM 时钟。装配只保留已选分支上的有效指令。
class ItemAnimationClock {
 public:
  /// 为实际绑定的演员道具保存标识。独立测试脚本时可以不提供 AUTH UID。
  ItemAnimationClock(std::span<const ItemAnimation> cues, int slot, int key,
                     int uid = -1);

  int Slot() const { return slot_; }

  int Key() const { return key_; }

  int Uid() const { return uid_; }

  bool Empty() const { return events_.empty(); }

  /// 正常播放使用演员本拍倍率。请求帧覆盖本拍累加，跳转和重播重新定位。
  void Advance(double seconds, float ratio);
  /// 同一时刻的骨架和实例共享派发结果。其他时刻只读重建，不改变播放状态。
  ItemAnimationState At(double seconds) const;

  /// 停止或主动定位时丢弃实播历史，保留不可变的脚本轨道。
  void Reset() { previous_.reset(); }

 private:
  struct Event {
    double time;
    ItemAnimationState state;
    double requested_at;
    bool sync;
  };

  const Event* Last(double seconds) const;
  int slot_, key_, uid_;
  std::vector<Event> events_;
  std::optional<double> previous_;
  ItemAnimationState current_;
};

/// 85 只改动画的附加矩阵。剪辑归属、节点动画和淡入淡出仍属于原演员。
class ItemBinding {
 public:
  /// 仅为实际装入的动画建立轨道，忽略其他槽、其他键和无效键。
  ItemBinding(std::span<const ItemAttachment> cues, int slot, int key);
  /// 装配时默认附着。随机访问与逐拍播放均按时间和同刻的脚本原序取最后值。
  bool FollowsActor(double time) const;

 private:
  std::vector<ItemAttachment> changes_;
};

/// 76 的下标指向校验后的向量。无效源条目先跳过，之后失效的句柄保留原槽位。
struct InstrumentClip {
  double begin, size;
  bool valid = true;
};

/// 演员脚本缓存与已启用的乐器分开。选择越界时旧下标可能仍在，旧动画已停。
struct InstrumentState {
  int requested = -1;
  float rate = 1.f;
  int selected = -1;
  bool enabled{}, visible{};
  double start{}, frame{};

  /// 只有 -1 清活动位。其它负值也停用动画，但保留活动请求。
  bool ActiveRequest() const { return requested != -1; }

  /// 按歌曲秒数取局部帧。显隐不影响时钟，重选同一件乐器会重新锁定动作帧。
  double FrameAt(double time, const InstrumentClip& clip) const;
};

/// 以装配时刻的动作片段长度建立独立乐器事件。生成后不借用演员、脚本或 ROM。
class InstrumentTrack {
 public:
  /// motion_frames 接收 DSC 的动作键。空演员不接收请求，后三位演员只有脚本缓存。
  InstrumentTrack(const ChartTimeline& timeline, int slot, bool actor_ready,
                  std::span<const InstrumentClip> clips,
                  const std::function<int(int)>& motion_frames);

  /// 返回采样时刻之前最后一次写入的状态，首条之前返回未选中。
  InstrumentState At(double time) const;

  /// 从已启用的时间段中生成单件乐器的显示和隐藏边界，供 A3DA 调度。
  struct Event {
    double time;
    InstrumentState state;
  };

  std::span<const Event> Events() const { return events_; }

 private:
  std::vector<Event> events_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_ITEM_ANIMATION_H_
