#ifndef ANYDIVA_SRC_PLAYER_SCENE_UPLOAD_H_
#define ANYDIVA_SRC_PLAYER_SCENE_UPLOAD_H_

#include <functional>
#include <string>

#include "pipeline/upload.h"
#include "scene/stages.h"

namespace anydiva {
struct ShowLoad;
class Renderer;
}  // namespace anydiva

namespace anydiva::player {
struct Show;

/// 渲染线程提交紧邻舞台，开场时等待近切包就绪，顺播时每帧只消耗少量预算。
/// 不改变正在采样的场次。独立截图、暂存的超预算场景和空舞台都不必额外等待。
bool PrepareNextStage(Show& show, double seconds, bool opening = false);

/// 保证当前舞台可立即绘制。定位或后台预取赶不上曲目时间时才同步完成剩余的提交。
void FinishStageUpload(StageFrame& frame);

/// 将候选舞台和演员作为一个上传任务。调用方持有 Stages 与演员，完成前禁止另行采样该舞台缓存。
/// 所有指针均指向候选资源，取消、上传失败或载入其他曲目时不接触当前画面。
class SceneUpload {
  StageFrame* frame_{};
  std::shared_ptr<GeometryUpload> background_;
  std::unique_ptr<GeometryUpload> performers_;

 public:
  /// 在后台按歌曲秒数定位，可单独准备舞台、演员或两者。同步采样保证指向请求的舞台。
  SceneUpload(Stages* stages, double seconds, StageScene* actors,
              const std::atomic_bool& cancelled);

  /// 主线程与当前帧共用时间预算。返回 true 时舞台已绑定新显存，演员数据转给调用方。
  bool Advance(std::unique_ptr<Geometry>& destination,
               std::chrono::microseconds budget);

  /// 返回当前舞台和演员上传是否已经完全交给 bgfx。不会推进上传或等待驱动。
  bool Ready() const noexcept;
};

/// 首次进入曲目和自动分支共用同一载入路径。演出地址固定，upload 先于借用的对象析构。
struct PreparedShow {
  std::unique_ptr<Show> show;
  std::shared_ptr<ShowLoad> progress;
  SceneUpload upload;

  /// 计算将在首帧显示的舞台和演员的材质。允许缺失舞台的曲目保留原来的警告和回退画面。
  PreparedShow(std::unique_ptr<Show> next, std::shared_ptr<ShowLoad> progress);
  ~PreparedShow();
  /// 备用分支不接管正在播放的音轨。离线抽帧由 FrameCapture 独立预热。
  enum class Output { kInteractive, kBuffered };
  /// 预算用尽时返回 false。交互播放还需完成冻结首帧后才能交出时钟。
  bool Advance(std::chrono::microseconds budget,
               Output output = Output::kInteractive);
  /// 在成功的 begin 之后提交冻结帧。加载页覆盖全部预热帧，capture 仅供回归截图。
  void SubmitOpening(Renderer& renderer,
                     const std::function<void()>& loading_overlay,
                     const std::string& capture = {});

  /// bgfx::frame 等待上一帧的渲染线程。连续完整提交覆盖首次上传和后续复用。
  static constexpr unsigned kRequiredFrames = 3;

  /// 资源、首帧和时钟都满足交接条件，且尚未取消或移交。
  bool CanStart() const noexcept;
  /// 在再次处理过 SDL 事件后移交一次。失焦或暂停重载时保持暂停。
  std::unique_ptr<Show> TakeOpening(bool keep_paused);

 private:
  unsigned opening_frames_{};
  bool waiting_{};
};

}  // namespace anydiva::player

#endif  // ANYDIVA_SRC_PLAYER_SCENE_UPLOAD_H_
