#ifndef ANYDIVA_SRC_DEBUG_PLAYBACK_DEBUG_H_
#define ANYDIVA_SRC_DEBUG_PLAYBACK_DEBUG_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <vector>

#include <imgui.h>

#include "debug/debug_dsc.h"
#include "debug/debug_timeline.h"
#include "debug/frame_rate.h"
#include "debug/rig_debug.h"
#include "pipeline/render.h"

namespace anydiva {
struct PipelineSettings;
struct ShowEffects;
struct Song;
class Stages;

/// 使用实际演出矩形的左上角和尺寸。与屏幕四周的黑边、ImGui 缩放和内部超采样分辨率无关。
struct DebugGuides {
  bool thirds{}, safe{}, center{}, mouse{};

  /// 只有参考线时不必创建文字窗口。
  bool Lines() const { return thirds || safe || center; }

  /// 在 ImGui 背景层绘制 5% 与 10% 安全框、三分线和中心点，裁剪到有效画面。
  void Draw(ImVec2 origin, ImVec2 size) const;
  /// 将鼠标位置映射到 1920×1080 ROM 画布和 480×272 谱面。黑边上的点不参与换算。
  void Position(ImVec2 origin, ImVec2 size) const;
};

/// 单一 Show 的 ImGui 调试状态。录制、面板显示和叠加层互相独立。
struct PlaybackDebug {
  int tab{}, dock{};
  bool overlay{}, magnifier{}, draw_stage = true, draw_video = true,
                               draw_aet = true, draw_monitor = true;
  bool show_fps = true, show_events = true, show_clock = true;
  bool record = true;
  bool show_dashboard{};
  FrameRate frame_rate;
  DebugTimeline navigation;
  DscInspector dsc;
  RigDebug rig;
  DebugGuides guides;

  /// 本次提交在主线程各阶段花费的毫秒数。包括内嵌取景，不包含驱动异步执行时间。
  struct Costs {
    float stage{}, upload{}, actor{}, scene{}, video{}, aet{}, composite{};
    unsigned aet_draws{}, cpu_layers{};
  } costs;

  struct Frame {
    double time;  // 音频秒
    float ms, gpu_ms;
    int scene_draws;
    uint32_t draws, triangles;
    int textures, buffers;
    double memory, gpu_memory;  // MiB
    Costs costs;
    Renderer::Submission submission{};
    bool complete{};
  };

  std::size_t frame_limit =
      600;  // 交互模式保留最近十秒，--frames 按请求长度保留完整连续序列。
  std::deque<Frame> frames;
  std::string notice;
  double working_set{};
  uint32_t memory_tick{};

  /// 打开标准调试窗口。折叠时返回 false，调用方仍需配对 ImGui::End。
  bool begin(bool& open);
  /// 暂停和风格切换由 Show 执行，确保按钮和快捷键走同一套时钟、测光和舞台重置逻辑。
  enum class Action { kNone, kPause, kStyle };
  /// 修改显示开关，并返回需要播放器执行的命令。paused 和 toon 是本帧状态快照。
  Action Controls(bool paused, bool toon, bool& pipeline, bool& lyrics,
                  bool& fixed);
  /// 只读显示当前 ROM 来源、舞台缓存与特效路由。视频曲目允许没有角色或 3D 舞台。
  void Resources(const Song&, const ShowEffects&, const Stages*, const Actors*,
                 std::size_t cameras, bool movie);
  /// 渲染页的工具窗口开关。取样与实际 GPU 检查在渲染阶段处理。
  void RenderTools(bool& pipeline);
  /// 场景提交后采样当前帧的渲染统计，系统工作集约每 32 帧查询一次。
  void Collect(double t, Renderer& renderer);
  /// 将帧提交前后收集的耗时归入同一帧。过期、暂停录制和编辑器未采样的帧不会覆盖旧记录。
  void Finish(double time, float interval, Renderer::Submission submission);

  /// F7 隐藏面板时保留原始选择，清除仅在上次隐藏期间临时显示的工具。
  void HideTools() { overlay_only_ = magnifier_only_ = false; }

  /// F12 切换叠加，Ctrl+F12 切换放大镜。隐藏面板时只显示明确请求的那一项。
  void ToggleTool(bool zoom, bool panels);
  /// 使用主画面视口绘制时钟、骨架、碰撞体和像素放大镜。panels 为 F7 面板状态。
  void Screen(double t, const Actors* actors, Renderer& renderer, bool panels);
  /// 绘制采样曲线和导出按钮。导出失败不会打断正在播放的曲目。
  void Performance(const std::filesystem::path& directory, int pv, bool mv);
  /// 只在 MV 中绘制，不占用输入也不受调试窗口、录制或 F7 控制。
  void Dashboard() const;
  /// 写入与截图同名的 CSV。打开、写入或关闭失败时抛出，由截帧调用方处理。
  void Save(const std::filesystem::path& file) const;
  /// 显示视点、目标、投影参数和矩阵。fixed 与播放快捷键共用状态。
  void Camera(const Renderer::CameraState& camera, bool& fixed);
  /// 显示当前相机使用的角色、舞台及色调参数，无有效视图时不显示旧帧。
  void Lights(const Renderer::CameraState& camera);
  /// 从主渲染器取得当前管线选项，供播放快捷键和图层页共用。
  void Layers(Renderer& renderer, int toggle = -1, bool toon = false);
  /// toggle 为负时绘制复选框，否则直接切换对应图层。两者共用同一份设置。
  void Layers(PipelineSettings& settings, int toggle = -1, bool toon = false);
  /// 设置叠加内容和采样开关，不改变音频时钟。
  void Overlays();
  /// 在事件与定位页共用筛选和断点设置，演奏中只读。target 返回跳转的音频秒数。
  void Events(double t, bool allow_seek, double& target, bool paused = false);
  /// 绘制整帧与时间定位、区间和书签编辑。target 由 Show 执行暂停并跳转。
  void Position(double t, double duration, double& target);

 private:
  int positioned_dock_{};
  ImVec2 last_display_{};
  bool overlay_only_{}, magnifier_only_{};
  int right_overlay_frame_ =
      -1;  // 仅本帧有效。关闭调试页后叠加会自动回到左边。
  int reflection_mode_{}, dof_mode_{};
  int indexed_filter_ = -1, last_event_ = -2;
  std::size_t event_count_{};
  std::vector<std::size_t> event_rows_;
  bool event_follow_ = true;
  // 按 PV 名写出性能样本，页面内反馈输出路径或错误。
  void ExportStats(const std::filesystem::path& directory, int pv);
  // 记录或回跳 A/B 的精确秒数。启用循环时将区间外的暂停位置纠正到 A。
  void LoopControls(double t, bool paused, double& target);
  // 每枚书签可跳转或删除，独立滚动避免挤出定位控件。
  void BookmarkControls(double t, double& target);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_DEBUG_PLAYBACK_DEBUG_H_
