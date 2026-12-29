#ifndef ANYDIVA_SRC_SCENE_SCENE_H_
#define ANYDIVA_SRC_SCENE_SCENE_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "resources/dsc.h"
#include "scene/alpha_order.h"
#include "scene/stage_formats.h"

namespace anydiva {

struct Rom;
struct Song;
class ChartTimeline;
class StageClock;
class CastEffects;
struct CameraCue;

/// 采样后的世界空间镜头，眼点与兴趣点已应用相机父节点变换。
struct CameraView {
  std::array<float, 3> eye, target;
  float fov, roll;  // 垂直视场角与滚转角，单位为弧度。
};

/// 当前曲目的只读 A3DA 镜头库。普通镜头和按演员替换的 BASE 轨分开管理。
class CameraTrack {
 public:
  /// 直接按 PV 编号加载，使用默认 BASE 镜头。
  static CameraTrack Load(const std::filesystem::path& rom_root, int pv_id);
  /// 按曲目与阵容加载镜头，仅在角色和演出位置都匹配时使用指定变体。
  static CameraTrack Load(const std::filesystem::path& rom_root,
                          const Song& song);
  /// 返回已解析的镜头编号数，替代 BASE 不单独计数。
  std::size_t size() const;
  /// 严格按镜头编号和局部帧取样。编号缺失或镜头无效时返回空值。
  std::optional<CameraView> Sample(
      int index, double frame,
      double next_cut_frame = std::numeric_limits<double>::infinity()) const;
  /// 按音频时钟采样并处理切镜边界。末镜缺失时仅允许经 BASE 核实的连续轨迹。
  std::optional<CameraView> Sample(const ChartTimeline& timeline,
                                   const CameraCue& cue,
                                   double song_seconds) const;

