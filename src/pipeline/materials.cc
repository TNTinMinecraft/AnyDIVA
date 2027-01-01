#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include <bx/math.h>

#include "pipeline/billboard.h"
#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

namespace {
// 沿用材质表里的源、目标混合因子。叠加灯光时单独限制覆盖率，防止 alpha 失真。
uint64_t MaterialBlend(const SceneBatch& batch) {
  static constexpr uint64_t kFactors[]{
      BGFX_STATE_BLEND_ZERO,      BGFX_STATE_BLEND_ONE,
      BGFX_STATE_BLEND_SRC_COLOR, BGFX_STATE_BLEND_INV_SRC_COLOR,
      BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA,
      BGFX_STATE_BLEND_DST_ALPHA, BGFX_STATE_BLEND_INV_DST_ALPHA,
      BGFX_STATE_BLEND_DST_COLOR, BGFX_STATE_BLEND_INV_DST_COLOR};
  auto bits = batch.material.blend_flags;
  auto src = (bits >> 5) & 15, dst = (bits >> 9) & 15;
  if (src >= 10 || dst >= 10 || (!src && !dst) || !(bits & 3))
    return kOver;
  return BGFX_STATE_BLEND_FUNC_SEPARATE(kFactors[src], kFactors[dst],
                                        BGFX_STATE_BLEND_INV_DST_ALPHA,
                                        BGFX_STATE_BLEND_ONE);
}

constexpr uint32_t kAniso =
    BGFX_SAMPLER_MIN_ANISOTROPIC | BGFX_SAMPLER_MAG_ANISOTROPIC;

// U/V 独立处理，副贴图和透明度通道不继承主贴图的重复设置。
uint32_t WrapFlags(bool clamp_u, bool clamp_v) {
  return (clamp_u ? BGFX_SAMPLER_U_CLAMP : 0u) |
         (clamp_v ? BGFX_SAMPLER_V_CLAMP : 0u);
}

// stage_mode.x 对应着色器中的漫反射、简化 Blinn、高光、舞台和 FT 天幕分支。
float StageVariant(const SceneMaterial& m, bool toon) {
  if (!toon && m.shader == "SKY")
    return 4;
  if (m.shader == "STAGE")
    return 3;
  if (m.shader == "LAMBERT" || !(m.shader_flags & 32))
    return 0;
  if (m.shader == "BLINN" && !(m.shader_flags & 64) && !(m.flags & 256))
    return 1;
  return 2;
}

// 负值启用头发透光。舞台原始混合编号 6、4、16 分别对应着色器的 2、3、4。
float LayerBlend(const SceneMaterial& m, bool character, int second_image) {
  if (second_image < 0)
    return 0;
  if (m.hair_transmission)
    return -1;
  if (character)
    return 1;
  switch (m.second_blend) {
    case 6:
      return 2;
    case 4:
      return 3;
    case 16:
      return 4;
    default:
      return 1;
  }
}
}  // namespace

// 每个网格批次只解析一次材质和光源。所有引用只在本次 DrawScene 调用期间有效。
struct Pipeline::Impl::BatchMaterial {
  const StageScene& scene;
  const Geometry& gpu;
  size_t index;
  const SceneBatch& batch;
  const Geometry::Draw& mesh;
  const SceneMaterial& m;
  bool actor, blend, character, skin, hair, eye_ball, fabric, ft_body, tights,
      weave;
  uint32_t wrap;
  uint64_t cull;
  V sample{}, spec{}, env{}, direct{}, back{};

