#ifndef ANYDIVA_SRC_PIPELINE_STATE_H_
#define ANYDIVA_SRC_PIPELINE_STATE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <bgfx/bgfx.h>

#include "effects/fx.h"
#include "effects/particles.h"
#include "effects/scene_fx.h"
#include "effects/weather.h"
#include "pipeline/exposure.h"
#include "pipeline/particle_upload.h"
#include "pipeline/pipeline.h"
#include "pipeline/render.h"
#include "pipeline/shadow_fit.h"
#include "pipeline/stage_bounds.h"
#include "pipeline/stage_monitor.h"
#include "pipeline/targets.h"
#include "scene/ibl.h"
#include "scene/render_params.h"
#include "scene/scene.h"

namespace anydiva {

// 仅供管线实现单元共享。每个 Renderer 拥有一份状态，不在这里跨帧保存外部网格指针。
struct Pipeline::Impl {
  using Program = pipeline_detail::Program;
  using Uniform = pipeline_detail::Uniform;
  using Sampler = pipeline_detail::Sampler;
  using Target = pipeline_detail::Target;
  using TextureId = pipeline_detail::TextureId;
  using Format = pipeline_detail::Format;
  using V = pipeline_detail::V;
  using RGB = pipeline_detail::RGB;
  using View = pipeline_detail::View;
  using enum pipeline_detail::View;

  // 着色器和静态绑定按构造顺序创建，背景与舞台视频指针只在当前帧有效。
  Program lens{"vs_quad", "fs_lens"};
  Program diffusion{"vs_quad", "fs_diffusion"}, minify{"vs_quad", "fs_minify"};
  Uniform skin_kernel{"u_skinWeights", bgfx::UniformType::Vec4, 36},
      ft_ambient{"u_ftAmbient"}, ft_probe{"u_ftProbe"};
  Uniform ft_floor{"u_ftFloor"}, mirror_diffuse{"u_mirrorDiffuse"},
      mirror_ambient{"u_mirrorAmbient"};
  Uniform eye_local{"u_eyeLocal", bgfx::UniformType::Vec4, 3},
      eye_center{"u_eyeCenter"};
  float skin_scale{}, skin_amount{};
  std::array<float, 3> interest{};
  Sampler sun_map{"s_sun"}, halo_map{"s_halo"}, streak_map{"s_streak"},
      ghost_map{"s_ghost"}, sun_mask{"s_visible"};
  Uniform center{"u_sunCenter"}, extent{"u_sunRadius"}, sun_color{"u_sunColor"},
      flares{"u_flare"}, head_spots{"u_heads", bgfx::UniformType::Vec4, 4},
      pitch{"u_pitch"},
      ghost_shape{"u_ghostShape", bgfx::UniformType::Vec4, 16},
      stage_mode{"u_stageMode"}, lamp_spec{"u_lampSpec"},
      npr{"u_npr", bgfx::UniformType::Vec4, 7}, chara_color0{"u_charaColor0"},
      chara_color1{"u_charaColor1"}, tone_options{"u_toneOptions"};
  Sampler video_y{"s_videoY"}, video_u{"s_videoU"}, video_v{"s_videoV"},
      envmap{"s_envmap"};
  Uniform chroma{"u_chroma"}, luma{"u_lumaRange"};
  Program video_program{"vs_material", "fs_video"},
      screen_program{"vs_quad", "fs_movie_screen"};
  const VideoFrame *video{}, *stage_movie{};
  // 所有权属于 Renderer 的 AET 图层，仅在本帧色调映射时借用。
  TextureId sprite_background = BGFX_INVALID_HANDLE;
  bool sprite_framebuffer{};
  Sampler backdrop{"s_backdrop"};
  Program shadow{"vs_actor", "fs_shadow"}, esm{"vs_quad", "fs_esm"},
      pre{"vs_actor", "fs_pre"}, opaque{"vs_actor", "fs_actor"},
      transparent{"vs_actor", "fs_transparent"}, filter{"vs_quad", "fs_filter"},
      surface{"vs_quad", "fs_surface"}, expose{"vs_quad", "fs_expose"},
      bloom_composite{"vs_quad", "fs_bloom"}, tone{"vs_quad", "fs_tone"},
      aa{"vs_quad", "fs_aa"}, resolve{"vs_quad", "fs_resolve"};
  Sampler diffuse{"s_texColor"}, normal_map{"s_normalMap"},
      spec_map{"s_specMap"}, shadow_map{"s_shadow"}, reflection{"s_reflect"},
      scattering{"s_scatter"}, source{"s_source"}, aux{"s_aux"}, soft{"s_soft"},
      glow{"s_glow"}, meter{"s_meter"}, lookup{"s_lut"}, medium{"s_medium"},
      wide{"s_wide"};
  Sampler second_map{"s_second"}, opacity_map{"s_opacity"},
      irradiance{"s_irradiance"};
  Sampler gloss_map[4] = {Sampler{"s_gloss0"}, Sampler{"s_gloss1"},
                          Sampler{"s_gloss2"}, Sampler{"s_gloss3"}};
  Uniform uv_rows{"u_uvRows", bgfx::UniformType::Vec4, 4}, layers{"u_layers"},
      layer_opts{"u_layerOpts"},
      irradiance_matrix{"u_irradiance", bgfx::UniformType::Vec4, 12},
      probe_rows{"u_probeRows", bgfx::UniformType::Vec4, 3},
      prepass{"u_prepass"}, env_key{"u_envKey"}, env_back{"u_envBack"},
      env_diffuse{"u_envDiffuse"}, kind{"u_kind"}, face{"u_face"},
      fill_dir{"u_fillDir"}, fill_low{"u_fillLow"}, fill_high{"u_fillHigh"},
      fill_range{"u_fillRange"};
  Uniform material{"u_material"}, light_dir{"u_lightDir"}, key{"u_keyLight"},
      fill{"u_fillLight"}, albedo{"u_albedo"}, emission{"u_emission"},
      specular{"u_specular"}, detail{"u_detail"}, flags{"u_surface"},
      eye{"u_eye"}, passes{"u_passes"}, plane{"u_plane"}, mirror{"u_mirror"},
      tint{"u_shadowTint"},
      shadow_matrix{"u_shadowMatrix", bgfx::UniformType::Mat4},
      shadow_delta{"u_shadowDelta"}, shadow_region{"u_shadowRegion"},
      fog{"u_fog"}, fog_color{"u_fogColor"}, height_fog{"u_height"},
      haze{"u_haze"}, reflect_tint{"u_reflectTint"}, operation{"u_filter"},
      sigma{"u_sigma"}, focus{"u_focus"}, curve{"u_curve"}, gain{"u_gain"},
      bias{"u_bias"}, bloom{"u_bloom"}, fade{"u_fade"};

