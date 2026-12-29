#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_SEQUENCE_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_SEQUENCE_H_

#include <algorithm>
#include <cstddef>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace anydiva::rig::physics_detail {

/// 4C6AE0 的整数帧连续预演。一次计划对应同一演员、同一动作的一批候选。
/// 调用者按动作清空 seen，逐条处理 osage_init 后再传脚本组，沿用原列表首项舞台。
/// 只保存去重后的目标，不分配整段轨迹。动作是否走此分支由调用者决定。
class SequencePlan {
 public:
  /// frames 是 MOT 的 16 位帧数，含重复的末帧，至少为 2。首目标前的推进次数
  /// 包含目标本身，非正值使用 60。目标仅接受 float 可精确表示的连续非负整数。
  /// 限制单批候选和首段各 65535 项、总推进 131070 步。越界整批拒绝，不污染 seen。
  SequencePlan(int frames, int iterations, std::span<const int> targets,
               std::set<int>& seen) {
    constexpr int kMaxFrames = 65535;
    constexpr int kMaxSteps = 2 * kMaxFrames;
    if (frames < 2 || frames > kMaxFrames || iterations > kMaxFrames ||
        targets.empty() || targets.size() > kMaxFrames)
      return;
    length_ = frames - 1;
    const int count = iterations > 0 ? iterations : 60;
    int steps = count;
    std::set<int> accepted;
    std::vector<int> ordered;
    for (int target : targets) {
      if (target < 0 || target > (1 << 24))
        return;
      // 4C6BC5 在归一化和查重之前判断。2L 也归到零，但本身不要求末帧别名。
      if (target == length_)
        end_alias_ = true;
      const int frame = target % length_;
      if (seen.contains(frame) || !accepted.insert(frame).second)
        continue;
      // 递增目标逐帧追到指定帧，逆序目标直接跳到该帧。先核算整组再提交。
      if (!ordered.empty())
        steps += std::max(1, frame - ordered.back());
      if (steps > kMaxSteps)
        return;
      ordered.push_back(frame);
    }
    if (ordered.empty())
      return;
    seen.merge(accepted);
    targets_ = std::move(ordered);
    lead_ = count - 1;
    current_ = (targets_.front() - lead_) % length_;
    if (current_ < 0)
      current_ += length_;
    previous_ = current_ ? current_ - 1 : length_ - 1;
  }

  /// 4F5BC0 在开始推进前采样的准备帧。整个计划期间不变，无目标时为 −1。
  int Previous() const { return previous_; }

  /// 无待处理的目标或所有目标都已输出时返回 true。
  bool Empty() const { return index_ == targets_.size(); }

  /// 输出一次动作推进。wrapped 表示在本帧前执行 4F5D50，首轮和逆序跳转不置位。
  /// save 表示本轮结束后保存当前帧，alias 要求先存末帧别名。两者都不附加预热。
  /// 返回 false 时不改四个输出。
  bool Next(int& frame, bool& wrapped, bool& save, bool& alias) {
    if (Empty())
      return false;
    frame = current_;
    wrapped = wrapped_;
    save = lead_ == 0 && frame == targets_[index_];
    alias = save && frame == 0 && end_alias_;
    int next = frame + 1;
    if (lead_ > 0) {
      --lead_;
    } else {
      if (save)
        ++index_;
      if (Empty())
        return true;
      // 4C6E76 先按下一目标截短，再检查回绕。向后跳由 4F5D40 处理。
      next = std::min(next, targets_[index_]);
    }
    wrapped_ = next >= length_;
    current_ = wrapped_ ? 0 : next;
    return true;
  }

 private:
  std::vector<int> targets_;
  std::size_t index_{};
  int length_{}, lead_{}, current_{}, previous_ = -1;
  bool end_alias_{}, wrapped_{};
};

}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_SEQUENCE_H_
