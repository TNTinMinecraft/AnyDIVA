#ifndef ANYDIVA_SRC_PLAYER_LIVE_CAST_H_
#define ANYDIVA_SRC_PLAYER_LIVE_CAST_H_

#include <memory>
#include <string>

#include <SDL3/SDL_events.h>

namespace anydiva {
class Library;
struct Rom;

namespace player {
struct Show;

/// 每场演出独占一个编辑会话。编辑器只管理候选阵容，资源的应用与撤销统一从这里进入。
class LiveCast {
 public:
  /// 仅统计最近一次成功变更中复用的旧资源，slots 的第 n 位代表舞台位置 n。
  struct ReuseStats {
    unsigned slots{}, draws{}, images{};
  };

  /// owner 必须比此会话存活更久，后台准备期间禁止移动演出对象。
  explicit LiveCast(Show& owner);
  /// 先通知后台取消并等待读取结束，再由主线程释放暂存的 GPU 对象。
  ~LiveCast();
  LiveCast(const LiveCast&) = delete;
  LiveCast& operator=(const LiveCast&) = delete;

  /// 从播放或暂停状态进入编辑器，clothes 为真时直接打开服装页。
  void Open(Library& library, bool clothes);
  /// 按当前编辑阶段分发快捷键，返回 false 时交给普通播放或音符判定。
  bool HandleKey(const SDL_KeyboardEvent& event, Library& library);
  /// 在场景提交之后调用，轮询后台结果并绘制编辑、进度或试穿面板之一。
  void Draw(Library& library, const Rom& rom);

  /// 失去焦点时撤销自动继续的意图，避免后台完成后自行恢复演出。
  void KeepPaused() noexcept { resume_after_edit_ = false; }

  /// 资源准备或等候主线程提交期间，丢弃普通演奏输入。
  bool Pending() const noexcept { return bool(job_); }

  /// 临时阵容已经显示，但尚未写入曲目偏好。
  bool Previewing() const noexcept { return bool(preview_); }

  /// 读取上次成功提交的复用数据，不向检查程序暴露可移动的资源。
  ReuseStats Retained() const noexcept { return stats_; }

 private:
  struct Prepared;
  struct Job;
  struct Preview;
  enum class Decision { kNone, kBack, kAccept, kCancel };

  Show& show_;
  bool resume_after_edit_{};
  bool preview_requested_{};
  Decision decision_{};
  ReuseStats stats_{};
  std::unique_ptr<Preview> preview_;
  std::unique_ptr<Job> job_;

  // 发起 CPU 资源读取。后台只读当前阵容的常量信息，不能创建或转移 bgfx 句柄。
  void begin(const Rom& rom, std::string cast, bool temporary);
  // 在渲染线程内先完成所有可能失败的分配，再移动未更改的资源。
  void Install(Prepared&& next, Library& library);
  // 沿反向索引移回借出的对象，保留原来的物理状态与镜头。
  void Rollback() noexcept;
  // 仅在打开编辑器前确实正在播放时恢复时钟。
  void Resume();
  // 绘制试穿工具栏，应用、退回编辑和取消分别决定是否写偏好或恢复原阵容。
  void DrawPreview(Library& library);
  // 消费已完成的任务或显示可取消的等待窗口，一帧最多检查一次。
  void Poll(Library& library);
};
}  // namespace player
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLAYER_LIVE_CAST_H_
