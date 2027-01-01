#include <algorithm>
#include <cmath>

#include <bx/math.h>

#include "pipeline/contour.h"
#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

void Pipeline::Impl::Image(View id, const char* name, View src, int width,
                           int height, float op, float dx, float dy,
                           float threshold, const RGB& radii) {
  Prepare(id, name, width, height, false, Format::RGBA16F);
  V coeff{};
  for (int i = 0; i < 3; ++i)
    coeff[i] = -0.5f / std::max(.01f, radii[i] * radii[i]);
  coeff[3] = coeff[1];
  sigma.Set(coeff);
  Quad(id, filter, target[src].tex,
       {dx / target[src].width, dy / target[src].height, op, threshold});
}

void Pipeline::Impl::Blur(View a, View b, const char* label_a,
                          const char* label_b, View src, int width, int height,
                          const RGB& radii) {
  bool bloom = a >= kGlowH && a <= kWideH;
  float pitch = bloom && toon ? .5f : 1.f;
  Image(a, label_a, src, width, height, 1, pitch, 0, bloom ? -1 : 0, radii);
  Image(b, label_b, a, width, height, 1, 0, pitch, bloom ? -1 : 0, radii);
}

void Pipeline::Impl::Table() {
  V next{std::clamp(params.gamma, .1f, 4.f), params.saturation,
         float(params.saturation_power), 1};
  if (last_curve == next)
    return;
  last_curve = next;
  auto truncated = [](float f) {
    auto half = bx::toHalf(f);
    if (std::abs(bx::fromHalf<float>(half)) > std::abs(f))
      --half;
    return half;
  };
  uint16_t data[1024]{};
  for (int i = 1; i < 512; ++i) {
    float x = i / 32.f, y = std::pow(1 - std::exp(-x), 1.5f * next[0]),
          chroma = 2 * y - 1;
    for (int j = 0; j < 4 * std::clamp(params.saturation_power, 0, 8); ++j)
      chroma *= chroma;
    data[i * 2] = truncated(y);
    data[i * 2 + 1] = truncated((1 - chroma) * y * params.saturation / x);
  }
  bgfx::updateTexture2D(lut, 0, 0, 0, 0, 512, 1,
                        bgfx::copy(data, sizeof(data)));
}

bool Pipeline::Impl::UsesContourDepth() const {
  return msaa <= 1 &&
         (bgfx::getCaps()->formats[Format::D32F] & BGFX_CAPS_FORMAT_TEXTURE_2D);
}

// 原版从场景 D32F 提取特征，再给不透明颜色叠墨。两步之间没有新几何。
// MSAA 下深度不能自动解析，退回到同片元的半精度眼深。
void Pipeline::Impl::DrawNprFrame(const float* projection) {
  const bool read_depth = UsesContourDepth();
  const auto depth = ContourDepth(projection[10], projection[14], homogeneous);
  const V params_npr{params.npr[2][0], ContourScale(focal_scale),
                     params.npr[2][2], params.npr[2][3]};
  const auto draw = [&](View id, TextureId source_color, TextureId input,
                        float op) {
    aux.Bind(1, input, kClampUv | BGFX_SAMPLER_POINT);
    const bool extract = id == kContour;
    soft.Bind(2, extract && read_depth ? target[kOpaque].depth : white,
              kClampUv | BGFX_SAMPLER_POINT);
    auto coefficients = params_npr;
    if (extract) {
      coefficients[2] = read_depth ? depth[0] : 0.f;
      coefficients[3] = depth[1];
    }
    focus.Set(coefficients);
    // 两次绘制共用一个全屏程序。提取时传镜头阈值，叠墨时传用户强度。
    const float factor = extract ? contour_threshold : opt.ink;
    Quad(id, surface, source_color,
         {1.f / w, (flip ? -1.f : 1.f) / h, op, factor});
  };
  Prepare(kContour, "NPR edges", w, h, false, Format::RGBA8);
  draw(kContour, white, target[kOpaque].aux, 0);
  Prepare(kOutline, "NPR composite", w, h);
  // 硬件只混合 RGB。场景颜色是本次写入目标，禁止同时将它绑定为采样输入。
  draw(kOutline, white, target[kContour].tex, -1.f);
}

