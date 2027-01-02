#ifndef ANYDIVA_SRC_PLAYER_SHOW_H_
#define ANYDIVA_SRC_PLAYER_SHOW_H_

#include "debug/playback_debug.h"
#include "effects/effects.h"
#include "gameplay/rhythm.h"
#include "menu/library.h"
#include "player/actor_clock.h"
#include "player/camera_timer.h"
#include "player/live_cast.h"
#include "resources/dsc.h"
#include "resources/edit_camera_clock.h"
#include "scene/camera_angles.h"
#include "scene/render_params.h"

namespace anydiva {
class HitSound;
class HudRom;
struct RhythmInput;
class RhythmHud;
class Stages;
class Titles;
class Captions;
struct ShowLoad;
enum class InputContext : uint8_t;

namespace player {

/// 单首演出内部状态。构造阶段可在后台解码，交付后仅由渲染线程采样、处理输入及销毁。
/// 资源按依赖先后声明，Live 会话最先析构，避免后台访问已释放的角色或时间轴。
struct Show {
  Request request;
  const Options& opts;
  const Rom& source_rom;  ///< 演出期间只读，历史照片按当前 Live 阵容单独装配。
  ChartTimeline timeline;
  std::unique_ptr<RenderParamTrack> params;
  CameraAngles camera_angles;
  CameraTrack cameras;
  std::unique_ptr<Stages> stages;
  std::unique_ptr<Actors> actors;
  std::unique_ptr<Audio> audio;
  std::unique_ptr<HitSound> hit;
  std::unique_ptr<Movie> movie;
  std::unique_ptr<Movie>
      second_movie;  ///< 仅脚本引用槽一且文件不同才创建，分支交接时转移。
  std::unique_ptr<RhythmGame> game;
  std::unique_ptr<Geometry> geometry;
  std::unique_ptr<Titles> titles;
  std::unique_ptr<Captions> captions;
  ShowEffects effects;
  std::unique_ptr<SceneFx> fx;
  std::unique_ptr<RhythmHud> hud;
  // 仅从曲库单首鉴赏会进入 MV 结束页。按钮贴图归 HudRom，GPU 缓存在图集前销毁。
  std::unique_ptr<HudRom> movie_actions;
  AetLayer movie_action_layer;
  int movie_choice{};
  double movie_result_since = -1.;

  // 解码帧和 AET 的 CPU 采样时间独立于监视器取景时间，换帧才上传。
  VideoFrame video;
  Texture back, front;
  AetLayer back_layer, front_layer;
  VideoLayer movie_layer = VideoLayer::kHidden;
  int uploaded = -1;
  int uploaded_slot = -1;  ///< 两个源在同一帧号时仍须重新上传像素。
  double title_time = -999;
  float title_opacity = 1.f;  // 暂停切换画风时 CPU 合成也要重新上传。
  /// 仅用于原版时钟记录的离线回放，由 FrameCapture 在每拍开始前设置。
  float measured_step{};
  CameraTimer camera_timer;
  float camera_step{};
  ActorClock actor_clock;
  CaptureClock capture_clock;
  DscAlphaClock alpha_clock;
  PostProcessClock post_clock;
  int pose_steps{};    ///< 本次主视口实际提交的姿态步数，含补步。
  float pose_ratio{};  ///< 末次提交倍率，零表示定位或原样复用。
  EditCameraClock camera_clock;
  LyricClock lyric_clock;
  double sampled = ActorClock::kUnseen;
  double last_frame = -1e10;
  size_t photo_cursor{};
  int photo_pose_steps{};  ///< 最近一次定位重建的历史姿态数量，不计主画面。
  double photo_pose_time = ActorClock::kUnseen;
  bool reset_meter = true;
  bool was_monitor{};
  bool
      settle_movie{};  // 显式跳转后等待目标帧。拖动期间只更新预览，松开时再精确定位。
  bool
      settle_stage{};  // 取景和主画面可能并非同一时刻，只有主画面才消费舞台定位请求。
  int capture_mode = -1;

  // 时钟均以秒为单位，只有输入校准 offset 采用毫秒。down 保留实际键位，允许双手同键。
  std::string warning, level;
  int offset, mixed_sounds{};
  unsigned down{};
  RhythmInputFrame frame_input{};
  bool reset_input{};  ///< 重试必须撤销上一局来源，包括由鼠标触发的重试。
  std::optional<double>
      rhythm_clock;  ///< 上次有效采样的音轨秒，暂停或重试时失效。
  double lead{};
  bool leave{}, finished{}, new_best{};
  bool restart_pending{};  ///< 重试已复位，下一次主循环须先预热再恢复时钟。
  int branch_request{}, pause_choice{};