  // 场景目标、亮度历史以及按 GPU 帧号延迟回读的诊断数据。
  pipeline_detail::ScreenTriangle screen_triangle;
  TextureId lut = BGFX_INVALID_HANDLE, white = BGFX_INVALID_HANDLE;
  std::array<Target, kCount> target;
  PipelineSettings opt;
  View final_view = kTone;
  TextureId probe_pixel = BGFX_INVALID_HANDLE;

  struct MeterSample {
    std::filesystem::path path;
    TextureId copy = BGFX_INVALID_HANDLE;
    // 只读一行 RGBA16F 历史，在 CPU 还原 R32F 均值，避免跨格式 blit。
    static constexpr int kWidth = pipeline_detail::ExposureHistory::kWidth;
    std::array<uint16_t, kWidth * 4> data{};
    std::shared_ptr<const std::vector<double>> times;
    std::array<V, 4> heads{};
    uint32_t fence{};
    float exposure{}, scale{}, amount{};
    bool automatic{};
  };

  std::deque<MeterSample> readings;
  std::array<uint8_t, 4> pixel{}, pending_pixel{};
  int probe_x = -1, probe_y = -1, reading_x{}, reading_y{};
  uint32_t read_frame{};
  bool held_pixel{};
  int cursor_x{}, cursor_y{};
  RenderParams params;
  bool toon{};
  V last_curve{}, eye_position{}, clip{};
  float shadow_vp[16]{}, view_projection[16]{};
  int w{}, h{}, x{}, y{}, out_w{}, out_h{}, scale{}, msaa{}, requested{};
  bool flip{}, homogeneous{}, shadows{}, reflections{}, sss{}, outline{}, dof{},
      measure{}, bloom_active{};
  Format::Enum shadow_format = Format::RG32F;
  pipeline_detail::ShadowAnchor shadow_anchor;
  pipeline_detail::ShadowLayout shadow_layout;
  V shadow_clip_delta{};
  int shadow_size = 1024;
  View selected = kResolve;
  bool show_aux{}, overview{}, inspect_fx{}, inspecting{};
  View history = kHistoryA;
  // 取景回放可临时覆盖均值纹理。恢复主历史索引时不能同时恢复这个标记。
  View averaged_history = kCount;
  pipeline_detail::ExposureHistory exposure_history;
  int camera_cue = -1;
  V reflection_color{1, 1, 1, 1};

