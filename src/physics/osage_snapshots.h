#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_SNAPSHOTS_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_SNAPSHOTS_H_

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "physics/osage_transition.h"

namespace anydiva::rig::physics_detail {

/// 每个 OSG 块独立持有一棵快照树。所有长度和视图只含自由点，不含挂点。
/// 树仅保存局部位置、速度、角度和推进长度，碰撞状态和动作外力由调用方管理。
class OsageSnapshots {
 public:
  enum class Lookup { kMissing, kCountMismatch, kMatch };
  enum class Result { kNone, kLocal, kSnapshot };

  /// 480F23 同键保存替换整份载荷。挂起的是树项，消费前发生的同键更新应当可见。
  void Save(OsageKey key, std::span<const OsageLocal> nodes) {
    entries_.insert_or_assign(
        key, std::vector<OsageLocal>(nodes.begin(), nodes.end()));
  }

  /// 594210 无键请求只置位，保留先前命中的快照。
  void Request() { requested_ = true; }

  /// 170D054A 先请求再精确查找。键缺失或自由点数不符均不撤销已有挂起项。
  Lookup Request(OsageKey key, std::size_t free_count) {
    Request();
    const auto it = entries_.find(key);
    if (it == entries_.end())
      return Lookup::kMissing;
    if (it->second.size() != free_count)
      return Lookup::kCountMismatch;
    pending_ = key;
    return Lookup::kMatch;
  }

  /// 47EF15 每轮至多恢复一次。非 kNone 时调用方仍需按当前父骨变换局部点与速度。
  /// 若挂起后装备长度变化，安全保留目标的局部副本，不执行部分覆盖。
  Result Consume(std::span<OsageLocal> local) {
    if (!requested_ || restored_)
      return Result::kNone;
    restored_ = true;
    if (!pending_)
      return Result::kLocal;
    const auto it = entries_.find(*pending_);
    pending_.reset();
    if (it == entries_.end() || it->second.size() != local.size())
      return Result::kLocal;
    std::copy(it->second.begin(), it->second.end(), local.begin());
    return Result::kSnapshot;
  }

  /// 4802DA 只清本轮标记。若整轮跳过消费，未用的快照仍然挂起。
  void Finish() {
    requested_ = false;
    restored_ = false;
  }

  /// 48131F / 48140F 卸载发链时同时丢弃预演树、挂起项和本轮标记。
  void Reset() {
    Finish();
    pending_.reset();
    entries_.clear();
  }

  bool Requested() const { return requested_; }

  bool Restored() const { return restored_; }

  std::optional<OsageKey> Pending() const { return pending_; }

  std::size_t Size() const { return entries_.size(); }

  bool Contains(OsageKey key) const { return entries_.contains(key); }

 private:
  std::map<OsageKey, std::vector<OsageLocal>> entries_;
  // 用键表示原版的列表描述符，避免回跳检查点复制后指向另一棵树。
  std::optional<OsageKey> pending_;
  bool requested_ = false;
  bool restored_ = false;
};
}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_SNAPSHOTS_H_