  // 道具即使附在角色上，也可能使用舞台光源。先由着色器类型确定光源，再计算 FT 专用参数。
  BatchMaterial(const Impl& owner, const StageScene& source,
                const Geometry& resources, size_t i, bool actor_mesh,
                bool update)
      : scene(source),
        gpu(resources),
        index(i),
        batch(source.batches[i]),
        mesh(resources.draws_[i]),
        m(batch.material),
        actor(actor_mesh) {
    const bool toon = owner.toon;
    const auto& params = owner.params;
    blend = batch.alpha_order.queue ? batch.alpha_order.Blended()
                                    : batch.transparent || batch.additive;
    character = actor && m.shader != "STAGE" && m.shader != "BLINN" &&
                m.shader != "LAMBERT" && m.shader != "CONSTANT";
    const auto& l = character ? params.character : params.stage;
    const bool item = toon && m.force_item_npr;
    skin = !item && m.shader == "SKIN";
    hair = !item && m.shader == "HAIR";
    eye_ball = !item && m.shader == "EYEBALL";
    // 0x4D45CA 仅在 NPR 且关闭散射时选 tights_npr1_nonsss。两种程序
    // 都从顶点弯曲量和第二套 UV 读取厚度，材质改派为饰物后不再读它们。
    tights = character && !item && m.shader == "TIGHTS";
    fabric = tights || (!item && m.shader == "CLOTH" && !m.anisotropy &&
                        m.ambient[3] < 1.f);
    cull = m.double_sided ? 0 : BGFX_STATE_CULL_CW;
    wrap = kAniso | WrapFlags(batch.clamp_u, batch.clamp_v) |
           (m.mirror_u ? BGFX_SAMPLER_U_MIRROR : 0u) |
           (m.mirror_v ? BGFX_SAMPLER_V_MIRROR : 0u);
    sample = {batch.alpha_test && !blend ? .5f : 0.f, float(batch.ignore_alpha),
              (m.blend_flags & 2) ? m.diffuse[3] : 1.f,
              float(blend && ((m.blend_flags >> 9) & 15) == 3)};
    spec = m.specular;
    ft_body = (tights && (!toon || owner.sss)) ||
              (!toon && character && (skin || hair || m.shader == "CLOTH"));
    spec[3] = ft_body ? std::max(1.f, m.shininess)
                      : std::clamp(m.shininess, 4.f, 160.f);
    const auto& colors = owner.resident->colors;
    const RGB& key_color = colors[character ? 0 : 1];
    // 0x431E68 先由 IBL 和基础镜面色生成场景常量 cb1[27]、cb1[29]。
    // ADP 随后覆盖 cb1[16]，不能用覆盖值再计算一次背光。
    constexpr float kSpecularScale = 20.4317398071f;
    const RGB& base_specular =
        character ? params.character_specular_base : l.specular;
    for (int k = 0; k < 3; ++k) {
      spec[k] = ((m.shader_flags & 32) || eye_ball)
                    ? std::clamp(spec[k], 0.f, 2.f)
                    : 0.f;
      env[k] = key_color[k] * l.diffuse[k];
      direct[k] = key_color[k] * base_specular[k] * kSpecularScale;
      back[k] = colors[2][k] * base_specular[k] * kSpecularScale;
    }
    direct[3] = float(owner.opt.ibl);
    weave = mesh.Upload(batch, update, tights);
  }
};

// 保留同一网格各实例的纹理替换与 UV。只有 Morph 临时顶点属于 bgfx 当帧分配器。
struct Pipeline::Impl::Instance {
  // 透明队列延迟到所有实例收集后才提交，不能借用循环内的朝向矩阵。
  SceneMatrix transform;
  const bgfx::TransientVertexBuffer* morph;
  int primary, second, opacity, bump, gloss;
  float combine;
  V rows[4];

  // A3DA 没有覆盖的纹理继承自批次材质，主贴图继承自网格。
  Instance(const BatchMaterial& b, const SceneMatrix& matrix,
           const SceneSurface& s, const bgfx::TransientVertexBuffer* vertices)
      : transform(matrix),
        morph(vertices),
        primary(s.image < 0 ? b.batch.image : s.image),
        second(s.second_image < 0 ? b.m.second_image : s.second_image),
        opacity(s.opacity_image < 0 ? b.m.opacity_image : s.opacity_image),
        bump(s.normal_image < 0 ? b.m.normal_image : s.normal_image),
        gloss(s.specular_image < 0 ? b.m.specular_image : s.specular_image),
        combine(LayerBlend(b.m, b.character, second)),
        rows{{s.uv[0], s.uv[1], s.uv[2], 0},
             {s.uv[3], s.uv[4], s.uv[5], 0},
             {s.second_uv[0], s.second_uv[1], s.second_uv[2], 0},
             {s.second_uv[3], s.second_uv[4], s.second_uv[5], 0}} {}
};