  // ImGui 的可见性、播放状态与画面风格相互独立，隐藏面板不应改变播放进度。
  PlaybackDebug playback;
  bool fixed{}, debug{}, lyrics = true, controls = true, toon;
  bool pipeline{}, show_panels = true, dragging_time{}, resume_after_drag{};
  enum class Editor { kClosed, kCharacter, kCostume };
  Editor open_editor{};
  std::string notice;
  double notice_until{};
  LiveCast live{*this};

  enum class Purpose { kPlayback, kAlternateBranch };
  /// 按请求解析一首歌，calibration 是输入补偿毫秒值。备用分支只预混 PCM，不创建第二个声卡或视频解码器。
  Show(Request req, const Rom& rom, const Options& options, int calibration,
       ShowLoad* progress = nullptr, Purpose purpose = Purpose::kPlayback);
  /// 主线程在 Renderer 之前释放本场演出，尚未上传的取消任务也能安全释放。
  ~Show();
  Show(const Show&) = delete;
  Show& operator=(const Show&) = delete;

  /// 以最终角色代号选择镜头轨，保留曲库原始阵容不变。
  static CameraTrack CameraFor(const fs::path& root, Song song,
                               const SlotNames& outfits);
  /// 在控制台与本场诊断页保留可恢复的资源错误。
  void Warn(std::string message);
  /// 检查开场帧实际依赖的资源。只检查当前可见内容，不等待未来场景的预取。
  bool OpeningReady(double time) const;
  /// 切换后清除按键保持状态，避免暂停前的 HOLD 泄漏到后续判定。
  void Pause(bool value);
  /// MV 回到零秒。演奏从脚本开头或指定的练习起点开始新一局。
  void Retry();
  /// 离线回放与重试共用清分和定位逻辑。只复位，不启动播放或请求加载页。
  void ResetRound();
  /// 将 HUD 的操作编号转发给暂停、重试或离场逻辑。
  void Action(int command);
  /// 实机一轮只提交一次来源快照。暂停、载入及改键期间的边沿不跨页保留。
  void QueueRhythm(const RhythmInput& input);
  /// 演奏在脚本终点结算，MV 额外保留已触发的淡出。
  double Duration() const;
  /// 同一演出内定位可以重用动画派发时刻。重新开局、换分支和独立抽帧从空历史开始。
  enum class SeekMode { kRevisit, kRestart };
  /// 将秒数限制在曲目长度内，同时重置区间循环和切镜暂停游标。
  void Seek(double seconds, SeekMode mode = SeekMode::kRevisit);
  /// 两种定位都要重新测光、刷新屏幕和重建姿态。普通暂停不进入此路径。
  void ResetTimelineHistory(SeekMode mode = SeekMode::kRestart) noexcept;
  /// 根据音频时钟推进判定和调试断点，只有实际通过的正式演奏能写入成绩。
  void Tick(Scores& scores);

  /// 接收经输入映射处理的单个 SDL 事件，优先处理 Live 编辑器。
  void LiveEvent(const SDL_KeyboardEvent& event, Renderer& renderer,
                 Library& library);
  /// 在当前时刻切换 MM 与 FT，使舞台取景与显示风格同步失效。
  void SwitchStyle();
  /// MV 切换播放面板。演奏期间保持 ROM HUD，保留判定对象和暂停状态。
  void SwitchPanels();
  /// 显示短时操作反馈，不参与静音抽帧。
  void Announce(std::string message);
  /// 同一时刻更换角色后，重新采样姿态、监视器与曝光历史。
  void InvalidateCast() noexcept;

  /// 入口的 t 为音频时钟秒数。绘制过程不负责启动播放时钟。
  void LiveFrame(Renderer& renderer, const Scores& scores, double t,
                 Library& library, const Rom& rom);
  /// 冻结时钟，提交当前场景和演奏图集，不处理输入、弹窗或淡出覆盖。
  bool DrawOpening(Renderer& renderer, double t);
  /// 按游戏时间绘制场景和 HUD。Live 编辑期间只提交场景。
  void Draw(Renderer& renderer, const Scores& scores, double t,
            bool scene_only = false);
  /// 输出与截图同名的帧状态和性能记录，写入失败交给调用方决定是否终止。
  void ExportFrame(const std::string& path, double t,
                   const Renderer& renderer) const;

