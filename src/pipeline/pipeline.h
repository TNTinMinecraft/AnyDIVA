#ifndef ANYDIVA_SRC_PIPELINE_PIPELINE_H_
#define ANYDIVA_SRC_PIPELINE_PIPELINE_H_

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include <bgfx/bgfx.h>

#include "app/system_settings.h"
#include "pipeline/render.h"
#include "scene/capture_sizes.h"
#include "scene/render_params.h"
#include "scene/scene.h"

namespace anydiva {
/// 从已嵌入的当前后端程序创建句柄，由调用者销毁。着色器缺失时抛出错误。
bgfx::ProgramHandle MakeProgram(const char* vs, const char* fs);

/// 可在帧之间修改的选项。aa 为 MLAA、FXAA 或关闭，scale 为 1、1.5、2 倍，reflect 和 dof 为自动、强制或关闭。
struct PipelineSettings {
  SceneQuality quality;
  bool particles = true, weather = true, water = true, vertex_hdr = true,
       movie_textures = true;
  bool lens = true, ibl = true, shadow = true, scatter = true, contour = true,
       bloom = true, automatic = true, characters = true, props = true,
       detail = true, fog = true;
  // 两种画风有各自的皮肤通道选择。MM 的 nonsss 还会改变 ADP 和阴影尺寸。
  bool mm_scatter = false;
  bool alternate_lighting = false;  ///< 仅调试时覆盖 MM 第二套环境光选择位。
  // 默认按原版逐绘制帧测光。30/60 为固定演出时钟上限，便于跨刷新率对照。
  int meter_hz = 0;

  bool& Skin(bool toon) { return toon ? mm_scatter : scatter; }

  bool Skin(bool toon) const { return toon ? mm_scatter : scatter; }

  int aa = 0, scale = 0, reflect = 0, dof = 0;
  float ink = 1, brightness = 1, glow = 1.f, focus = 3.f;
};

/// 每个渲染器独占一条 bgfx 管线。只在渲染线程上调用，场景及帧对象仍由演出持有。
class Pipeline {
 public:
  /// 在 bgfx 就绪后建立程序、常量及查找表，根据实际后端能力选择附件格式。
  Pipeline();
  /// 等待读回完成，释放动态缓冲和目标。必须在 bgfx 关闭前析构。
  ~Pipeline();
  Pipeline(const Pipeline&) = delete;
  Pipeline& operator=(const Pipeline&) = delete;
  /// 清除本帧统计和临时网格引用，不丢弃可复用的目标与曝光历史。
  void ResetFrame();
  /// 标记下次测光为首帧，供同一时刻试穿或撤销阵容时调用。
  void ResetExposure();
  /// 主视口提供当前曲目所有取景槽的尺寸，历史补拍和同拍请求共用。
  void SetCaptureSizes(const FrameSizes& sizes);
  /// 0～4 为拍照，5 为动态监视器，−1 表示普通绘制。reset 使上次演出的取景失效。
  void Capture(int slot, bool monitor, bool reset);
  /// 98 为本次主场景设置一次性拍照位。最低五位依次对应 A…E。
  void QueuePhotos(unsigned slots);
  /// 从舞台表选取独立于 FB05 的回放目标。返回 true 时，调用者需先提交一次离屏场景。
  bool PrepareStageMonitor(int texture_id, double seconds, bool seek);
  /// 借用当前 I420 帧，作为场景色调映射时的背景。
  void Background(const VideoFrame& video);
  /// 借用本帧前置精灵图。GPU 离屏目标沿用场景朝向，CPU 像素从左上角开始。
  void SpriteBackground(bgfx::TextureHandle image, bool framebuffer);
  /// 仅在匹配舞台贴图时生成屏幕内容，不改变前景与后景选择。
  void StageVideo(const VideoFrame& video);
  /// 绑定视频三平面，返回由管线持有的整屏视频程序。
  bgfx::ProgramHandle BindVideo(const VideoFrame& video);
  /// 解析调试通道禁用列表。启动参数含未知通道时拒绝运行，防止无效的画质对比。
  void Configure(const std::string& omit, bool overview, bool inspect_fx);
  /// 提交场景前声明本帧是否预览管线，以便未预览时复用临时附件。
  void SetInspectorVisible(bool visible);
  /// 按歌曲秒数准备一个镜头，提交场景、特效和后处理。每个非空模型都必须有配对的 GPU 资源。
  /// 返回和 GPU 相同的场景视图投影，供 ImGui 骨骼、碰撞体等叠加层定位。
  SceneMatrix Render(int w, int h, int msaa, double time, const float* view,
                     const SceneMatrix& projection,
                     const std::array<float, 3>& interest, const RenderParams&,
                     bool toon, const StageScene* stage,
                     const Geometry* stage_gpu, const StageScene* actors,
                     const Geometry* actor_gpu, bool pose,
                     bgfx::TextureHandle white, SceneFx* fx,
                     bool edit_camera = false, int camera_cue = -1);
  /// 显示活动视图、附件、效果统计和原始参数，关闭时回写 open。
  void Inspect(bool& open);
  /// 借用当前配置，改动在后续 render 调用生效。
  PipelineSettings& Settings();
  /// 显示实际内部尺寸与硬件支持的采样倍数，区分请求值与回退值。
  void QualityUi();
  /// 以屏幕坐标读取上一已完成帧的像素，不阻塞等待 GPU。
  void Magnify(bool& open);
  /// 用 bgfx 返回的帧号回收已完成的像素和曝光读回请求。
  void FrameComplete(uint32_t index);
  /// 返回最近一次主场景提交的绘制数，不含外部 ImGui 批次。
  int Submissions() const;
  /// 在当前帧提交前复制测光目标，保证异步读回的数值与截图属于同一镜头。
  void QueueMeterCapture(const std::string& path);
  /// 按不带扩展名的 UTF-8 前缀导出 CPU 通道记录，不再向下一帧提交 GPU 命令。
  void Log(const std::string& path) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> p_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_PIPELINE_H_