  // 雪片顶点可能超过 65535。特效用独立缓冲，避免挤占 ImGui、Morph 和后处理的临时空间。
  Program fx_program{"vs_fx", "fs_fx"};
  Uniform fx_space{"u_fxSpace"}, fx_mode{"u_fx"}, water_mode{"u_water"},
      water_opt{"u_waterOpt"};
  Sampler ripple{"s_ripple"}, ring_map{"s_fogRing"};
  bgfx::VertexLayout fx_layout;
  bgfx::DynamicVertexBufferHandle fx_vertices = BGFX_INVALID_HANDLE;
  bgfx::DynamicIndexBufferHandle fx_indices = BGFX_INVALID_HANDLE;

  struct ImageSlot {
    std::weak_ptr<const SceneImage> source;
    Texture image;
  };

  std::unordered_map<const SceneImage*, ImageSlot> fx_textures;
  bool prefetched_particle{};
  FxFrame particles, weather, splash;
  FogRingFrame ring;
  bool ring_active{};
  Particles::Stats particle_stats;
  Texture waves;
  V water_uv{};
  int contacts{}, water_draws{};

  // IBL 与舞台取景保留到下一帧。Morph 临时顶点只能活到 bgfx::frame。
  std::shared_ptr<const IblProbe> resident;
  std::array<TextureId, 5> environment{};
  Texture black;
  bool captured[7]{}, monitor_active{};
  FrameSizes capture_sizes{};
  unsigned queued_photos{};  ///< 组 1…5 在主视口读完旧照片后写入，仅本拍有效。
  int monitor = 5, photo_slot = -1;
  double monitor_time = -1;
  pipeline_detail::StageMonitor stage_monitor;
  std::unordered_map<const void*, bgfx::TransientVertexBuffer> variants;

  // 曝光参考点及镜头光源投影结果。
  std::array<V, pipeline_detail::ExposureFaces::kSpots> head_data{};

  // 深度采样与可见性都在 GPU 上推进，避免查询回读时延影响当前测光。
  Program probe_program{"vs_quad", "fs_face_probe"};
  Sampler face_visibility{"s_faceVisibility"};
  static constexpr auto kFaceSlots = pipeline_detail::ExposureFaces::kActors;
  Uniform probe_rect{"u_probeRect", bgfx::UniformType::Vec4, kFaceSlots},
      probe_info{"u_probeInfo", bgfx::UniformType::Vec4, kFaceSlots};
  std::array<V, kFaceSlots> face_bounds{}, face_info{};
  View probe_history = kFaceProbeA;
  bool probe_valid{};
  // GPU 只保存时间序号。读回请求和当前轮共享不可覆盖的脚本时间。
  static constexpr size_t kStampBase = 2048;
  std::shared_ptr<std::vector<double>> meter_times;

  V sun_center{}, sun_radius{}, sun_light{}, flare{};
  TextureId lens_maps[4]{};
  V ghost_shapes[16]{};
  float focal_scale{};
  float contour_threshold{};  // 当前镜头深度折痕的正差阈值。

  // 基础资源与视图
  // 建立共享全屏顶点格式与材质查找表，并确认后端具备 HDR 和深度附件。
  Impl();
  // 所有在途回读完成后再归还缓冲区，防止后端写入已释放的内存。
  ~Impl();
  // 按窗口尺寸和显存上限选择实际超采样与 MSAA，保留独立的舞台照片。
  void Resize(int width, int height, int samples);
  // 按需分配渲染目标。MM 描边借用主颜色，透明材质与特效还借用深度。
  void Prepare(View id, const char* name, int width, int height, bool z = false,
               Format::Enum format = Format::RGBA16F);
  // 提交一次绘制并递增该视图的调试计数。
  void Submit(View id, const Program& program, uint64_t state);
  // 将输入纹理以全屏四边形交给指定程序，op 含该着色器解释的操作编号。
  void Quad(View id, const Program& program, TextureId input, const V& op,
            int fade_bucket = -1);

