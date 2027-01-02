#ifndef ANYDIVA_SRC_MENU_GALLERY_H_
#define ANYDIVA_SRC_MENU_GALLERY_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <SDL3/SDL_keycode.h>

namespace anydiva {

struct Rom;
struct Options;
class Scores;

class Gallery {
 public:
  enum class Page { kTheater, kRecords, kRanking, kTutorial, kStaff, kLicense };

  struct Selection {
    int pv, level;
    bool tutorial;
  };

  /// 已交付节目的实际来源。字幕页的 movie 为 -1，duration 以秒为单位。
  struct PlaybackInfo {
    Page page;
    int movie;
    double duration;
    bool operator==(const PlaybackInfo&) const = default;
  };

  /// 借用 ROM、启动选项和本地成绩，三者须覆盖整个画廊生命周期。
  Gallery(const Rom&, const Options&, const Scores&);
  /// 在渲染设备和 SDL 仍有效时调用。撤销后台任务，并在这里等待最后一次解码释放资源。
  ~Gallery();
  /// 进入指定页面。stageVolume 为 0–1 播放音量，切页时清除上页筛选状态。
  void Open(Page page, float stage_volume);
  /// 从曲库进入时取当前菜单语言快照，切页时沿用，避免回退到启动参数中的旧语言。
  void Open(Page page, float stage_volume, std::string_view menu_language);
  /// 直接进入影片或字幕播放，结束后退出画廊。影片索引钳到可用范围。
  void Play(Page page, int movie = 0);
  /// 仅接管 CPU 播放数据，返回实际节目和总时长，不上传纹理或开始计时。无节目或尚未完成时返回空。
  /// 实时模式轮询，检查模式等待就绪。失败在主线程抛出一次，调用方可重新申请播放。
  std::optional<PlaybackInfo> PreparePlayback();
  /// 暂停声音、释放已上传纹理并撤销未完成的加载。后台回收旧播放器，无需在界面线程等待。
  void Close();
  /// 画廊页面或直接播放占用当前输入时为 true。
  bool Active() const;
  /// 已经发起加载即为 true，暂停时保持 true。
  bool Playing() const;
  /// 暂停状态也可在加载期间设置，资源就绪后沿用。
  bool Paused() const;
  /// 仅暂停正在加载或播放的项目，重复调用不会恢复播放。
  void Pause();
  /// SDL 移除当前音频设备时显示控制栏并返回 true，忽略其他设备。
  bool DeviceRemoved(std::uint32_t id) noexcept;
  /// 处理画廊导航。播放异常时停止当前项目，并在页面内提示。
  void Key(SDL_Keycode);
  /// 在主线程接收加载结果并上传纹理。直接播放失败时将错误传回调用者。
  void Draw(std::string& error);
  /// 一次性取走选中的曲目和难度，无操作时返回空值。
  std::optional<Selection> Take();

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_GALLERY_H_
