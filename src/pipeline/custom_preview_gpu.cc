#include "pipeline/custom_preview_gpu.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>

#include <bx/math.h>

#include "pipeline/pipeline.h"

namespace anydiva {
namespace {
// 六个预览视图先于菜单图块 97 执行。每个模型独占对应的颜色和深度附件。
constexpr uint16_t kFirstPreviewView = 91;
constexpr uint16_t kMenuCompositeView = 97;
constexpr uint16_t kWidth = 640, kHeight = 960;
constexpr auto kColor = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A;
constexpr auto kComposite = BGFX_STATE_BLEND_FUNC_SEPARATE(
    BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA,
    BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);

template <typename Handle>
void Release(Handle handle) {
  if (bgfx::isValid(handle))
    bgfx::destroy(handle);
}

// 预览与舞台材质分别读取各纹理自己的寻址标志，眼睛与发丝的 UV 可能越界。
uint32_t Address(bool u, bool v) {
  return (u ? BGFX_SAMPLER_U_CLAMP : 0u) | (v ? BGFX_SAMPLER_V_CLAMP : 0u);
}
}  // namespace

CustomPreviewGpu::~CustomPreviewGpu() {
  Release(target_);
  Release(program_);
  Release(base_);
  Release(mask_);
  Release(second_);
  Release(options_);
  Release(layers_);
  Release(tint_);
  Release(detail_);
  Release(specular_);
  Release(normal_);
}

// 延迟到第一套造型完成再申请目标。句柄由析构函数统一收回，包括初始化失败的中间产物。
void CustomPreviewGpu::Initialize() {
  program_ = MakeProgram("vs_custom", "fs_custom");
  auto uniform = [](const char* name, bgfx::UniformType::Enum type) {
    auto handle = bgfx::createUniform(name, type);
    if (!bgfx::isValid(handle))
      throw std::runtime_error("Custom preview uniform unavailable");
    return handle;
  };
  base_ = uniform("s_customBase", bgfx::UniformType::Sampler);
  mask_ = uniform("s_customMask", bgfx::UniformType::Sampler);
  second_ = uniform("s_customSecond", bgfx::UniformType::Sampler);
  options_ = uniform("u_customOptions", bgfx::UniformType::Vec4);
  detail_ = uniform("u_customDetail", bgfx::UniformType::Vec4);
  specular_ = uniform("s_customSpec", bgfx::UniformType::Sampler);
  normal_ = uniform("s_customNormal", bgfx::UniformType::Sampler);
  tint_ = uniform("u_customTint", bgfx::UniformType::Vec4);
  layers_ = uniform("u_customLayers", bgfx::UniformType::Vec4);
  constexpr uint8_t pixel[]{255, 255, 255, 255};
  white_.Update(1, 1, pixel);
  constexpr auto flags =
      BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
  auto color = bgfx::createTexture2D(kWidth, kHeight, false, 1,
                                     bgfx::TextureFormat::RGBA8, flags);
  auto depth =
      bgfx::createTexture2D(kWidth, kHeight, false, 1, bgfx::TextureFormat::D16,
                            BGFX_TEXTURE_RT_WRITE_ONLY);
  if (bgfx::isValid(color) && bgfx::isValid(depth)) {
    const bgfx::TextureHandle targets[]{color, depth};
    target_ = bgfx::createFrameBuffer(2, targets, true);
  }
  if (!bgfx::isValid(target_)) {
    Release(color);
    Release(depth);
    throw std::runtime_error("Custom preview framebuffer unavailable");
  }
}

ImTextureID CustomPreviewGpu::Render(const StageScene& scene,
                                     Geometry& geometry, bool toon, float angle,
                                     float zoom, int channel) {
  if (channel < 0 || channel >= kMenuCompositeView - kFirstPreviewView)
    throw std::out_of_range("Custom preview channel");
  const auto preview_view = bgfx::ViewId(kFirstPreviewView + channel);
  if (!bgfx::isValid(target_))
    Initialize();
  float view[16], projection[16];
  // 放大时把视线移向头肩，保持头饰仍在视口内，并从各个角度查看背饰。
  const float half_height = .93f / zoom;
  const float half_width = half_height * kWidth / kHeight;
  const float y = .83f + (.93f - half_height) * .87f;
  bx::mtxLookAt(view, {4 * std::sin(angle), y, 4 * std::cos(angle)}, {0, y, 0},
                {0, 1, 0}, bx::Handedness::Right);
  bx::mtxOrtho(projection, -half_width, half_width, -half_height, half_height,
               .1f, 8.f, 0, bgfx::getCaps()->homogeneousDepth,
               bx::Handedness::Right);
  bgfx::setViewName(preview_view, "Custom model");
  bgfx::setViewFrameBuffer(preview_view, target_);
  bgfx::setViewRect(preview_view, 0, 0, kWidth, kHeight);
  bgfx::setViewTransform(preview_view, view, projection);
  bgfx::setViewClear(preview_view, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0u,
                     1.f);
  bgfx::setViewMode(preview_view, bgfx::ViewMode::Sequential);
  bgfx::touch(preview_view);

  auto image = [&](int id) {
    return id >= 0 && size_t(id) < geometry.images_.size() &&
                   geometry.images_[id]
               ? geometry.images_[id].Get()
               : white_.Get();
  };
  // 先写不透明深度。透明发丝和饰品使用覆盖率混合，AET 直接读取预乘颜色。
  for (bool translucent : {false, true}) {
    for (size_t i = 0; i < scene.batches.size(); ++i) {
      const auto& b = scene.batches[i];
      const auto& draw = geometry.draws_[i];
      if (b.transforms.empty() ||
          (b.transparent || b.additive) != translucent ||
          !bgfx::isValid(draw.dynamic) || !bgfx::isValid(draw.indices))
        continue;
      const auto& m = b.material;
      const bool tights = m.shader == "TIGHTS";
      const bool use_mask = m.opacity_image >= 0 && !tights;
      const float source = use_mask                     ? 2.f
                           : (b.ignore_alpha || tights) ? 0.f
                                                        : 1.f;
      const float detail[]{float(m.normal_image >= 0),
                           float(m.specular_image >= 0), float(m.anisotropy),
                           float(tights || m.shader == "CLOTH")};
      const float alpha = (m.blend_flags & 2) ? m.diffuse[3] : 1.f;
      const float options[]{source, b.alpha_test ? .5f : 0.f, float(toon),
                            float(m.shader == "HAIR")};
      const float layers[]{float(m.second_image >= 0 && !m.hair_transmission),
                           float(m.shader == "SKIN"),
                           float(m.shader == "EYEBALL"), float(translucent)};
      std::array<float, 4> tint =
          b.image >= 0 ? std::array<float, 4>{1, 1, 1, 1} : m.diffuse;
      tint[3] = alpha;
      draw.Upload(b, false, false);
      bgfx::setVertexBuffer(0, draw.dynamic);
      bgfx::setIndexBuffer(draw.indices);
      bgfx::setTransform(b.transforms.front().data());
      bgfx::setUniform(options_, options);
      bgfx::setUniform(layers_, layers);
      bgfx::setUniform(tint_, tint.data());
      bgfx::setUniform(detail_, detail);
      bgfx::setTexture(3, specular_, image(m.specular_image),
                       Address(b.clamp_u, b.clamp_v));
      bgfx::setTexture(4, normal_, image(m.normal_image),
                       Address(b.clamp_u, b.clamp_v));
      bgfx::setTexture(0, base_, image(b.image), Address(b.clamp_u, b.clamp_v));
      bgfx::setTexture(1, mask_, image(m.opacity_image),
                       Address(m.opacity_clamp_u, m.opacity_clamp_v));
      bgfx::setTexture(2, second_, image(m.second_image),
                       Address(m.second_clamp_u, m.second_clamp_v));
      bgfx::setState(kColor | BGFX_STATE_DEPTH_TEST_LEQUAL |
                     (m.double_sided ? 0 : BGFX_STATE_CULL_CW) |
                     (translucent ? kComposite : BGFX_STATE_WRITE_Z));
      bgfx::submit(preview_view, program_);
    }
  }
  return ImTextureID(bgfx::getTexture(target_).idx) + 1;
}
}  // namespace anydiva