struct Pipeline::Impl::DrawQueue::Pending {
  size_t material_index;
  Instance instance;
};

Pipeline::Impl::DrawQueue::DrawQueue() = default;
Pipeline::Impl::DrawQueue::~DrawQueue() = default;

const bgfx::TransientVertexBuffer* Pipeline::Impl::MorphBuffer(
    const SceneSurface& surface, const Geometry& gpu) {
  if (!surface.morph_vertices)
    return nullptr;
  const auto& vertices = *surface.morph_vertices;
  auto [it, fresh] = variants.try_emplace(&vertices);
  // 留出后处理全屏图元和 UI 需要的空间，避免单个形变网格耗尽临时顶点池。
  constexpr uint32_t reserve = 256;
  if (fresh && !vertices.empty() &&
      vertices.size() <= UINT32_MAX / sizeof(SceneVertex)) {
    const auto count = static_cast<uint32_t>(vertices.size());
    if (bgfx::getAvailTransientVertexBuffer(count + reserve, gpu.layout_) >=
        count + reserve) {
      bgfx::allocTransientVertexBuffer(&it->second, count, gpu.layout_);
      std::memcpy(it->second.data, vertices.data(),
                  count * sizeof(SceneVertex));
    }
  }
  return it->second.data ? &it->second : nullptr;
}

Pipeline::Impl::TextureId Pipeline::Impl::MaterialTexture(const Geometry& gpu,
                                                          int image,
                                                          int capture) const {
  if (capture >= 0 && capture <= 5)
    return CaptureTexture(capture);
  if (capture == SceneMaterial::kStageMonitorSlot) {
    if (!stage_monitor.width || stage_monitor.read < 0)
      return black.Get();
    const auto tex =
        target[stage_monitor.read == 0 ? kStageMonitorA : kStageMonitorB].tex;
    return bgfx::isValid(tex) ? tex : black.Get();
  }
  if (capture == SceneMaterial::kMovieFrameSlot &&
      target[kMovieScreen].draws != 0)
    return target[kMovieScreen].tex;
  if (image >= 0 && size_t(image) < gpu.images_.size() && gpu.images_[image])
    return gpu.images_[image].Get();
  return white;
}

void Pipeline::Impl::BindInstance(const BatchMaterial& b, const Instance& inst,
                                  bool shadow_pass) {
  const auto& m = b.m;
  const bool screen_ready = target[kMovieScreen].draws != 0;
  // 原始贴图的 V=0 对应画面下缘。GL 底部原点直接采样，D3D、Vulkan 等顶部原点翻一次。
  // 以 bgfx 实测 originBottomLeft 为准，兼容开启坐标归一化的 GL 后端。
  auto flipped = [&](int slot) {
    return !flip && slot >= 0 &&
           (slot != SceneMaterial::kMovieFrameSlot || screen_ready);
  };
  bgfx::setTransform(inst.transform.data());
  if (inst.morph)
    bgfx::setVertexBuffer(0, inst.morph);
  else if (bgfx::isValid(b.mesh.dynamic))
    bgfx::setVertexBuffer(0, b.mesh.dynamic);
  else
    bgfx::setVertexBuffer(0, b.mesh.vertices);
  bgfx::setIndexBuffer(b.mesh.indices);
  bgfx::setUniform(uv_rows.handle, inst.rows, 4);
  diffuse.Bind(0, MaterialTexture(b.gpu, inst.primary, m.frame_slot), b.wrap);
  // 原版 t14 在这里已供涟漪使用。所有共用 vs_actor 的通道都需显式绑定有效采样器。
  ring_map.Bind(15, ring_active ? target[kFogDensity].tex : black.Get());
  second_map.Bind(6, MaterialTexture(b.gpu, inst.second, m.second_frame_slot),
                  kAniso | WrapFlags(m.second_clamp_u, m.second_clamp_v));
  opacity_map.Bind(7,
                   MaterialTexture(b.gpu, inst.opacity, m.opacity_frame_slot),
                   kAniso | WrapFlags(m.opacity_clamp_u, m.opacity_clamp_v));
  // 每次提交只写一次 uniform。阴影通道按覆盖率裁剪，不读取透明发片的混合权重。
  if (shadow_pass) {
    mirror.Set(kZero);
    material.Set({(b.blend || b.batch.alpha_test) ? .5f : 0.f, 0, 1, 0});
  } else {
    material.Set(b.sample);
  }
  const bool use_mask =
      inst.opacity >= 0 && (!b.tights || (b.weave && !inst.morph));
  layers.Set(shadow_pass && b.tights ? kZero
                                     : V{inst.combine, float(use_mask),
                                         float(flipped(m.frame_slot)),
                                         float(flipped(m.second_frame_slot))});
  // Steam 保留顶点 HDR。调试开关允许按 C# 的 [0,2] 范围截断，以便单独对照。
  layer_opts.Set({float(flipped(m.opacity_frame_slot)), 0,
                  float(!toon && !b.actor && !opt.vertex_hdr),
                  float(b.tights)});
}

