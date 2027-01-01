#ifndef ANYDIVA_SRC_SCENE_RENDER_PARAMS_H_
#define ANYDIVA_SRC_SCENE_RENDER_PARAMS_H_

#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>

#include "resources/dsc.h"
#include "scene/ibl.h"
#include "scene/lights.h"

namespace anydiva {

struct Rom;
struct Song;

/// 当前帧的镜头、光照和后处理参数快照。颜色通道和材质参数保留原始动态范围。
struct RenderParams {
  using RGB = std::array<float, 3>;
  using RGBA = std::array<float, 4>;

  // F2 景深前三项为世界空间距离，比例非正时关闭滤镜，以 720p 为参考分辨率。
  float dof_distance{}, dof_range{}, dof_fuzz{}, dof_ratio{};

  // exposure 已合成 ADP 手动值、倍率与 PSE X，零表示刻意压黑。
  float exposure = 2, gamma = 1, saturation = 1;
  float pse_exposure_scale = 1.f;  // YCC 查表坐标使用 X/16，禁止再乘到曝光上。
  // 最近一次生效的 ADP 84 号事件。零表示没有请求，持续时间由渲染帧推进。
  unsigned meter_event{};
  int saturation_power = 1,
      tone_map = 0;  // 0 YCC exponent, 1 RGB linear, 2 RGB linear2
  bool auto_exposure = true;
  bool
      authored_exposure{};  ///< 当前 A3DA 明确写入曝光值，允许曝光为 0 的黑场。
  RGB tone_scale{1, 1, 1}, tone_offset{};
  RGBA fade_color{};  // 最终着色器常量，乘色和加色的 RGB 已乘过强度。
  int fade_mode{};    // 0 普通混合，1 乘色，2 加色。
  RGB bloom_sigma{2.4f, 2.4f, 2.4f},
      bloom_intensity{1, 1, 1};  // 高斯标准差取原始值的 0.8 倍。
  RGB flare{1, 1, .5f};          // 光晕、光束、鬼影。

