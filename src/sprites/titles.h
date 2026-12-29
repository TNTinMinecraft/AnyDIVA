#ifndef ANYDIVA_SRC_SPRITES_TITLES_H_
#define ANYDIVA_SRC_SPRITES_TITLES_H_

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "scene/scene.h"
#include "sprites/sprites_canvas.h"

namespace anydiva {

struct TitleStats {
  int layers{}, backgrounds{}, sprites{}, missing_layers{}, missing_sources{},
      failed_tiles{};
};

class Titles {
 public:
  /// 按 PV 号、谱面文件名和 DSC 分支解析。找不到对应曲目、谱面或图层时保持未激活状态。
  Titles(const std::filesystem::path& home, const std::filesystem::path& rom,
         int pv, int branch, const std::filesystem::path& chart);
  /// 使用已选定的谱面和分支时间轴构建直接读取 ROM 的图层索引，不持有输入参数的引用。
  /// language 仅切换存在整对翻译资源的二维演出。缺少翻译的场次仍从基础库读取。
  Titles(const std::filesystem::path& home, const Rom& rom, const Song& song,
         const ChartTimeline& timeline, std::string_view language = {});
  Titles(Titles&&) noexcept = default;
  Titles& operator=(Titles&&) noexcept = default;

  /// 当前曲目是否包含至少一个可解析的 AET 图层、静态背景或 DSC 编辑特效。
  bool Active() const { return state_ != nullptr; }

  /// 检查引用和图块解码，包含不可见的遮罩及当前分支使用的编辑特效。不会改变画面或时钟。
  TitleStats Verify() const;

  /// 按相对 MUSIC_PLAY 的秒数独立查询，不推进实播时钟。位 0 表示背景，位 1 表示前景。
  /// batch 允许各通道独立输出预乘命令，命令内图像借用至下一次 sample 或 Titles 销毁。
  /// 命令为空且对应位有效时读取 back/front 的 1280×720 直通 RGBA8。
  int Sample(double seconds, bool batch = false);
  /// 对最终场景采样。CPU 回退保留预乘颜色，纯加色图块的非零 RGB 不会遮挡背景。
  int SampleScene(double seconds, bool batch);
  /// 主视口连续提交。step 为当前拍 60 Hz 步长，暂停刷新传零。
  /// 场次动画在提交后用 step 推进下一拍。编辑特效在派发前按脚本秒差推进旧实例。
  /// aet_opacity 作用于场次、编辑特效与曲名，不影响独立背景、字幕和菜单。
  int SamplePlayback(double seconds, bool batch, float step,
                     float aet_opacity = 1.f);
  /// 清空播放游标。仅同一场演出内的定位保留已观察的编辑特效派发，其他重置清空历史。
  void ResetPlayback(bool keep_history = false) noexcept;
  /// 启用按时间预测的预取。只在真实演出加载时调用，离线资源检查不额外启动线程。
  void StartStreaming(double start_seconds);

  /// 预测完成的图块只借用至下一次采样，不能跨帧保存。
  std::span<const sprites::UpcomingSprite> Upcoming() const { return uploads_; }

  std::vector<sprites::Draw> back_draws, front_draws;
  SceneImage back, front;

 private:
  /// 更换输出格式时同步作废暂停帧和两侧画布的复用记录。
  int SampleAs(double seconds, bool batch, sprites::Canvas::Output output,
               bool playback);
  struct State;
  std::shared_ptr<State> state_;
  std::vector<sprites::UpcomingSprite> uploads_;
  int missing_layers_ = 0;
  std::optional<double> last_time_;
  bool last_batch_ = false;
  int flags_ = 0;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SPRITES_TITLES_H_