void Pipeline::Impl::BindLighting(const BatchMaterial& b, const Instance& inst,
                                  bool reflected, bool scatter) {
  const auto& m = b.m;
  const auto& l = b.character ? params.character : params.stage;
  spec_map.Bind(2, MaterialTexture(b.gpu, inst.gloss), b.wrap);
  shadow_map.Bind(
      3, shadows ? target[b.character ? kShadowV : kShadowStage].tex : white);
  bgfx::setUniform(shadow_matrix.handle, shadow_vp);
  // 舞台接收全部分区，角色仅查询自己绘入的那一组。SSS 预绘制也使用相同选择。
  const bool split = shadows && shadow_layout.split;
  const bool second = b.batch.shadow_index == 1;
  shadow_delta.Set(shadow_clip_delta);
  shadow_region.Set({float(split), float(!split || !b.character || !second),
                     float(split && (!b.character || second)),
                     float(toon && !opt.Skin(toon))});
  eye.Set(eye_position);
  passes.Set({float(shadows && (b.character || m.receive_shadow) &&
                    !b.batch.additive && m.shader != "SKY"),
              float(reflections), float(sss), float(homogeneous)});
  face.Set(
      {float(b.skin), params.face_fill[0], params.face_fill[1], skin_amount});
  // sss_skins 独立提交，不能依赖主通道稍后才写入的角色探针颜色。
  if (scatter)
    ft_probe.Set(Vec(resident->colors[0], float(opt.detail)));
  fill_dir.Set(Vec(params.fill.direction));
  fill_low.Set(Vec(params.fill.ambient));
  fill_high.Set(Vec(params.fill.diffuse));
  const auto& tc = params.fill.tone_curve;
  fill_range.Set({tc[0], tc[1] > tc[0] + .00001f ? 1.f / (tc[1] - tc[0]) : 1.f,
                  params.fill.loaded ? tc[2] : 0.f, 0});
  fill.Set(Vec(l.ambient));
  mirror.Set(reflected ? clip : kZero);
  // 舞台镜像网格已翻转，和角色共用裁剪平面，但仅角色需要顶点镜像变换。
  plane.Set(scatter ? kZero : clip);
  // 手工镜像几何体的裁剪方向与主通道一致，但不能使用主通道的顶点光照。
  const float mirror_mode = b.batch.reflection_only ? -1.f : float(reflected);
  prepass.Set(
      {float(scatter), float(opt.ibl), mirror_mode, float(inst.primary >= 0)});
  ft_ambient.Set(m.ambient);
  if (!scatter && ((!toon && reflected) || b.batch.reflection_only)) {
    mirror_diffuse.Set(params.reflect_diffuse);
    mirror_ambient.Set(params.reflect_ambient);
  }
  albedo.Set(m.diffuse);
  emission.Set(m.emission);
  light_dir.Set(
      Vec(reflected && !toon ? params.character.direction : l.direction,
          toon ? 1.f : 0.f));
  // MM 已在采样 ADP 时合成曲目倍率。FT 也上传 cb4[1].y，但普通
  // skin_default 的 cb0.z 低位为 0，不应直接缩放主光 RGB。
  key.Set(Vec(l.diffuse, toon ? params.npr[0][1] : params.character_lightness));
  flags.Set({float(b.character),
             float(b.character && (b.skin || b.eye_ball || b.fabric)),
             float(m.shader == "FLOOR"), float(m.unlit)});
  irradiance.Bind(8, environment[0], kClampUv | BGFX_SAMPLER_W_CLAMP);
  bgfx::setUniform(irradiance_matrix.handle, resident->irradiance.data(), 12);
  bgfx::setUniform(probe_rows.handle, params.probe_rotation.data(), 3);
}