 private:
  /// 冻结演奏，提交本局纪录并准备升级反馈。仅在首次进入结算时调用。
  void SettleRhythm(Scores& scores);
  // 先读取脚本及首个演奏目标，负时间预滚确保最早出现的音符可见。
  void LoadChart(const Rom& rom, ShowLoad* progress, Purpose purpose);
  // 首次进入与重试共用判定配置。重试转移已有谱面，不重新解析脚本。
  void BeginRound(RhythmChart chart, double practice_start);
  // 新一局与重试使用同一音轨起点。备用分支的预读时刻不参与此计算。
  double RoundStart() const;
  // 角色相关镜头与场景物件共用一次阵容解析，返回当前曲目的实际造型表。
  SlotNames LoadScene(const Rom& rom, ShowLoad* progress);
  // 解码音频后按实际时长确定资源起点（歌曲秒数）。视频、舞台与 AET 共用此时刻。
  double LoadMedia(const Rom& rom, ShowLoad* progress, Purpose purpose);
  // 预读 stage_time 对应的舞台和二维图层，脚本音效仍按完整时间轴混合。
  void LoadEffects(const Rom& rom, const SlotNames& outfits, ShowLoad* progress,
                   double stage_time);
  // 快捷键和定位按事件响应，演奏按键由 QueueRhythm 汇总。
  void Event(const SDL_KeyboardEvent& event, Renderer& renderer);
  // 以未补偿的音轨秒推进一次判定并提交反馈。校准仅在目标派发时读取。
  void AdvanceRhythm(double time);
  // 普通 MV 按秒快进，调试模式暂停后定位到相邻整帧、镜头或舞台场次。
  void Navigate(SDL_Keycode key, SDL_Keymod modifiers);
  // 预热与正常播放提交同一组场景通道，预热不绘制覆盖加载页的 ImGui 元素。
  bool ComposeScene(Renderer& renderer, double t, bool opening);
  // 固定时刻的离屏取景需要同步取得舞台，正常播放允许异步预载。
  struct PhotoActors;
  bool DrawScene(Renderer& renderer, double t, bool capture,
                 PhotoActors* photo = nullptr);
  // 补齐跨过的拍照指令，在回跳或风格变化后重新构建监视器画面。
  void FrameTextures(Renderer& renderer, double t);

  struct MovieSelection {
    Movie* decoder;
    MovieSlots::Slot slot;
    int index;
  };

  /// 应用当前可用槽掩码，返回本拍使用的解码器。指针只借用到下一次交接。
  MovieSelection SelectMovie(double time) const;
  // 由 DSC 决定 USM 作整屏、背景、前景或舞台贴图，返回当前是否有可显示的帧。
  bool DrawMovie(Renderer& renderer, double t);
  // 提交后景并保留前景绘制队列。返回 AET 的前后景位掩码。
  int PrepareTitles(Renderer& renderer, double t);
  // 在主场景之后绘制前景、缺失资源提示和 DSC 淡入淡出。
  void DrawForeground(Renderer& renderer, double t, bool stage, bool frame,
                      int layers, bool opening);
  // 演奏界面与其暂停时可用的换装工具栏共用同一个判定对象。
  void DrawRhythmUi(Renderer& renderer, const Scores& scores, double t);
  // 绘制歌词与播放条，拖动开始时记住松手后是否继续。
  void PlaybackUi(double t, Renderer& renderer);
  // 结束页使用独立 UI 时钟。手柄和键盘沿用同一套结果页导航键。
  void MovieResultKey(SDL_Keycode key);
  void DrawMovieResult(Renderer& renderer);
  // 在场景之上提交状态提示、诊断和管线调试窗口。
  void DrawOverlay(Renderer& renderer, double t);
  // 调试页仅在 MV 中允许跳转，演奏期间按谱面时钟运行。
  void Diagnostics(double t, Renderer& renderer);
};

/// 将 16 路物理键位归并到四个普通音符及左右滑动六条判定轨。
int Lanes(unsigned pressed);
/// 以分和秒显示非负的演出时间，不显示倒计时的负号。
std::string Timestamp(double seconds);
/// 开始一个居中且不持久化位置的等待窗口，调用方必须配对 ImGui::End。
void CenterBox(const char* id, float width, float height);
/// 按界面优先级选择手柄映射，使弹窗中的确认键不会传给后台演奏。
InputContext LiveContext(const Show* show, const Library& library);
}  // namespace player
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLAYER_SHOW_H_