  std::shared_ptr<const IblProbe> probe;
  std::array<RGBA, 3> probe_rotation{
      {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
  ActorLight character{{.3812291f, .6862124f, .6194973f},
                       {.8f, .8f, .8f},
                       {.3f, .3f, .3f},
                       false,
                       {.6f, .6f, .6f}};
  ActorLight stage{{.3812291f, .6862124f, .6194973f},
                   {.72f, .72f, .72f},
                   {.28f, .28f, .28f},
                   false,
                   {.3f, .3f, .3f}};
  ActorLight fill{{0, 1, 0}, {}},
      sun{{}, {}};  // sun.direction 存放世界空间位置。
  RGBA char_color0{}, char_color1{};
  std::array<float, 2> face_fill{.0724744f, .06f};
  bool stage_probe{};  // 回退贴图不覆盖舞台主光方向。
  RGB character_specular_base{.6f, .6f,
                              .6f};  // 探针使用 ADP 颜色调整前的镜面光。
  bool additional_light{};  // MM nonsss 正在用 ADP 灯光。曝光轨单独求值。
  DscRenderState script;    ///< 场表及 TOON 的最后写入，不包含玩家的全局画风。
  float character_lightness = 1.f;  ///< 未应用 ADP 的曲目角色亮度。

  /// 主场景按全局画风或原始 R=1 提取轮廓，与材质程序、测光和 SSS 无关。
  bool DrawContour(bool toon) const { return toon || script.npr_type == 1; }

  /// 两个 NPR1 衣料程序共用高光系数。仅 nonsss 的有效 ADP 14 可覆盖 DSC。
  float ClothSpecularGain() const {
    return additional_light && npr[1][1] >= 0.f ? npr[1][1] : script.toon_gain;
  }

  // 前八行为 g_npr_param，末行为调试标志。0.y 已包含逐曲角色亮度，
  // 4.xyz 分别控制皮肤、头发和衣料的漫反射 IBL 强度。
  std::array<RGBA, 9> npr{{{.85f, 1.55f, 1, 1},
                           {0, .2f, 1.6f, 3},
                           {1, .2f, .7f, .585f},
                           {.7f, .05f, .1f, .3f},
                           {1.2f, .2f, .1f, .1f},
                           {1.1f, 1, 2.8f, .8f},
                           {.75f, 1, 1, .7f},
                           {1, .6f, 1, 1},
                           {0, 1, .6f, 1}}};

  RGB shadow_direction{.3812291f, .6862124f,
                       .6194973f};  // 指向主光的单位向量。
  RGB shadow_ambient{.4f, .4f, .4f};
  std::optional<float>
      shadow_range;  // DSC 86 以世界单位指定，未设置则保留空值。
  bool reflection{};
  bool stage_only_reflection{};  ///< 仅舞台代理参与的反射通道仍为地板提供纹理。

  /// 自动模式尊重舞台反射类型。调试时显式强制开启仍能预览角色倒影。
  bool AllowsActorReflection(bool forced) const {
    return forced || !stage_only_reflection;
  }

  RGBA clip_plane{0, -1, 0,
                  0};  // 世界位置与平面法线点乘后加 w 得到有符号距离。
  RGBA reflect_diffuse{0, 0, 0, 1}, reflect_ambient{0, 0, 0, 1},
      reflect_specular{0, 0, 0, 1};

  /// 保留资源的原始起止值，待场次与动画合成后再换算着色器参数。
  struct Fog {
    float density{}, start{}, end{};
    RGB color{};

    struct ShaderRange {
      float start;
      float inverse_range;
    };

    /// 原始区间的有符号斜率。高度雾保留方向，零宽区间禁用斜率。
    float InverseRange() const {
      return std::abs(end - start) > 1.e-5f ? 1.f / (end - start) : 0.f;
    }

    /// 深度雾按原版 0x3F4618 修正起点，终点保持不变。大坐标下减法
    /// 可能舍入回终点，此时按 0x4D5547 输出零斜率，不能写死为 100。
    ShaderRange DepthRange() const {
      if (density == 0.f && start == end)
        return {start, 0.f};
      const float first = start < end ? start : end - .01f;
      const float width = end - first;
      return {first, width > 0.f ? 1.f / width : 0.f};
    }

    /// 高度按世界坐标采样，不套用深度雾的近端修正。
    ShaderRange HeightRange() const { return {start, InverseRange()}; }
  };

  Fog depth_fog, height_fog;

  /// DSC 辉光预设。过渡参数独立于舞台 glow 表保存。
  struct BloomPreset {
    RGB color, bright_pass;
    float range;
    int transition;
    double start;
  };

  /// DSC 色彩校正预设及生效时间，start 以音频秒数表示。
  struct ColorPreset {
    float hue, saturation, lightness, exposure;
    RGB gamma;
    float contrast;
    int transition;
    double start;
  };

  std::optional<BloomPreset> bloom_preset;
  std::optional<ColorPreset> color_preset;
  /// stage_data.bin 的舞台行号。测光比较舞台身份，不能用频繁变化的场次或物件集编号。
  int stage_row = -1;
};

/// 主视口持有后处理任务的三个实播进度，同拍的二次取景仅读数据。
class PostProcessClock {
 public:
  void Reset() noexcept { *this = {}; }

 private:
  friend class RenderParamTrack;
  // 93 和 94 从上次已完成的记录开始。source 为该记录序号，0 表示默认记录。
  // 最后一次写入和下一次更新的进度分开保存，允许一步跨过终点。
  struct PresetStep {
    std::size_t next{}, source{};
    float progress = -1.f, weight{};
    double written{};
  };
  PresetStep bloom_, color_;
  std::optional<double> last_;
  std::size_t next_{};
  bool enabled_{};
  float progress_ = -1.f;
  std::array<float, 4> from_{}, value_{};
};

/// 每张谱面创建一次。采样只读且不访问磁盘，所引用的时间轴须保持有效。
class RenderParamTrack {
 public:
  /// 从曲目、场次、灯光归档与相机轨道构建渲染参数索引。
  RenderParamTrack(const Rom&, const Song&, const ChartTimeline&);
  /// 纯精灵场和显式清场不取景。未知的舞台资源仍由加载器决定如何回退。
  bool StageVisible(double seconds) const;
  /// 当前舞台或场次灯光表最近一次重新装入的序号。连续使用同一舞台的空场不改变序号。
  std::size_t LightRevision(double seconds, bool toon) const;
  /// 演出 AET 的实例透明度。秒数相对 MUSIC_PLAY，缺少 ADP 时返回 1。
  float AetOpacity(double seconds, bool toon) const;
  /// 景深、颜色和辉光各自先写值再推进步长。显式定位前须清空 clock。
  void AdvancePost(PostProcessClock& clock, double seconds,
                   float step = 1.f) const;
  /// 按相对 MUSIC_PLAY 的秒数读取参数。toon 选择 MM，scatter 在 MM 内选择 SSS 或 nonsss 灯光组。
  /// alternate_lighting 对应全局 b9，只有 MM 可以选择第二灯光槽。ADP 时钟不受它影响。
  RenderParams Sample(std::string_view stage, double seconds, bool toon = false,
                      bool scatter = false, bool alternate_lighting = false,
                      const PostProcessClock* clock = nullptr) const;

 private:
  struct Data;
  std::shared_ptr<const Data> data_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_RENDER_PARAMS_H_
