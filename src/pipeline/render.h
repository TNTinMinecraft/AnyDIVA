#ifndef ANYDIVA_SRC_PIPELINE_RENDER_H_
#define ANYDIVA_SRC_PIPELINE_RENDER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <SDL3/SDL.h>
#include <bgfx/bgfx.h>
#include <imgui.h>

#include "app/system_settings.h"
#include "pipeline/imgui_bgfx.h"
#include "pipeline/stage_bounds.h"
#include "pipeline/texture.h"
#include "resources/dsc.h"
#include "scene/render_params.h"
#include "scene/scene.h"

namespace anydiva {
struct CastReuse;
struct ViewCamera;
class GeometryUpload;

class Movie;

struct VideoFrame {
  Texture y, u, v;
  std::array<float, 4> chroma{};
  bool full_range{};
  /// 校验 I420 数据长度后分别更新 Y、U、V，并保留解码器提供的色彩范围。
  void Upload(const Movie& frame);
};
enum class VideoLayer;

namespace sprites {
struct Draw;
struct UpcomingSprite;
}  // namespace sprites

/// 每个前后景和 HUD 使用独立图块缓存，跨帧重用图集与合成目标。
class AetLayer {
  friend class Renderer;

  struct Tile {
    Texture texture;
    uint64_t used{};
    std::size_t bytes{};
    int rows{};
  };

  std::size_t bytes_{};
  // 提交前后景共享同一预取预算，HUD 沿用只保留最近两次提交的短缓存。
  std::size_t RenderStage(const SceneImage&, std::size_t budget);
  bool MakeRoom(std::size_t incoming, bool before_draw = true);
  void Trim(bool scene);
  std::unordered_map<uint64_t, Tile> tiles_;
  uint64_t frame_{};
  bgfx::FrameBufferHandle fb_ = BGFX_INVALID_HANDLE;

 public:
  AetLayer() = default;
  AetLayer(const AetLayer&) = delete;
  /// 释放合成目标，缓存图块随后自动销毁。
  ~AetLayer();
};
class Pipeline;
struct SceneFx;

/// 渲染线程持有的模型缓冲，批次和纹理顺序必须与对应的 StageScene 一致。
class Geometry {
  friend class Pipeline;
  friend class CustomPreviewGpu;
  friend class GeometryUpload;
  // 仅分配句柄槽位和顶点布局。分帧上传与一次性上传共享构造逻辑。
  explicit Geometry(const StageScene& model);
  friend class Renderer;

  struct Draw {
    Draw() = default;
    Draw(const Draw&) = delete;
    Draw& operator=(const Draw&) = delete;
    bgfx::VertexBufferHandle vertices = BGFX_INVALID_HANDLE;
    bgfx::DynamicVertexBufferHandle dynamic = BGFX_INVALID_HANDLE;
    bgfx::IndexBufferHandle indices = BGFX_INVALID_HANDLE;
    pipeline_detail::StageBounds bounds;
    pipeline_detail::BlendVertices blend_vertices;
    mutable uint64_t uploaded{};
    mutable bool uploaded_weave{};
    // take_buffers 只用于可整体丢弃的候选场景。普通加载保留 CPU 副本，直到全部批次成功。
    void Allocate(SceneBatch& source, bool dynamic_mesh,
                  const bgfx::VertexLayout& layout, bool take_buffers);
    /// 更新动态网格。返回本次顶点是否携带 FT 衣料弯曲度，静态网格始终返回 false。
    bool Upload(const SceneBatch& batch, bool pose_changed,
                bool ft_tights) const;
    /// 每批次至多持有一个静态或动态顶点缓冲，索引独立释放。
    ~Draw();
  };

  std::vector<Draw> draws_;
  bgfx::VertexLayout layout_;
  mutable std::vector<Texture> images_;
  mutable std::vector<uint64_t> revision_;
  /// 只上传版本发生变化的动态图片。静态材质已由构造器提交。
  void UpdateImages(const StageScene& scene) const;

 public:
  /// 上传静态数据后释放对应 CPU 数组，动态蒙皮网格保留用于逐帧更新。
  Geometry(StageScene& model, bool dynamic);
  /// 仅移动映射标记的批次与贴图，目标必须是预留的空槽，不允许在移动时再分配。
  void Retain(Geometry& previous, const CastReuse& reuse) noexcept;
  Geometry(const Geometry&) = delete;
  Geometry& operator=(const Geometry&) = delete;
};

/// 控制 SDL 窗口、bgfx 会话和 Dear ImGui。演出与曲库均应在此对象前销毁。
class Renderer {
  struct State;
  std::unique_ptr<State> state_;
  SDL_Window* window_{};
  ImGuiBgfx gui_;
  bgfx::ProgramHandle sprite_program_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle sprite_mask_ = BGFX_INVALID_HANDLE,
                      sprite_rows_ = BGFX_INVALID_HANDLE;
  std::unique_ptr<Pipeline> pipeline_;
  Texture white_;
  int w_{}, h_{};

