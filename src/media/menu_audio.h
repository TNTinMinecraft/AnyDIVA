#ifndef ANYDIVA_SRC_MEDIA_MENU_AUDIO_H_
#define ANYDIVA_SRC_MEDIA_MENU_AUDIO_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "media/hit_selection.h"

namespace anydiva {

/// 菜单音频由主线程控制。主题和试听各有一个解码队列，SDL 回调只混合已就绪的样本。
class MenuAudio {
 public:
  /// 从 ROM 建立菜单主题与音效索引。silent 为真时不打开任何输出设备。
  explicit MenuAudio(const std::filesystem::path& rom_root,
                     bool silent = false);
  /// 等待设备回调退出，取消并收回后台解码线程。
  ~MenuAudio();
  /// 主线程切换输出，失败保留之前的路由。曲目和试听位置不重置。
  bool ChangeOutput(const std::string& name);
  MenuAudio(const MenuAudio&) = delete;
  MenuAudio& operator=(const MenuAudio&) = delete;

  /// ROM 中是否至少有一套主题文件。设备可用性由 DeviceId() 单独表示。
  bool Ready() const noexcept;
  /// 选择 0 Vox、1 verB 或 2 Future Tone。重复选择当前主题保留进度，解码失败返回 false。
  bool MenuBgm(int theme, bool fade = true) noexcept;
  /// 菜单换页使用异步接口。未缓存的主题交给后台解码，返回 true 仅代表请求已被接受。
  /// 试听期间新主题只更新恢复目标，不打断用户主动选择的试听。
  bool RequestTheme(int theme, bool fade = true) noexcept;
  enum class ThemeStatus { kIdle, kLoading, kReady, kFailed };
  /// 主线程调用 Update() 后可观察到完成或失败。失败时保留原主题，可重新申请同一项。
  ThemeStatus GetThemeStatus() const noexcept;
  /// 按 FARC 属性名叠加一次菜单音效。缺少资源、已挂起或非静音模式下无设备时返回 false。
  bool Operation(std::string_view name, float gain = 1.f) noexcept;
  /// 从当前选择的音效表试听一项，替换前一个候选，不中断主题及菜单操作音。
  /// 普通按键 ID 0 按演出编号和 Chart::label 查询标准音。
  bool PreviewHit(int category, int id, int pv = 0,
                  std::string_view difficulty = {}) noexcept;
  /// 仅停止第 3 组的按键音试听。
  void StopHitPreview() noexcept;
  /// 同步解码并循环播放。起点、长度以秒计，非正长度读到文件末尾，最多 600 秒。
  bool Preview(const std::filesystem::path& ogg, double start,
               double length) noexcept;
  /// 试听依次经历等待解码和提交播放。失败可重试，取消后恢复 Idle。
  enum class PreviewStatus { kIdle, kLoading, kPlaying, kFailed };
  /// 提交秒数区间，长度需在 (0,600]。返回 true 仅表示已受理，相同文件和区间复用原请求。
  bool RequestPreview(const std::filesystem::path& ogg, double start,
                      double length) noexcept;
  /// 从主线程读取最近请求的状态，解码结果经 Update() 提交后可见。
  PreviewStatus GetPreviewStatus() const noexcept;
  /// 作废待处理的请求，淡出正在试听的片段，可选恢复之前选定的主题。
  void StopPreview(bool restore_theme = true) noexcept;
  /// 立即清空音乐和操作音，保留设备、音量和已解码的主题缓存。
  void Stop() noexcept;
  /// 演出接管输出前关闭菜单设备。保留主题进度，丢弃试听及短音效。
  void Suspend() noexcept;
  /// 菜单每帧调用，解除挂起并提交最新主题和试听结果。旧请求即使解码完成也不会生效。
  void Update() noexcept;
  /// 返回 SDL 输出实例 ID，零表示未打开设备。
  std::uint32_t DeviceId() const noexcept;
  /// 只处理当前输出的移除事件，保留音乐游标，丢弃未结束的操作音。
  bool DeviceRemoved(std::uint32_t id) noexcept;
  /// 设备新增时尝试重新打开默认输出，返回是否成功重连。
  bool DeviceAdded() noexcept;
  /// 三组音量限于 [0,1]。歌曲试听共用 BGM 音量，菜单操作使用 SE，按键试听使用打击音量。
  void SetVolumes(float bgm, float se, float button) noexcept;
  /// 当前菜单音乐和试听音量。
  float BgmVolume() const noexcept;
  /// 当前菜单操作音量。
  float SeVolume() const noexcept;
  /// 按键试听与演奏的打击音量。
  float ButtonVolume() const noexcept;
  /// 当前主题编号，进入试听后仍保留。
  int Theme() const noexcept;
  /// 是否存在活动音乐、淡出尾音或操作音。挂起时始终返回 false。
  bool Active() const noexcept;
  /// 最近载入的声音是否含非静音样本且混音器仍活动，不反映物理设备的实际响度。
  bool HasSignal() const noexcept;
  /// 当前曲目的循环区间 [起点,终点)，单位为相对源文件开头的秒数。
  std::pair<double, double> LoopSeconds() const noexcept;
  /// 只允许静音实例离线推进。输出为 44.1 kHz 双声道交错样本，空或非整帧缓冲区返回 false。
  bool MixOffline(std::span<std::int16_t> stereo) noexcept;
  /// 下一次混音的源位置，以 44.1 kHz 立体声帧计，已包含试听起点偏移。
  std::size_t FramePosition() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MEDIA_MENU_AUDIO_H_