View Pipeline::Impl::ApplySurfaceEffects() {
  View current = kOpaque;
  auto surface_pass = [&](View id, const char* name, View input,
                          TextureId normals, TextureId blurred, float op,
                          int width, int height) {
    Prepare(id, name, width, height);
    aux.Bind(1, normals, kClampUv | BGFX_SAMPLER_POINT);
    soft.Bind(2, blurred, kClampUv | BGFX_SAMPLER_POINT);
    focus.Set(opt.dof == 1 ? V{opt.focus, .6f, 1.5f, 1}
                           : V{params.dof_distance, params.dof_range,
                               std::max(params.dof_fuzz, .01f),
                               params.dof_ratio});
    Quad(id, surface, target[input].tex, {1.f / w, 1.f / h, op, opt.ink});
  };
  if (dof) {
    int hw = (w + 1) / 2, hh = (h + 1) / 2;
    surface_pass(kFocusDown, "DOF tiles", current, target[kOpaque].aux, white,
                 3, (w + 19) / 20, (h + 19) / 20);
    surface_pass(kFocusH, "DOF downsample", current, target[kOpaque].aux, white,
                 4, hw, hh);
    surface_pass(kFocusV, "DOF disk", kFocusH, target[kFocusDown].tex, white, 5,
                 hw, hh);
    surface_pass(kFocus, "DOF composite", current, target[kOpaque].aux,
                 target[kFocusV].tex, 2, w, h);
    current = kFocus;
  }
  if (sun_center[2] > 0) {
    LensPass(current);
    current = kLens;
  }
  return current;
}

void Pipeline::Impl::ReduceBrightness(View current, int bw, int bh) {
  constexpr View views[] = {kHalf, kQuarter, kEighth};
  constexpr const char* names[] = {"Reduce 1/2", "Reduce 1/4", "Reduce 1/8",
                                   "Reduce 1/16"};
  const auto plan = PlanBrightness(w, h, toon);
  for (int i = 0; i < plan.count; ++i) {
    const auto& level = plan.levels[i];
    Image(views[i], names[i + int(toon)], current, level.width, level.height, 0,
          level.pitch, level.pitch);
    current = views[i];
  }
  Image(kBright, "Bright pass", current, bw, bh, 0, plan.pitch, plan.pitch,
        1.1f);
  const float step = .75f * plan.pitch;
  Image(kSmall, "Reduce bright", kBright, bw / 2, bh / 2, 0, step, step);
  Image(kMedium, "Reduce medium", kSmall, bw / 4, bh / 4, 0, step, step);
  // MM 的测光输入已经是 kMedium。只有 FT 或辉光还需要下一层。
  if (!toon || bloom_active)
    Image(kWide, "Reduce wide", kMedium, bw / 8, bh / 8, 0, step, step);
}

void Pipeline::Impl::PrepareBrightness(View current, int bw, int bh, double time) {
  const ExposureView camera{camera_cue,
                            {eye_position[0], eye_position[1], eye_position[2]},
                            interest,
                            params.stage_row};
  // 两段序号都必须能用半精度精确表示。超长无切镜流达到上限时重建历史。
  if (photo_slot < 0 && meter_times &&
      meter_times->size() >= kStampBase * kStampBase)
    exposure_history.valid = false;
  // 遮挡查询独立轮转。先排定本拍是否写曝光历史，再按两个读端的需求生成缩图。
  const auto visibility = measure ? AdvanceFaceProbes(time) : white;
  const auto action = measure ? exposure_history.Schedule(
                                    time, camera, opt.meter_hz, params.meter_event)
                              : ExposureHistory::Action::kHold;
  if (bloom_active || action != ExposureHistory::Action::kHold)
    ReduceBrightness(current, bw, bh);
  if (!measure)
    return;
  if (action != ExposureHistory::Action::kHold) {
    // 49D24F 清除硬切当帧的脸点，随后以全局测光重填历史行。
    // 49D750 单独触发的 ADP 整行重测保留脸点。两者都继续轮转异步查询。
    if (exposure_history.cut_seed)
      head_data = {};
    Prepare(kMeterDown, "Luminance samples", 8, 8);
    Quad(kMeterDown, minify, target[toon ? kMedium : kWide].tex,
         {1.f / 32, 1.f / 18, 0, 0});
    Prepare(kMeasure, "Luminance measurement", 1, 1);
    bgfx::setUniform(head_spots.handle, head_data.data(), 4);
    pitch.Set({float(out_h) / out_w, -eye_position[3], 0, 0});
    // 七点中越界的部分按黑色计算，避免重复计入画面边缘的亮光。
    aux.Bind(1, target[kMedium].tex, kBlackBorder);
    face_visibility.Bind(2, white);
    Quad(kMeasure, expose, target[kMeterDown].tex, {0, 0, 0, 0});
    const auto previous = history;
    history = previous == kHistoryA ? kHistoryB : kHistoryA;
    // 原版以一行保存 32 个槽。第二行镜像相同数据，使两种纹理原点下的
    // 色调映射和异步回读都能读取第一行，暂停时不交换历史读写面。
    Prepare(history, "Exposure history", ExposureHistory::kWidth, 2);
    const bool seed = action == ExposureHistory::Action::kSeed;
    const bool restart = exposure_history.restart_seed;
    aux.Bind(1, restart ? white : target[previous].tex,
             kClampUv | BGFX_SAMPLER_POINT);
    face_visibility.Bind(2, visibility, kClampUv | BGFX_SAMPLER_POINT);
    // CPU 提供候选时刻。只有 GPU 知道哪些样本通过遮挡测试，故随历史
    // 存两个半精度可精确表示的 11 位整数，回读时再恢复原始双精度时间。
    size_t stamp = 0;
    if (photo_slot < 0) {
      if (seed || !meter_times)
        meter_times = std::make_shared<std::vector<double>>();
      stamp = meter_times->size();
      meter_times->push_back(time);
    }
    Quad(history, expose, target[kMeasure].tex,
         {float(stamp % kStampBase), float(stamp / kStampBase), 1,
          restart ? -2.f
          : seed  ? -1.f
                  : 0.f});
  } else if (averaged_history == history) {
    // 暂停或限频时历史纹理未变。保留预览和读回，当前帧无需提交均值绘制。
    target[kMeter].name = "Exposure average";
    return;
  }
  AverageExposure();
}