void Pipeline::Impl::BindEye(const StageScene& scene, size_t batch_index) {
  const auto found = std::find_if(
      scene.eye_anchors.begin(), scene.eye_anchors.end(),
      [&](const auto& anchor) { return anchor.first == batch_index; });
  std::array<V, 3> rows{};
  if (found != scene.eye_anchors.end()) {
    const auto& matrix = found->second;
    for (int k = 0; k < 3; ++k)
      rows[k] = {matrix[k], matrix[k + 4], matrix[k + 8], matrix[k + 12]};
  }
  bgfx::setUniform(eye_local.handle, rows.data(), 3);
  // 虹膜附加倍率来自 cb4[8].y，和眼白亮度、眼球骨骼的存在性相互独立。
  eye_center.Set(
      {params.npr[7][1], 0, 0, float(found != scene.eye_anchors.end())});
}

void Pipeline::Impl::BindFog(const SceneBatch& batch, bool character) {
  const auto& m = batch.material;
  const bool fogged = opt.fog && (character || (!batch.additive && !m.no_fog));
  const auto& f = params.depth_fog;
  const auto depth = f.DepthRange();
  fog.Set({depth.start, depth.inverse_range, fogged ? f.density : 0.f, 0});
  fog_color.Set(Vec(f.color));
  const auto& alt = params.height_fog;
  // 0x460CBC 按材质 +980 的 bit27 选择舞台雾。0x4D7F07 独立选择角色雾。
  // 原版两套角色着色器的模式 1 都只使用深度。仅启用环雾时切换到模式 2。
  const bool use_height =
      fogged && (character ? ring_active : (m.blend_flags & (1u << 27)) != 0);
  const bool use_ring =
      ring_active && use_height && (character || (m.blend_flags & (1u << 29)));
  const float orientation = use_ring ? (flip ? -1.f : 1.f) : 0.f;
  const auto height = alt.HeightRange();
  height_fog.Set({height.start, height.inverse_range,
                  use_height ? alt.density : 0.f, orientation});
  haze.Set(Vec(alt.color));
}