  // 光照、阴影与场景准备
  // 拟合角色投影中心，建立两种画风共用的平行光投影。
  void LightSpace(const StageScene& actors, const float* camera_view,
                  const float* camera_projection, double time);
  // 按原版的顺序构建独立的角色深度和舞台接收贴图。
  void FilterShadows();

  // 两种画风均投射透明发片，阴影通道用纹理 alpha 裁剪。
  bool CastsShadow(const SceneBatch& batch) const noexcept {
    return batch.cast_shadow && !batch.additive;
  }

  // 根据当帧镜头、光照和人物可见性准备反射、散射及场景通道。
  void Start(const float* view, const float* proj, const StageScene* stage,
             const StageScene* actors, double time, SceneFx* fx);
  // 记录所有可见演员的朝向、遮挡方片和前四槽的测光点。
  void PrepareFaceMeter(const StageScene* actors, const float* view,
                        const float* proj);
  // 每次主画面推进一次。返回两拍前的遮挡写入许可，停帧和离屏取景不轮换。
  TextureId AdvanceFaceProbes(double time);
  // 准备完成全部环境立方体后才替换旧 IBL，失败时释放部分上传结果。
  void SetProbe();

  // 舞台、角色与衣料
  struct BatchMaterial;
  struct Instance;
  // 每条管线独立复用透明队列的容量。元素的完整类型只在 materials.cc 中可见。
  struct DrawQueue {
    struct Pending;
    std::vector<BatchMaterial> materials;
    std::vector<Pending> pending;
    std::vector<pipeline_detail::BlendOrder> order;
    DrawQueue();
    ~DrawQueue();
  } draw_queue;

  // 在当前帧内以 Morph 顶点数组为键复用临时缓冲。空间不足时交由基础网格绘制。
  const bgfx::TransientVertexBuffer* MorphBuffer(const SceneSurface& surface,
                                                 const Geometry& gpu);
  // 解析普通贴图、拍照、监视器与视频槽位。在没有视频帧时保留原始贴图。
  TextureId MaterialTexture(const Geometry& gpu, int image,
                            int capture = -1) const;
  // 为每个视图重新绑定同一实例的几何、UV、主纹理及透明度，避免依赖上次提交的状态。
  void BindInstance(const BatchMaterial& material, const Instance& instance,
                    bool shadow_pass = false);
  // 绑定阴影、补光和漫反射探针。镜面与散射的预处理使用不同的剪裁与光源方向。
  void BindLighting(const BatchMaterial& material, const Instance& instance,
                    bool reflected, bool scatter = false);
  // 为主颜色通道设置眼球局部坐标、衣料、法线、反射、水面和雾效。
  void BindMaterial(const BatchMaterial& material, const Instance& instance);
  // 按角色或舞台材质选择距离雾与高度雾，保留 FT 角色的独立雾开关规则。
  void BindFog(const SceneBatch& batch, bool character);
  // 将眼球的列主序局部矩阵转成三行。不存在定位骨时禁用着色器中的视线校正。
  void BindEye(const StageScene& scene, size_t batch_index);
  // 单独提交阴影、镜面和次表面散射，透明队列的顺序仅影响主颜色通道。
  void SubmitPrepasses(const BatchMaterial& material, const Instance& instance);
  void SubmitColor(const BatchMaterial& material, const Instance& instance,
                   View transparent_view = kTransparent);
  /// 在覆盖交叠的角色或道具前备份一次底色，以原材质绘完同一透明度组再统一混色。
  View BeginFadeGroup(int group, const float* view, const float* projection);
  // 舞台和演员共享当前镜头的混合队列，离屏监视器也按自己的相机深度排序。
  void DrawScene(const float* view, const float* projection,
                 const StageScene* stage, const Geometry* stage_gpu,
                 const StageScene* actors, const Geometry* actor_gpu,
                 bool update);