 private:
  struct Data;
  std::shared_ptr<const Data> data_;
};

/// CPU 侧纹理和流式更新标记。立方贴图按六个连续的 RGBA 面存放。
struct SceneImage {
  int width{}, height{};
  std::vector<std::uint8_t> rgba;
  std::uint64_t revision{};  // 流式纹理槽使用非零版本号。
  std::string name{};        // A3DA 绑定所用的原始纹理名。
  std::uint64_t last_use{};
  bool cube{};                                // 立方贴图的宽高指单面尺寸。
  std::uint32_t rom_texture_id = UINT32_MAX;  // 物件集合并后仍保留原始纹理 ID。
  // 压缩链自带第 0 级，只有 CPU 查询需要时才额外保留 rgba。RGBA8 仅在链中存放后续级。
  // 上传后释放两个字节数组，保留格式和层数供 Live 更换阵容时核算原资源。
  MipFormat mip_format = MipFormat::kRgba8;
  std::uint8_t source_levels = 1;
  std::vector<std::uint8_t> source_mips{};
};

/// 舞台顶点包含两个 UV 通道、线性 HDR 顶点色及带手性符号的切线。
struct SceneVertex {
  float x, y, z, nx, ny, nz, u, v;
  // 自发光天幕等模型的顶点色可能大于 1。
  std::array<float, 4> color{1, 1, 1, 1};
  float u2{}, v2{};
  std::int16_t tangent[4]{};  // xyz 为 SNORM 切线，w 为副切线手性。
};

/// 按列存储的 4×4 世界矩阵，可直接用于 bgfx::setTransform。
using SceneMatrix = std::array<float, 16>;

/// 原始材质参数及纹理槽。图像下标指向 StageScene::images，颜色保持线性 HDR。
struct SceneMaterial {
  std::string name, shader;
  std::array<float, 4> diffuse{1, 1, 1, 1}, ambient{}, specular{}, emission{};
  float shininess = 20, bump_depth = 1, intensity{}, rim{}, line_light{};
  int normal_image = -1, specular_image = -1, anisotropy{};
  bool unlit{}, force_item_npr{};
  std::uint32_t flags{}, shader_flags{}, blend_flags{};
  int second_image = -1, opacity_image = -1, base_blend{}, second_blend{},
      second_alpha_blend{};
  float second_weight = 1;
  int secondary_uv{};
  bool double_sided{}, no_fog{}, mirror_u{}, mirror_v{}, second_clamp_u{},
      second_clamp_v{};
  bool opacity_clamp_u{}, opacity_clamp_v{}, receive_shadow{},
      hair_transmission{};
  // 0…4 为拍照，5 为脚本 FB05，6 为视频，7 为舞台表指定的实时监视器。
  static constexpr int kMovieFrameSlot = 6;
  static constexpr int kStageMonitorSlot = 7;
  int frame_slot = -1, second_frame_slot = -1, opacity_frame_slot = -1;
  int cube_image = -1;
};

/// 单个实例的 UV、纹理和形变覆盖。负下标继承共享材质。
struct SceneSurface {
  // 两行仿射变换分别作用于 (u, v, 1)。
  std::array<float, 6> uv{1, 0, 0, 0, 1, 0}, second_uv{1, 0, 0, 0, 1, 0};
  int image = -1, second_image = -1, opacity_image = -1, normal_image = -1,
      specular_image = -1;
  // 同一网格的多个实例使用不同形变权重时才分配独立数据。
  std::shared_ptr<const std::vector<SceneVertex>> morph_vertices;
};

/// 舞台透明队列使用子网格球心，前置队列则使用整个网格的原始半径。
/// 两种键都保留在模型空间，独立于剔除用的顶点包围盒。
struct StageBlendBounds {
  std::array<float, 3> center{};
  float mesh_radius{};
  bool sort_by_radius{};
};

/// 共享网格与材质的一组实例。transforms 为空时本帧不提交。
struct SceneBatch {
  std::string name;
  std::vector<SceneVertex> vertices;
  std::vector<std::uint32_t> indices;
  int image = -1;
  bool transparent{}, alpha_test{}, additive{}, ignore_alpha{}, clamp_u{},
      clamp_v{};
  // 每个可见实例对应一个世界变换。
  std::vector<SceneMatrix> transforms;
  SceneMaterial material;
  // 镜像已烘焙进网格。仅在反射通道使用，保持原有世界变换和绕序。
  bool reflection_only{};
  bool axial_billboard{};   ///< 原始网格属性 0x2。绕局部 Y 轴朝向当前镜头。
  bool camera_billboard{};  ///< 原始网格属性 0x8。跟随相机旋转，保持实例位置。
  // 静态材质时为空，否则与 transforms 逐项对应。
  std::vector<SceneSurface> surfaces;
  // 形变网格使用动态顶点缓冲，上传后仍需保留 CPU 顶点供后续更新。
  std::uint64_t vertex_revision{};
  float morph_weight{};
  bool is_prop{};
  bool cast_shadow = true;
  int shadow_index =
      -1;  ///< 本帧 shadow_centers 下标。跟随角色的道具共享其投影分区，舞台无所属角色。
  // DSC CHARA_COLOR 仅包裹所属角色的装备绘制。道具和舞台继续保留自身材质行为。
  bool chara_color_enabled = true;
  float
      cloth_wet{};  ///< DSC CLOTH_WET 按角色槽位采样的湿润度 [0,1]，道具和舞台始终为零。
  // 仅 TIGHTS 使用。每个蒙皮顶点保存未加遮罩的关节对弯曲度。
  std::vector<float> weave_bend;
  // 角色、程序生成的批次和缺少有效球界的舞台使用顶点包围盒回退。
  std::optional<StageBlendBounds> stage_blend;
  AlphaOrder alpha_order;  ///< 演出整体淡出使用的透明队列，按当前帧重建。
};

/// 可重复采样的舞台。静态纹理在 dynamic_start 之前，后续槽位可由动画复用。
class StageScene {
 public:
  std::vector<SceneBatch> batches;
  std::vector<SceneImage> images;
  std::vector<std::string> warnings;
  std::size_t dynamic_start = SIZE_MAX;
  std::size_t stream_bytes{};
  int halo_image = -1, streak_image = -1, ghost_image = -1, sun_image = -1;
  int movie_image = -1;  // 静态视频目标在 images 中的下标，−1 表示无绑定。
  int stage_monitor_image =
      -1;  // 使用原始纹理的尺寸，屏幕内容由渲染管线跨帧保存。
  std::vector<SceneMatrix>
      heads;  // 点测光使用的头部关节局部空间到世界空间变换。
  std::vector<std::array<float, 3>> lead_centers;
  // 每个可见演员提供一个世界空间骨盆中心，道具不参与。
  std::vector<std::array<float, 3>> shadow_centers;
  unsigned
      shadow_slots{};  ///< 按演出槽标记参与投影取景的演员，防止同人数换人时沿用旧中心。
  // heads 按演员槽升序紧密存放。位 i 标记槽 i 存在测光关节，缺失时
  // 后一位演员不能借用该槽的遮挡查询或测光权重。
  unsigned head_slots{};
  CameraTargets
      camera_targets;  ///< 编辑镜头跟随使用原始槽号，不依赖测光或阴影。
  // 按原始演出槽存放遮挡方片的局部前移量（米），不随紧密存放的 heads 改变槽号。
  std::array<float, 6> face_depth{};
  // FT 角膜反射使用眼部骨骼调色板中首个关节的逆变换。
  std::vector<std::pair<std::size_t, SceneMatrix>> eye_anchors;

  /// 仅读取指定物件集，适用于独立几何检查。
  static StageScene Load(const std::filesystem::path& archive_path);
  /// 按场次绑定舞台、外部物件和动画。effects 只在加载期间借用，缺省使用歌曲默认阵容。
  /// stop 借用到函数返回。取消抛出 LoadCancelled，未完成的几何和像素随局部对象一起释放。
  /// cache_bytes 为当前演出的舞台缓存总预算。基础归档与序列优先，额外清晰度只使用单场预算内的余量。
  static StageScene Load(const Rom& rom, const Song& song,
                         std::string_view stage_name,
                         const ChartTimeline* timeline = nullptr,
                         const CastEffects* effects = nullptr,
                         const std::atomic_bool* stop = nullptr,
                         std::size_t cache_bytes = 512u << 20,
                         StageFormats formats = {});
  /// 更新当前场次的实例、形变与纹理。两个时间参数分别为舞台局部秒数和歌曲秒数。
  /// playback 仅供场次 A3DA 读取已观察到的派发时刻。离线单帧使用脚本原点。
  void Sample(int field_index, double field_seconds, double song_seconds,
              const StageClock* playback = nullptr);

 private:
  struct Layout;
  std::shared_ptr<const Layout> layout_;
  std::uint64_t generation_{};
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_SCENE_H_