void Pipeline::Impl::BindMaterial(const BatchMaterial& b,
                                  const Instance& inst) {
  const auto& m = b.m;
  const auto& l = b.character ? params.character : params.stage;
  const auto& key_color = resident->colors[b.character ? 0 : 1];
  normal_map.Bind(1, MaterialTexture(b.gpu, inst.bump), b.wrap);
  reflection.Bind(4, reflections ? target[kMirrorBlur].tex : white);
  scattering.Bind(5, sss ? target[kScatterBlur].tex : white);
  for (int k = 0; k < 4; ++k)
    gloss_map[k].Bind(9 + k, environment[1 + k],
                      kClampUv | BGFX_SAMPLER_W_CLAMP);
  bool cube = opt.detail && m.cube_image >= 0 &&
              size_t(m.cube_image) < b.gpu.images_.size() &&
              b.scene.images[m.cube_image].cube && b.gpu.images_[m.cube_image];
  envmap.Bind(13, cube ? b.gpu.images_[m.cube_image].Get() : environment[1],
              kClampUv | BGFX_SAMPLER_W_CLAMP);
  float water_type = 0;
  if (!b.actor && water_uv[1] > 0) {
    if (m.shader == "PUDDLE")
      water_type = 1;
    if (m.shader == "WATER01")
      water_type = 2;
  }
  if (water_type)
    ++water_draws;
  ripple.Bind(14, water_type ? waves.Get() : white);
  water_mode.Set({water_type, water_uv[1], water_uv[2], water_uv[3]});
  water_opt.Set({m.intensity, water_type == 1 ? .032f : .065f, 0, 0});
  const float reflectivity =
      !toon && m.shader == "FLOOR" && !(m.shader_flags & 32) ? 1.f
                                                             : m.specular[3];
  const float fabric = toon && m.force_item_npr ? 0.f
                       : m.shader == "CLOTH"    ? 1.f
                       : m.shader == "TIGHTS"   ? 2.f
                                                : 0.f;
  kind.Set({float(b.hair), float(b.eye_ball), fabric, reflectivity});
  ft_floor.Set({opt.detail ? m.bump_depth : 0.f,
                float(opt.detail && inst.bump >= 0), params.npr[7][0],
                std::max(16.f, m.shininess)});
  ft_probe.Set(Vec(key_color, float(opt.detail)));

  if (b.eye_ball)
    BindEye(b.scene, b.index);
  const float variant = StageVariant(m, toon);
  stage_mode.Set({variant, float(opt.detail && inst.gloss >= 0),
                  float(inst.primary >= 0), float(cube)});
  lamp_spec.Set(Vec(l.specular));
  // 原版 43239C 先取整组衣料高光颜色，再按 ADP 覆盖 W。保留原始表供检查器使用。
  auto packed_npr = params.npr;
  packed_npr[1][1] = params.ClothSpecularGain();
  bgfx::setUniform(npr.handle, packed_npr.data(), 7);
  // 第 5 号灯光的亮度映射按演出位置开关。alpha 为零时着色器保留原有颜色。
  // 亮端的 W 是颜色映射权重，暗端的 W 独立传递 CLOTH_WET，避免增设每批次的 uniform。
  auto color_and_wet = params.char_color0;
  color_and_wet[3] = std::clamp(b.batch.cloth_wet, 0.f, 1.f);
  chara_color0.Set(color_and_wet);
  chara_color1.Set(b.batch.chara_color_enabled ? params.char_color1 : kZero);
  env_key.Set(b.direct);
  env_diffuse.Set(b.env);
  env_back.Set(b.back);
  specular.Set(opt.detail ? b.spec : V{0, 0, 0, 4});
  // NPR1 的零各向异性关闭发带高光。仅 FT 头发保留默认的切线方向。
  const bool unit_bump = b.ft_body || (toon && b.character);
  detail.Set({inst.bump >= 0 && opt.detail
                  ? (unit_bump ? 1.f : std::clamp(m.bump_depth, 0.f, 2.f))
                  : 0.f,
              m.rim, m.line_light,
              float(m.anisotropy      ? m.anisotropy
                    : !toon && b.hair ? 2
                                      : 0)});
  auto ambient = params.shadow_ambient;
  if (b.character && (b.skin || b.eye_ball))
    for (auto& c : ambient)
      c = std::max(c, toon ? .54f : .63f);
  tint.Set(Vec(ambient));

  BindFog(b.batch, b.character);
  reflect_tint.Set(reflection_color);
}