  // 天气、粒子和水面
  // 按源图像身份缓存粒子贴图，弱引用失效后允许同一地址重新上传。
  TextureId FxTexture(const std::shared_ptr<const SceneImage>& image,
                      ParticleUpload* prepared = nullptr);
  // 当前可见的批次优先。拍照、监视器和主镜头共享一帧的额外上传预算。
  void CacheParticles(double time, ParticleUpload& prepared);
  // 先创建并清空密度目标，确保材质提交时已有有效句柄。雾点几何由 DrawFx 统一上传。
  void PrepareFogRing();
  // 按相机时间同步采样粒子、天气和涟漪，任一特效关闭时清空对应帧。
  void SampleFx(double time, SceneFx* fx, const FxCamera& camera);
  // 将粒子资源中指定的混合方式转换为 bgfx 的独立颜色与覆盖率因子。
  static uint64_t FxBlendState(FxBlend blend);
  // 合并各特效层的几何写入独立动态缓冲，仍按各自的视图顺序提交。
  void DrawFx(const float* view, const float* proj);

  // 视频层、照片与监视器
  // 绑定 I420 三平面和色彩范围，未提供视频时使用白纹理。
  void BindVideo(const VideoFrame* frame);
  // 使拍照与监视器内容失效，复用其显存分配。
  void ClearFrames();
  // 读取 0 到 4 号照片或 5 号监视器的上一张有效画面，缺帧时返回黑图。
  TextureId CaptureTexture(int index) const;
  // 复制已经绘制的场景到独立照片或监视器双缓冲，避免同帧读写同一附件。
  void TakeSnapshot(View src, int index, const StageScene* stage);
  // 把当前视频转换成舞台表指定尺寸的 RGB 屏幕贴图，独立于全屏视频层。
  void UpdateScreen(const StageScene& scene);
  // 抗锯齿之后、叠加界面之前，写入舞台表指定的监视器目标。
  void WriteStageMonitor(View src);

  // 镜头光源
  // 从场景灯光和原始贴图选择镜头光源，并投影到屏幕空间。
  void ConfigureLens(const float* view, const float* proj,
                     const StageScene* stage, const Geometry* geometry);
  // 先计算光源可见性，再合成太阳与鬼影。光晕、条纹留到测光后处理。
  void LensPass(View src);

  // 后处理与显示
  // 降采样、阈值提亮或复制输入，按目标尺寸计算纹素间距。
  void Image(View id, const char* name, View src, int width, int height,
             float op, float dx, float dy, float threshold = 0,
             const RGB& radii = {2, 2, 2});
  // 以 RGB 三通道各自的半径依次执行水平和垂直高斯模糊。
  void Blur(View a, View b, const char* label_a, const char* label_b, View src,
            int width, int height, const RGB& radii);
  // 曲线参数变化时重新生成 512 项色调映射查找表。
  void Table();
  // 多重采样的深度无法作为普通二维贴图读取，需使用法线附件的线性眼深。
  bool UsesContourDepth() const;
  // MM 在不透明与透明视图之间完成轮廓混色。拍照和监视器也经过这一步。
  void DrawNprFrame(const float* projection);
  // 按依赖顺序合成 FT 脚本描边、景深、光晕、曝光、色调映射和抗锯齿。
  void Finish(double time, const StageScene* stage);
  // 依次执行轮廓、景深和光晕，返回最后写入的 HDR 视图。
  View ApplySurfaceEffects();
  // 在固定分辨率的亮度金字塔上分别生成自动测光和多尺度辉光输入。
  void ReduceBrightness(View current, int width, int height);
  // 根据曝光采样和辉光需求安排一次缩图，暂停时不重复计入同一帧。
  void PrepareBrightness(View current, int width, int height, double time);
  void AverageExposure();
  // 由亮度金字塔构建宽、中、窄三组模糊结果。
  void BuildBloom(int width, int height);
  // 结合曝光、辉光、背景视频和原始色调曲线输出到 RGBA8。
  void ToneMap(View current);
  // 完成 MLAA 或 FXAA 以及超采样缩小，最后拷贝到带黑边的输出区域。
  void Present(double time, const StageScene* stage);

  // 异步回读
  // 把当前 2×2 测光结果复制到可回读纹理，记录对应帧与角色头部位置。
  void CaptureMeter(const std::string& path);
  // 只处理已越过 GPU 栅栏的回读，释放 staging 纹理并写出 CSV。
  void FinishReadings(uint32_t index);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_STATE_H_
