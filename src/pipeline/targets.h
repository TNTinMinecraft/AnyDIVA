#ifndef ANYDIVA_SRC_PIPELINE_TARGETS_H_
#define ANYDIVA_SRC_PIPELINE_TARGETS_H_

#include <cstdint>

#include <bgfx/bgfx.h>

#include "pipeline/pipeline.h"
#include "scene/render_params.h"

namespace anydiva::pipeline_detail {
using TextureId = bgfx::TextureHandle;
using Format = bgfx::TextureFormat;
using V = RenderParams::RGBA;
using RGB = RenderParams::RGB;
inline constexpr uint32_t kClampUv =
    BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
// 抓帧中缩图、辉光链的双线性采样在屏幕外读零，不能把最外一列亮点拉长。
inline constexpr uint32_t kBlackBorder = BGFX_SAMPLER_U_BORDER |
                                         BGFX_SAMPLER_V_BORDER |
                                         BGFX_SAMPLER_BORDER_COLOR(0);
inline constexpr uint64_t kColor = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A;
inline constexpr uint64_t kOver = BGFX_STATE_BLEND_FUNC_SEPARATE(
    BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA,
    BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);
inline constexpr V kZero{}, kOne{1, 1, 1, 1};

// 补齐着色器常量的第四通道，例如高光指数、遮罩或饱和度。
inline V Vec(const RGB& rgb, float w = 0) {
  return {rgb[0], rgb[1], rgb[2], w};
}

// 按依赖次序排列 bgfx view。0～2 留给后景，97 之后由前景、HUD 和 ImGui 使用。
enum View : uint16_t {
  kMovieScreen = 3,
  kFogDensity,
  kShadow,
  kShadowH,
  kShadowV,
  kShadowMin,
  kShadowErode,
  kShadowMask,
  kShadowBox,
  kShadowStage,
  kScatter,
  kScatterCopy,
  kScatterDown,
  kScatterBlur,
  kMirror,
  kMirrorBlur,
  // 两种风格都在透明物件混色前完成轮廓提取和叠墨。
  kOpaque,
  kParticleCutout,
  kContour,
  kOutline,
  kTransparent,
  // 角色与道具各有六个透明度槽。每个已用组只需两个顺序视图，全部复用一张备份。
  kFadeCopy,
  kFadeLast = kFadeCopy + 2 * 12 - 1,
  kWeatherFx,
  kSplashFx,
  kParticleFx,
  kFocusDown,
  kFocusH,
  kFocusV,
  kFocus,
  kVisibility,
  kLens,
  kHalf,
  kQuarter,
  kEighth,
  kBright,
  kSmall,
  kMedium,
  kWide,
  kFaceProbeA,
  kFaceProbeB,
  kMeterDown,
  kMeasure,
  kHistoryA,
  kHistoryB,
  kMeter,
  kCone,
  kGlowH,
  kGlowV,
  kMidH,
  kMidV,
  kWideH,
  kWideV,
  kBloomComposite,
  kTone,
  kEdges,
  kWeights,
  kResolve,
  kPhotoA,
  kPhotoB,
  kPhotoC,
  kPhotoD,
  kPhotoE,
  kMonitorA,
  kMonitorB,
  kStageMonitorA,
  kStageMonitorB,
  kDownsample,
  kPresent,
  kCount
};

static_assert(kCount <= 97, "Scene views overlap the foreground compositor");
static_assert(kOpaque < kParticleCutout && kParticleCutout < kContour &&
              kContour < kOutline && kOutline < kTransparent);
static_assert(kResolve < kPhotoA && kMonitorB < kStageMonitorA &&
              kStageMonitorB < kPresent);
static_assert(kScatter < kScatterCopy && kScatterCopy < kOpaque);
static_assert(kEdges < kWeights && kWeights < kResolve);

// 7011 的 SSS 在主场景覆盖前已缩到独立纹理。查看原图或开启 MSAA 时仍需独立附件。
inline constexpr bool ReuseScatter(int samples, bool inspecting, bool overview,
                                   View selected) {
  return samples <= 1 && !(inspecting && (overview || selected == kScatter));
}

static_assert(ReuseScatter(1, true, false, kResolve) &&
              !ReuseScatter(2, false, false, kResolve) &&
              !ReuseScatter(1, true, true, kResolve) &&
              !ReuseScatter(1, true, false, kScatter) &&
              ReuseScatter(1, false, true, kScatter));

// 生成面积权重后，MLAA 合成只读色调映射和权重。预览边缘时保留原图。
inline constexpr bool ReuseEdges(int aa, bool inspecting, bool overview,
                                 View selected) {
  return aa == 0 && !(inspecting && (overview || selected == kEdges));
}

static_assert(ReuseEdges(0, true, false, kResolve) &&
              !ReuseEdges(1, false, false, kResolve) &&
              !ReuseEdges(0, true, true, kResolve) &&
              !ReuseEdges(0, true, false, kEdges) &&
              ReuseEdges(0, false, false, kEdges));

// 轮廓合成只借用不透明场景的颜色。透明物件和特效还要继续用原深度做遮挡测试。
inline constexpr bool SharesSceneColor(View id) {
  return id == kParticleCutout || id == kOutline || id == kTransparent ||
         (id >= kWeatherFx && id <= kParticleFx) ||
         (id >= kFadeCopy && id <= kFadeLast && (id - kFadeCopy) % 2 == 1);
}

// 共享的颜色附件继承场景的 MSAA 倍率。轮廓特征本身是单采样 RGBA8。
inline constexpr bool UsesSceneSamples(View id) {
  return id == kOpaque || SharesSceneColor(id);
}

// 7943 #219–221 与 #240–243。景深降采样和 MLAA 面积搜索需要线性插值，
// 其后的圆盘采样、边缘判别和按方向合成则必须读取单个纹素。
inline constexpr uint32_t SourceSampler(View id, int aa) {
  if (id == kTone || id == kFaceProbeA || id == kFaceProbeB ||
      id == kFocusV || id == kFocus || id == kEdges ||
      (id == kResolve && aa == 0))
    return kClampUv | BGFX_SAMPLER_POINT;
  if ((id >= kHalf && id <= kMeasure) || (id >= kCone && id <= kBloomComposite))
    return kBlackBorder;
  return kClampUv;
}

static_assert(SourceSampler(kWeights, 0) == kClampUv &&
              SourceSampler(kResolve, 0) == (kClampUv | BGFX_SAMPLER_POINT) &&
              SourceSampler(kResolve, 1) == kClampUv &&
              SourceSampler(kPresent, 0) == kClampUv);

// 每个程序独占一个 bgfx 句柄，禁止拷贝后重复销毁。
struct Program {
  bgfx::ProgramHandle handle;