void Pipeline::Impl::SubmitPrepasses(const BatchMaterial& b,
                                     const Instance& inst) {
  constexpr uint64_t pre_state =
      kColor | BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_GEQUAL;
  if (b.actor && shadows && CastsShadow(b.batch)) {
    BindInstance(b, inst, true);
    const bool second = shadow_layout.split && b.batch.shadow_index == 1;
    const int width = shadow_layout.split ? shadow_size / 2 : shadow_size;
    // 共享同一张深度贴图，平移只对本次阴影提交生效。分区边缘各保留一个空像素。
    if (shadow_layout.split) {
      auto matrix = inst.transform;
      const auto shift = shadow_layout.CasterOffset(second, shadow_size);
      matrix[12] += shift.x;
      matrix[13] += shift.y;
      matrix[14] += shift.z;
      bgfx::setTransform(matrix.data());
    }
    bgfx::setScissor((second ? width : 0) + 1, 1, width - 2, shadow_size - 2);

    Submit(kShadow, shadow,
           kColor | BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_LEQUAL | b.cull);
  }
  if (b.batch.reflection_only) {
    BindInstance(b, inst);
    BindLighting(b, inst, false);
    uint64_t state = kColor | BGFX_STATE_DEPTH_TEST_GEQUAL;
    state |= b.blend ? MaterialBlend(b.batch) : BGFX_STATE_WRITE_Z;
    // FT 代理按原有索引顺序剔除背面。只有顶点镜像会反转绕向。
    Submit(kMirror, pre, state | (toon ? 0 : b.cull));
    return;
  }
  if (b.actor && !b.blend && !b.batch.alpha_order.queue && sss) {
    BindInstance(b, inst);
    BindLighting(b, inst, false, true);
    Submit(kScatter, pre, pre_state | b.cull);
  }
  if (b.actor && !b.blend && !b.batch.alpha_order.queue && reflections &&
      params.AllowsActorReflection(opt.reflect == 1)) {
    BindInstance(b, inst);
    BindLighting(b, inst, true);
    Submit(kMirror, pre, pre_state | (b.cull ? BGFX_STATE_CULL_CCW : 0));
  }
}

void Pipeline::Impl::SubmitColor(const BatchMaterial& b, const Instance& inst,
                                 View transparent_view) {
  BindInstance(b, inst);
  BindLighting(b, inst, false);
  BindMaterial(b, inst);
  uint64_t state =
      kColor | BGFX_STATE_DEPTH_TEST_GEQUAL | BGFX_STATE_MSAA | b.cull;
  state |= b.blend ? MaterialBlend(b.batch) : BGFX_STATE_WRITE_Z;
  const bool single = b.blend || b.batch.alpha_order.queue;
  Submit(single ? transparent_view : kOpaque, single ? transparent : opaque,
         state);
}

View Pipeline::Impl::BeginFadeGroup(int group, const float* view,
                                    const float* projection) {
  // 六个演出槽的身体和道具各有一个透明度。材质子队列共用该组的一次底色复制。
  const auto copy = View(kFadeCopy + group * 2);
  const auto draw = View(copy + 1);
  if (draw > kFadeLast)
    throw std::logic_error("Too many DSC opacity groups");
  constexpr auto label = "DSC opacity background";
  if (!group) {
    Prepare(copy, label, w, h);
  } else {
    // 前一组混色完成后即可覆盖备份。后续视图只借用首张帧缓冲，不接管其句柄。
    target[copy].name = label;
    target[copy].width = w;
    target[copy].height = h;
    bgfx::setViewName(copy, label);
    bgfx::setViewFrameBuffer(copy, target[kFadeCopy].fb);
    bgfx::setViewRect(copy, 0, 0, w, h);
  }
  sigma.Set(kZero);
  Quad(copy, filter, target[kOpaque].tex, {0, 0, 3, 0});
  Prepare(draw, "DSC opacity layer", w, h);
  bgfx::setViewTransform(draw, view, projection);
  return draw;
}

