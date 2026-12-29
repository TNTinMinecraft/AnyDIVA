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

#include <SDL.h>
#include <bgfx/bgfx.h>
#include <imgui.h>

#include "app/system_settings.h"
#include "pipeline/stage_bounds.h"
#include "resources/dsc.h"
#include "scene/render_params.h"
#include "scene/scene.h"

namespace anydiva {
struct CastReuse;
struct ViewCamera;
class GeometryUpload;

/// 独占 bgfx 纹理句柄。移动或交换后由目标对象负责释放。
class Texture {
  friend class GeometryUpload;
  bgfx::TextureHandle handle_ = BGFX_INVALID_HANDLE;
  int w_{}, h_{};
  bgfx::TextureFormat::Enum format_ = bgfx::TextureFormat::Count;
  /// 更新可写单层纹理，尺寸或格式变化时重建。空像素指针代表清除。
  void UpdatePixels(int width, int height, const uint8_t* pixels,
                    bgfx::TextureFormat::Enum type, int first = 0,
                    int count = -1);

 public:
  /// 仅在 bgfx 初始化后从主线程读取，工作线程按此快照选择舞台贴图层级。
  static StageFormats NativeStageFormats();

  /// 消耗后台已生成的 mip，交给 bgfx 后不再访问其像素。同步上传时传空指针。
  void UploadMaterial(const SceneImage& image,
                      std::vector<std::uint8_t>* prepared);

  /// 在渲染线程归还句柄，空对象或已移动的对象可直接析构。
  ~Texture() { Clear(); }

  Texture() = default;
  Texture(const Texture&) = delete;
  Texture& operator=(const Texture&) = delete;
  /// 接管句柄、尺寸和格式，使源对象失效。
  Texture(Texture&& other) noexcept;
  /// 用于 Live 无分配转移，保留纹理的格式及尺寸信息。
  void swap(Texture& other) noexcept;
  /// 释放句柄并复位尺寸，允许重复清理。
  void Clear();

  /// 上传紧密排列的 RGBA8 像素，bgfx 复制数据后调用方可复用源内存。
  void Update(int width, int height, const uint8_t* rgba) {
    UpdatePixels(width, height, rgba, bgfx::TextureFormat::RGBA8);
  }

  /// 按实际平面宽高上传一张 R8 纹理，适用于 I420 色度半分辨率。
  void UpdatePlane(int width, int height, const uint8_t* bytes) {
    UpdatePixels(width, height, bytes, bgfx::TextureFormat::R8);
  }

  /// 将普通场景图像当作可写 RGBA 纹理更新。
  void Update(const SceneImage& image) {
    Update(image.width, image.height, image.rgba.data());
  }

  /// 分帧上传 RGBA8 图块中的 [first, first+count) 行，整图传完之前不允许作为采样源。
  void UpdateRows(const SceneImage& image, int first, int count);
  /// 构建不可变材质的完整 mip 链。空数据表示预留给资源复用的槽位。
  void UploadMaterial(const SceneImage& image);

  /// 返回借用句柄，不移交所有权。
  bgfx::TextureHandle Get() const { return handle_; }

  /// 检查当前是否持有有效的 GPU 对象。
  explicit operator bool() const { return bgfx::isValid(handle_); }

  /// ImGui 约定零为无纹理，因此把 bgfx 下标加一。
  ImTextureID Id() const { return ImTextureID(handle_.idx) + 1; }

  /// 高位只选择字形着色器，低 16 位仍为可由 ImGui 合批的纹理句柄。
  static constexpr ImTextureID kGlyphFlag = 0x80000u;

  ImTextureID GlyphId() const { return Id() | kGlyphFlag; }
};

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
  bgfx::ProgramHandle program_ = BGFX_INVALID_HANDLE;
  bgfx::ProgramHandle sprite_program_ = BGFX_INVALID_HANDLE;
  bgfx::ProgramHandle lyric_program_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle sprite_mask_ = BGFX_INVALID_HANDLE,
                      sprite_rows_ = BGFX_INVALID_HANDLE;
  std::unique_ptr<Pipeline> pipeline_;
  bgfx::UniformHandle sampler_ = BGFX_INVALID_HANDLE;
  bgfx::UniformHandle material_ = BGFX_INVALID_HANDLE;
  bgfx::VertexLayout ui_layout_;
  Texture font_, white_;
  int w_{}, h_{};
  bool fullscreen_{};
  /// 提交 ImGui 顶点、索引与裁剪区域，处理高 DPI 下的显示坐标换算。
  void Gui(ImDrawData* data);

 public:
  /// 初始化所选后端。hidden 用于自动检查，font_path 可以为空以选择系统字体。
  Renderer(const std::string& backend, bool hidden,
           const std::filesystem::path& font_path, int msaa, int width = 1280,
           int height = 720);
  /// 先排空回读、销毁 ImGui 与 GPU 资源，再退出 bgfx 和 SDL。
  ~Renderer();
  /// 返回实际启动的后端名称，可能与自动选择参数不同。
  const char* Backend() const;
  /// 处理窗口尺寸和帧状态，窗口不可绘制时返回 false，无需调用 end。
  bool begin();

  /// 主线程毫秒数。bgfx 包含帧交换、驱动等待与异步读回收尾，不代表 GPU 时间。
  struct Submission {
    float gui{}, bgfx{};
  };

  /// 提交当前帧并返回两段实测耗时。非空 capture 是不含扩展名的 UTF-8 截图前缀。
  Submission end(const std::string& capture = {});
  /// 等待回调，未达到预期截图数量时使自动检查失败。
  void VerifyCaptures(size_t count);
  /// 排空预热期提交，让计时不包含初始化工作。
  void EndWarmup();
  /// 切换当前窗口的桌面全屏状态，保留播放时钟和 GPU 上下文。
  void ToggleFullscreen();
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
  /// view 绘制图块，composite 叠加到窗口。带乘色的演出批次在 composite 中依次直接绘制。
  void SubmitAet(AetLayer&, const std::vector<sprites::Draw>& draws,
                 uint16_t view, uint16_t composite, bool scene);
  /// 按当前画面比例绘制整屏矩形，flip 控制垂直纹理方向。
  void VideoQuad(bgfx::ProgramHandle shader, uint16_t view, uint64_t blend,
                 bool flip = false);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_RENDER_H_
