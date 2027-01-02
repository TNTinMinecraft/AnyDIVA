#ifndef ANYDIVA_SRC_PLAYER_PLAYER_H_
#define ANYDIVA_SRC_PLAYER_PLAYER_H_

#include <functional>
#include <memory>

#include "resources/asset_io.h"
#include "resources/rom.h"
#include "scene/stage_formats.h"

namespace anydiva {
struct Preferences;
/// 选曲界面、MV 鉴赏、正式演奏和无失败练习共用同一套启动流程。
enum class Mode { kLibrary, kMovie, kRhythm, kPractice };

/// 命令行与用户偏好合并后的启动参数。start 与 samples 为秒，offset 为输入补偿毫秒。
struct Options {
  std::shared_ptr<Preferences> prefs;
  std::filesystem::path home, rom, font, output;
  /// home 只作为安装和相对资源路径的基准，data_dir 供偏好、成绩、设计与日志使用。
  std::filesystem::path data_dir;
  const std::filesystem::path& DataDirectory() const {
    return data_dir.empty() ? home : data_dir;
  }
  AssetOptions assets;
  // 文档提供方不提供可重新打开的磁盘路径。由宿主选择目录并重建只读挂载。
  std::function<void()> pick_directory;
  std::function<void()> touch_feedback;  ///< 宿主提供的触屏短振。
  std::function<Rom(const AssetOptions&)> open_assets;
  /// 重挂成功后在主线程通知宿主补齐新曲库字形，不能在加载线程访问 ImGui。
  std::function<void(const Rom&)> assets_loaded;
  float touch_scale{};  ///< 触屏布局的像素密度，0 沿用桌面控件。
  std::string backend = "auto", difficulty, cast, action, omit, menu;
  /// 规范化后的 ROM 语言目录代码。空表示命令行未指定，允许载入用户偏好。
  std::string menu_language;
  int aa = -1, scale = -1, debug_tab{};
  bool rig{}, magnifier{}, mm_sss{};
  int pv{}, branch = 1, offset{}, msaa{};
  /// 交互窗口使用 SDL 逻辑尺寸，离线抽帧使用目标像素尺寸。
  int width = 1280, height = 720;
  bool explicit_resolution = false;
  bool fullscreen{};  ///< 启动时进入桌面全屏，沿用当前显示器模式。
  bool lyrics = true;
  bool mod_lyrics{};     ///< 仅显式请求时为无歌词指令的模组谱面绑定外置时间表。
  bool standard_cast{};  ///< 仅覆盖本次启动选中的歌曲，保留每个位置的原角色。
  bool alternate_pv{};   ///< 等价于 ROM 开始设置中的更换 PV，只影响鉴赏。
  bool auto_branch{};  // 仅演奏和练习按特殊目标判定选择分支，MV 仍使用 branch。
  bool
      replay_misses{};  ///< 离线普通演奏，不切歌且不送任何输入，供 HUD 逐帧对照。
  bool check{}, muted{}, debug{}, pipeline{}, buffers{}, inspect_fx{},
      toon = true, actors = true, stage = true, video = true;
  bool clean{}, cpu_aet{}, aet = true;
  int frames{};
  bool capture_each{};  ///< 连续回放逐拍导出。默认仅保留末帧。
  int trace_frames{};   ///< 按真实播放时钟记录的主画面数，零为关闭。
  bool trace_sync{};    ///< 从头到尾记录 MV，静音时仍使用真实音频设备。
  float trace_volume{1.f};  ///< 只读取演出音量，整曲检查不持有可写的玩家偏好。
  bool Tracing() const { return trace_sync || trace_frames > 0; }
  // 整曲静音检查仍要测量真实出队。普通静音和离线检查无需打开设备。
  bool NeedsAudioOutput() const { return !check && (!muted || trace_sync); }
  int test_scale{};  ///< 仅供显示诊断指定逻辑尺寸到像素的倍率。零使用实际屏幕。
  /// 连续抽帧的渲染频率，与 ROM 动画和物理的固定步长相互独立。
  double capture_fps = 60;
  /// 可选的测光频率上限。负值沿用管线设置，零表示不限制。
  int meter_hz = -1;
  double start{};
  Mode mode = Mode::kLibrary;
  std::vector<double> samples;
  /// 可选的严格递增脚本时刻序列。按原间隔推进，不重置演出历史。
  std::vector<double> frame_times;
  /// 若非空，frame_times 是 DSC 起点起算的秒数。倍率逐拍独立，不从时差拟合。
  std::vector<float> measured_ratios;
  std::vector<float>
      camera_steps;  ///< 独立相机步长，秒。空表使用相邻脚本时间。
  std::vector<double> sample_steps;  ///< 对应每个独立截图的最后一轮实测秒数。
  /// 由桌面会话在启动加载任务前写入。独立于命令行和持久化偏好。
  StageFormats stage_formats;
};

class Renderer;
/// Android Surface 即将释放时，先结束所有借用渲染器的菜单、演出和异步任务。
enum class PlayerExit { kQuit, kBackground, kDirectory };
PlayerExit RunPlayer(Rom library, const Options& opts, Renderer& renderer);

/// 桌面会话接管初始挂载，使切换语言或 DLC 后可以释放旧曲库。
int Run(Rom library, const Options& opts);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLAYER_PLAYER_H_