 public:
  /// 初始化所选后端。hidden 用于自动检查，font_path 可以为空以选择系统字体。
  /// test_scale 仅供测试指定 1× 或 2×，默认使用 SDL 的实际像素大小。
  Renderer(const std::string& backend, bool hidden,
           const std::filesystem::path& font_path, int msaa, int width = 1280,
           int height = 720, int test_scale = 0);
  /// 借用宿主的 SDL 窗口、ImGui 上下文和输入后端。Surface 重建时只需重建 GPU 会话。
  Renderer(SDL_Window* window, const std::string& backend, int msaa = 0);
  /// 宿主更新字形范围后，在 begin 前重新上传字体图集。
  void UploadFonts();
  /// 先排空回读、销毁 ImGui 与 GPU 资源，再退出 bgfx 和 SDL。
  ~Renderer();
  /// 返回实际启动的后端名称，可能与自动选择参数不同。
  const char* Backend() const;

  /// 仅借用当前窗口，用于文字输入和其他需要指定目标窗口的 SDL 操作。
  SDL_Window* Window() const { return window_; }
  /// 处理窗口尺寸和帧状态，窗口不可绘制时返回 false，无需调用 end。
  bool begin();

  /// 主线程毫秒数。bgfx 包含帧交换、驱动等待与异步读回收尾，不代表 GPU 时间。
  struct Submission {
    float gui{}, bgfx{};
    uint32_t frame_id{};
  };

  /// 提交当前帧并返回两段实测耗时。非空 capture 是不含扩展名的 UTF-8 截图前缀。
  Submission end(const std::string& capture = {});
  /// 等待回调，未达到预期截图数量时使自动检查失败。
  void VerifyCaptures(size_t count);
  /// 排空预热期提交，让计时不包含初始化工作。
  void EndWarmup();
  /// 切换当前窗口的桌面全屏状态，保留播放时钟和 GPU 上下文。
  void ToggleFullscreen();
  /// 读取 SDL 的实际状态，也能识别系统全屏按钮触发的切换。
  bool IsFullscreen() const;
  /// 查询实际窗口状态，用于回滚尚未确认的显示模式。
  WindowChoice CurrentWindow() const;
  /// 只调整本程序的窗口。设备丢失或无法进入目标模式时返回 false，并尝试复原。
  bool ChangeWindow(WindowChoice choice);
  /// 在无多重采样和 2、4 倍采样之间循环。
  void CycleMsaa();
  /// 返回供偏好保存的请求倍数，实际值由管线按格式支持情况限制。
  int CurrentMsaa() const;
  /// 按秒采样镜头并提交主场景，pose 表示动态蒙皮顶点需要上传。
  void Scene(const ViewCamera& view, double seconds, const RenderParams&,
             bool toon, const StageScene* stage, const Geometry* stage_gpu,
             const StageScene* actors, const Geometry* actor_gpu, bool pose,
             SceneFx* fx);

  struct CameraState {
    bool valid{};
    std::array<float, 16> vp;
    std::array<float, 3> eye, target;
    float near_clip{}, fov{};
    RenderParams lighting;
  } camera;

  /// 返回当前窗口的管线引用，生命周期由渲染器管理。
  Pipeline& Graphics() { return *pipeline_; }

  /// 绘制 ImGui 管线检查器并同步其关闭状态。
  void PipelineUi(bool& open);
  /// 切换下一次场景提交的照片或监视器目标，−1 恢复普通显示。
  void Capture(int slot, bool monitor, bool reset);
  /// 读取场景绘制计数，用于叠加层与诊断导出。
  int SceneSubmits() const;
  /// 在首帧之前应用命令行的通道开关和默认检查页。
  void ConfigurePipeline(const std::string& omit, bool overview,
                         bool inspect_fx);
  /// 使用截图前缀导出当前场景的通道与测光统计。
  void LogPipeline(const std::string& path) const;
  /// 在舞台之前显示 CPU 合成的全屏 RGBA 后景。
  void Backdrop(const Texture& movie);
  /// 独立覆盖首帧的场景、前景和 HUD。缺少加载图集时保留不透明底色。
  void LoadingBackground();
  /// CPU 合成和 GPU 图块共用末层，不能借用正在预热的演出 AET 目标。
  void LoadingArtwork(AetLayer& cache, const std::vector<sprites::Draw>& draws,
                      const Texture* cpu);
  /// 按 DSC 要求把视频交给整屏、背景或前景路径。
  void DrawVideoLayer(const VideoFrame& movie, VideoLayer layer);
  /// 将 ROM 图块渲染到独立合成目标，再按前景、背景或 HUD 的顺序提交。
  void Aet(AetLayer&, const std::vector<sprites::Draw>& draws, bool front,
           bool hud = false);
  /// 只在主线程提前提交已解码的行段，不等待 CPU 解码，也不跨帧保存 SceneImage 指针。
  void PrimeAet(AetLayer& back, AetLayer& front,
                std::span<const sprites::UpcomingSprite> upcoming);
  /// 提交演出 AET。优先使用当前批次，批次为空时读取 CPU 预乘图层，二者占据同一合成顺序。
  void SceneAet(AetLayer&, const std::vector<sprites::Draw>& draws,
                const Texture& cpu, bool front);

 private:
  bool OwnsWindow() const;
  void Initialize(const std::string& backend, int msaa,
                  const std::filesystem::path& font_path);
  /// view 绘制图块，composite 叠加到窗口。带乘色的演出批次在 composite 中依次直接绘制。
  void SubmitAet(AetLayer&, const std::vector<sprites::Draw>& draws,
                 uint16_t view, uint16_t composite, bool scene);
  /// 按当前画面比例绘制整屏矩形，flip 控制垂直纹理方向。
  void VideoQuad(bgfx::ProgramHandle shader, uint16_t view, uint64_t blend,
                 bool flip = false);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_RENDER_H_