  Program(const char* vs, const char* fs) : handle(MakeProgram(vs, fs)) {}

  ~Program() { bgfx::destroy(handle); }

  Program(const Program&) = delete;
  Program& operator=(const Program&) = delete;
};

// Uniform 的名称、数组长度及类型必须与嵌入式着色器匹配。
struct Uniform {
  bgfx::UniformHandle handle;

  explicit Uniform(const char* name,
                   bgfx::UniformType::Enum type = bgfx::UniformType::Vec4,
                   uint16_t count = 1)
      : handle(bgfx::createUniform(name, type, count)) {}

  ~Uniform() { bgfx::destroy(handle); }

  Uniform(const Uniform&) = delete;
  Uniform& operator=(const Uniform&) = delete;

  // 提交一个 Vec4。矩阵和数组需显式指定元素个数。
  void Set(const V& v) const { bgfx::setUniform(handle, v.data()); }

  // 槽号由着色器约定，后处理默认禁止绕回另一侧采样。
  void Bind(uint8_t slot, TextureId texture, uint32_t flags = kClampUv) const {
    bgfx::setTexture(slot, handle, texture, flags);
  }
};

struct Sampler : Uniform {
  explicit Sampler(const char* name)
      : Uniform(name, bgfx::UniformType::Sampler) {}
};

// 颜色、法线与深度附件由 fb 引用。共享视图不绑定法线。
struct Target {
  bgfx::FrameBufferHandle fb = BGFX_INVALID_HANDLE;
  TextureId tex = BGFX_INVALID_HANDLE, aux = BGFX_INVALID_HANDLE,
            depth = BGFX_INVALID_HANDLE;
  int width{}, height{}, draws{};
  bool borrowed{};
  const char* name{};
  Target() = default;

  ~Target() { Clear(); }

  Target(const Target&) = delete;
  Target& operator=(const Target&) = delete;

  // 放弃本视图对各附件的引用，名称与统计由 ResetFrame 单独维护。
  void Clear() noexcept;
  // 同尺寸且附件来源不变时复用，MSAA 变化由 Resize 统一失效。
  void Create(View id, int w, int h, Format::Enum format, bool z, int samples,
              Target* shared);
};

// 所有后处理视图共享一个不可变三角形，纹理方向在创建设备时确定。
struct ScreenTriangle {
  bgfx::VertexBufferHandle handle;
  ScreenTriangle();
  ~ScreenTriangle() { bgfx::destroy(handle); }
  ScreenTriangle(const ScreenTriangle&) = delete;
  ScreenTriangle& operator=(const ScreenTriangle&) = delete;
};
}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_TARGETS_H_
