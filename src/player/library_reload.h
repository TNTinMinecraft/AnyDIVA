#ifndef ANYDIVA_SRC_PLAYER_LIBRARY_RELOAD_H_
#define ANYDIVA_SRC_PLAYER_LIBRARY_RELOAD_H_

#include <future>
#include <memory>
#include <optional>

#include "gameplay/scores.h"
#include "menu/library.h"
#include "player/player.h"

namespace anydiva::player {

/// 一次挂载的全部借用关系。菜单最先销毁，试听线程和头像缓存退出后才能释放资源表。
struct LibraryState {
  Rom rom;
  Options options;
  Scores scores;
  Library menu;

  /// 对象始终在堆上原地构造，菜单保存的引用不随挂载切换而移动。
  LibraryState(Rom source, const Options& settings);
  LibraryState(const LibraryState&) = delete;
  LibraryState& operator=(const LibraryState&) = delete;
};

/// 主线程在两帧之间提交挂载。后台任务只读目录与挂载参数的副本。
class LibraryHost {
 public:
  enum class Result { kIdle, kPending, kCancelled, kFailed, kCommitted };

  /// session 由播放器持有，地址固定，供截图与后续演出共用。
  LibraryHost(Rom source, Options& session);

  LibraryState* operator->() const { return current_.get(); }

  bool Pending() const { return pending_.valid(); }

  /// 只在没有演出、分支加载或曲目上传时调用。非空闲结果均消耗本帧选曲输入。
  Result Update();

 private:
  /// 设置草稿只应用于候选，失败时旧菜单仍可用原来的虚拟路径打开文件。
  void Commit(Rom next);

  // 如果玩家保留了临时回退位置，重新启用 DLC 时也恢复原曲和难度。
  struct HiddenSelection {
    int pv, level;
    int replacement, replacement_level;
  };

  std::optional<HiddenSelection> hidden_;
  Options& session_;
  std::unique_ptr<LibraryState> current_;
  std::optional<AssetReload> request_;
  // 最后声明以便退出时先等待索引线程。线程从不访问 SDL、bgfx 或当前界面。
  std::future<Rom> pending_;
};
}  // namespace anydiva::player

#endif  // ANYDIVA_SRC_PLAYER_LIBRARY_RELOAD_H_
