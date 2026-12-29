#ifndef ANYDIVA_SRC_PLAYER_BRANCH_H_
#define ANYDIVA_SRC_PLAYER_BRANCH_H_

#include <future>
#include <memory>
#include <optional>
#include <string>

namespace anydiva {
struct Rom;
struct ShowLoad;
class RhythmGame;

namespace player {
struct Show;
struct PreparedShow;

/// 一次演出只有一个音频设备和判定对象。备用分支独占自己的时间轴、场景和已混音样本。
/// Session 在输入处理后、提交场景前轮询。所有权转移发生在主线程，加载线程不访问当前场景。
class BranchSwitch {
 public:
  BranchSwitch();
  /// 停止读取并等待任务退出，必须早于 Renderer 和 Rom 析构。
  ~BranchSwitch();
  BranchSwitch(const BranchSwitch&) = delete;
  BranchSwitch& operator=(const BranchSwitch&) = delete;

  /// 演奏到特殊目标前开始准备，在目标成功后切换。试穿期间不能替换持有编辑器的 Show。
  void Update(std::unique_ptr<Show>& active, const Rom& rom, bool editing);
  /// 切歌或退出时回收备用分支及其显存。已取消的工作线程不再接管资源。
  void Reset() noexcept;

  /// 只供状态检查，返回 true 表示备用的 CPU 数据和所需显存均已准备完成。
  bool Ready() const noexcept { return standby_ != nullptr; }

 private:
  std::unique_ptr<Show> standby_;
  std::unique_ptr<PreparedShow> uploading_;
  std::shared_ptr<ShowLoad> progress_;
  std::future<std::unique_ptr<PreparedShow>> pending_;
  std::string preparing_cast_;
  std::optional<std::string> failed_cast_;
  const RhythmGame* round_{};
  unsigned long long serial_{};

  // 仅向后台传递请求副本、不可变 ROM 和应用启动参数，不在任务中引用活动的 Show。
  void begin(const Show& active, const Rom& rom, double gate);
  // 验证两路谱面一致，接管候选资源。后续分帧提交结束前不替换现有演出。
  void Accept(const Show& active, std::unique_ptr<PreparedShow> result);
  // 交换显示分支与 PCM。保留输入状态、计分、播放设备、视频解码器和用户刚刚调整的画质。
  void Activate(std::unique_ptr<Show>& active);
};
}  // namespace player
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLAYER_BRANCH_H_