void Pipeline::Impl::AverageExposure() {
  const bool r32 = bgfx::getCaps()->formats[Format::R32F] &
                   BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER;
  Prepare(kMeter, "Exposure average", 2, 2, false,
          r32 ? Format::R32F : Format::RGBA16F);
  aux.Bind(1, white);
  face_visibility.Bind(2, white);
  Quad(kMeter, expose, target[history].tex, {0, 0, 2, 0});
  averaged_history = history;
}

void Pipeline::Impl::BuildBloom(int bw, int bh) {
  RGB widths = params.bloom_sigma;
  for (float& v : widths)
    v = std::clamp(.8f * v, .3f, 5.f);
  // pp_gauss_cone 的常量为 1/256、1/144。四次双线性采样使用半步，
  // 在 MM 的 128×72 和 FT 的 256×144 上分别覆盖四分之一和半个纹素。
  Image(kCone, "Bloom cone", kBright, bw, bh, 0, bw / 512.f, bh / 288.f);
  Blur(kGlowH, kGlowV, "Bloom H", "Bloom V", kSmall, bw / 2, bh / 2, widths);
  Blur(kMidH, kMidV, "Bloom medium H", "Bloom medium V", kMedium, bw / 4,
       bh / 4, widths);
  Blur(kWideH, kWideV, "Bloom wide H", "Bloom wide V", kWide, bw / 8, bh / 8,
       widths);

  // 原版先合成低分辨率 RGBA16F，再在色调映射阶段一次放大。
  Prepare(kBloomComposite, "Bloom composite", bw, bh);
  glow.Bind(1, target[kGlowV].tex, kBlackBorder);
  medium.Bind(2, target[kMidV].tex, kBlackBorder);
  wide.Bind(3, target[kWideV].tex, kBlackBorder);
  auto strength = Vec(params.bloom_intensity);
  for (auto& f : strength)
    f = std::clamp(f, 0.f, 4.f) * opt.glow;
  bloom.Set(strength);
  Quad(kBloomComposite, bloom_composite, target[kCone].tex,
       {.25f / 256, .25f / 144, 0, 0});
}