void Pipeline::Impl::DrawScene(const float* view, const float* projection,
                               const StageScene* stage,
                               const Geometry* stage_gpu,
                               const StageScene* actors,
                               const Geometry* actor_gpu, bool update) {
  // 透明主通道只读深度。固定按“舞台、角色”分组会使远处的透明片浮到近景前面。
  // 保留每个材质一次的上传和预通道提交。队列只保存下标，扩容时不会留下悬空引用。
  // 同一帧的离屏取景也会再次进入这里。即使提交抛出异常，也不能把场景引用
  // 或 Morph 临时缓冲带到下次绘制。clear 保留容量，稳定帧不再反复扩容。
  struct ClearQueue {
    DrawQueue& queue;
    ~ClearQueue() {
      queue.order.clear();
      queue.pending.clear();
      queue.materials.clear();
    }
  } clear{draw_queue};
  auto& [materials, pending, order] = draw_queue;
  static const SceneSurface kFallback;
  const auto billboard_rotation = BillboardRotation(view);
  const rig::Vec camera_position{eye_position[0], eye_position[1],
                                 eye_position[2]};

  const auto collect = [&](const StageScene& scene, const Geometry& gpu,
                           bool actor, bool lights_only) {
    if (!lights_only)
      gpu.UpdateImages(scene);
    for (size_t i = 0; i < scene.batches.size(); ++i) {
      const auto& batch = scene.batches[i];
      if (actor && !(batch.is_prop ? opt.props : opt.characters))
        continue;
      if (!actor && batch.additive != lights_only)
        continue;
      if (batch.reflection_only && !reflections)
        continue;
      if (!bgfx::isValid(gpu.draws_[i].indices) || batch.transforms.empty())
        continue;
      const BatchMaterial bindings(*this, scene, gpu, i, actor,
                                   actor && update);
      const auto& mesh = bindings.mesh;
      const auto& bounds = mesh.bounds;
      const bool queue =
          (bindings.blend || batch.alpha_order.queue) && !batch.reflection_only;
      const bool measure =
          queue && BlendOrder::SortSource(actor, batch) ==
                       BlendOrder::Source::kVertices;
      auto local_box = bounds;
      if (measure && !bounds.valid)
        local_box = mesh.blend_vertices.Measure(batch.vertices, bounds);
      const size_t material_index = materials.size();
      for (size_t j = 0; j < batch.transforms.size(); ++j) {
        const auto& surface =
            j < batch.surfaces.size() ? batch.surfaces[j] : kFallback;
        // 在剔除和透明排序之前调整朝向，避免从侧面观看时错用原始窄边。
        const auto model = BillboardModel(batch, batch.transforms[j],
                                          billboard_rotation, camera_position);
        // 动态形变和镜像代理不能使用静态盒做视锥剔除。
        if (!actor && bounds.valid && !surface.morph_vertices) {
          float mvp[16];
          bx::mtxMul(mvp, model.data(), view_projection);
          if (bounds.Outside(mvp))
            continue;
        }
        const Instance inst(bindings, model, surface,
                            MorphBuffer(surface, gpu));
        SubmitPrepasses(bindings, inst);
        if (batch.reflection_only)
          continue;
        if (!queue) {
          SubmitColor(bindings, inst);
          continue;
        }
        // 只在首个可见实例入队时复制一次材质，全被剔除的批次不占队列。
        if (materials.size() == material_index)
          materials.push_back(bindings);
        const auto box = measure && inst.morph
                             ? mesh.blend_vertices.Measure(
                                   *surface.morph_vertices, local_box)
                             : local_box;
        order.push_back(BlendOrder::ForInstance(view, model, box, actor, batch,
                                                pending.size()));
        pending.push_back({material_index, inst});
      }
    }
  };
  // FT 与 MM 的加色材质在深度相同时保留各自的混合次序。
  if (stage)
    collect(*stage, *stage_gpu, false, false);
  if (stage && !toon)
    collect(*stage, *stage_gpu, false, true);
  if (actors)
    collect(*actors, *actor_gpu, true, false);
  if (stage && toon)
    collect(*stage, *stage_gpu, false, true);
  std::sort(order.begin(), order.end());
  View pass = kTransparent;
  int groups = 0;
  int layer = -1;
  int bucket = -1;
  // 4D9DA0 对同一模式、同一 8 位透明度的所有材质只做一次整组混色。
  // 模式 2 早于普通透明物体，后者可在前组的顺序视图内继续提交。
  const auto composite = [&] {
    if (bucket >= 0) {
      sigma.Set(kZero);
      Quad(pass, filter, target[kFadeCopy].tex, {0, 0, 3, 0}, bucket);
    }
  };
  for (const auto& key : order) {
    const auto& draw = pending[key.index];
    const auto& material = materials[draw.material_index];
    const auto& fade = material.batch.alpha_order;
    const int group = key.alpha_key / 3;
    if (layer != group) {
      composite();
      layer = group;
      bucket = fade.queue ? fade.bucket : -1;
      if (fade.queue)
        pass = BeginFadeGroup(groups++, view, projection);
    }
    SubmitColor(material, draw.instance, pass);
  }
  composite();
}

}  // namespace anydiva