void Pipeline::Impl::ToneMap(View current) {
  Table();
  Prepare(kTone, "Tone mapping", w, h, false, Format::RGBA8);
  BindVideo(video);
  // 太阳和鬼影已经参与 HDR 测光。光晕与射线在色调映射时合成，关闭时禁止复用旧舞台纹理。
  const bool has_sun = sun_center[2] > 0.f;
  halo_map.Bind(10, has_sun ? lens_maps[1] : black.Get(), kBlackBorder);
  streak_map.Bind(11, has_sun ? lens_maps[2] : black.Get(), kBlackBorder);
  sun_mask.Bind(12, has_sun ? target[kVisibility].tex : black.Get());
  center.Set(sun_center);
  extent.Set(has_sun ? sun_radius : kZero);
  flares.Set(has_sun ? flare : kZero);
  // 原版 0x4A45BB 的查表坐标和亮度系数分开传入。params.exposure 已包含一次 PSE。
  // 原版 composite_back 的 t6 是场景色调映射前的精灵目标。
  // 视频路径保留 I420，普通三维场的装饰 AET 不替换天空颜色。
  const bool sprite = !video && params.script.stage_hidden &&
                      params.script.field > 0 &&
                      bgfx::isValid(sprite_background);
  backdrop.Bind(6, sprite ? sprite_background : black.Get());
  tone_options.Set({float(video || sprite),
                    float(flip && !(sprite && sprite_framebuffer)),
                    params.pse_exposure_scale / 16.f, float(sprite)});
  glow.Bind(1, bloom_active ? target[kBloomComposite].tex : black.Get(),
            kBlackBorder);
  meter.Bind(2, measure ? target[kMeter].tex : white,
             kClampUv | BGFX_SAMPLER_POINT);
  lookup.Bind(3, lut);
  curve.Set({params.exposure * opt.brightness,
             float(measure && params.auto_exposure), float(params.tone_map),
             last_curve[0]});
  gain.Set(Vec(params.tone_scale, params.saturation));
  bias.Set(Vec(params.tone_offset, float(params.fade_mode)));
  fade.Set(params.fade_color);
  Quad(kTone, tone, target[current].tex, kZero);
}

void Pipeline::Impl::Present(double time, const StageScene* stage) {
  View current = kTone;
  if (opt.aa != 2) {
    auto smooth = [&](View id, const char* name, View src, TextureId weights,
                      float op) {
      Prepare(id, name, w, h, false, Format::RGBA8);
      // MLAA 的相邻边权不能混合。FXAA 只从主颜色读取。
      aux.Bind(1, weights, kClampUv | BGFX_SAMPLER_POINT);
      // MLAA 把共享边的权重存到有方向的相邻像素。将 +Y 统一为屏幕向下，FXAA 沿用纹理坐标。
      const float pixel_y = (flip && op < 2.5f ? -1.f : 1.f) / h;
      Quad(id, aa, target[src].tex, {1.f / w, pixel_y, op, 0});
    };
    if (opt.aa == 1)
      smooth(kResolve, "FXAA", kTone, white, 3);
    else {
      smooth(kEdges, "MLAA edges", kTone, white, 0);
      smooth(kWeights, "MLAA weights", kEdges, white, 1);
      smooth(kResolve, "MLAA resolve", kTone, target[kWeights].tex, 2);
    }
    current = kResolve;
  }
  // 4B809A 缺省选 POST_PP，4A76B1 在抗锯齿之后、字幕之前读取最终颜色。
  // 跳转回放只写指定目标，不得消费主视口的自动取景和单次请求。
  if (photo_slot >= 0 && photo_slot <= 5) {
    TakeSnapshot(current, photo_slot, stage);
    return;
  }
  if (photo_slot < 0) {
    if (monitor_active && monitor_time != time) {
      monitor = monitor == 5 ? 6 : 5;
      TakeSnapshot(current, monitor, stage);
      monitor_time = time;
    }
    // 4A7660 组 0 连续更新，组 1…5 同拍共用一个后处理结果。
    for (int slot = 0; slot < 5; ++slot)
      if (queued_photos & (1u << slot))
        TakeSnapshot(current, slot, stage);
    queued_photos = 0;
  }
  // GPU 35534 的 EID 2459 从 MLAA 结果写入 256×256 舞台纹理，随后才绘制字幕。
  WriteStageMonitor(current);
  if (photo_slot == SceneMaterial::kStageMonitorSlot)
    return;
  // 仅在实际场景大于输出视口时使用超采样滤波。
  if (scale > 0 && (w > out_w || h > out_h)) {
    Prepare(kDownsample, "SSAA resolve", out_w, out_h, false, Format::RGBA8);
    Quad(kDownsample, resolve, target[current].tex,
         {float(w), float(h), float(out_w), float(out_h)});
    current = kDownsample;
  }
  final_view = current;
  Prepare(kPresent, "Scene to backbuffer", out_w, out_h);
  sigma.Set(kZero);
  Quad(kPresent, filter, target[current].tex, {0, 0, 3, 0});
}

void Pipeline::Impl::Finish(double time, const StageScene* stage) {
  const View current = ApplySurfaceEffects();
  const int width = toon ? 128 : 256;
  const int height = width * 9 / 16;
  bloom_active =
      NeedsBloom(opt.bloom, inspecting, opt.glow, params.bloom_intensity);
  if (measure || bloom_active)
    PrepareBrightness(current, width, height, time);
  exposure_history.valid = measure;
  if (bloom_active)
    BuildBloom(width, height);
  ToneMap(current);
  Present(time, stage);
}

}  // namespace anydiva
