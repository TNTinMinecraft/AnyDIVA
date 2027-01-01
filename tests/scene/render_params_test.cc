#include "scene/render_params.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

bool Near(float a, float b) {
  return std::abs(a - b) < .0005f;
}

// 同一组参数分别装入纯记录文件和带属性区的文件。截断、越界及伪造条目均应回退。
void ExtendedParameters() {
  namespace fs = std::filesystem;
  const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
  Rom rom;
  rom.root = fs::temp_directory_path() / ("anydiva-adp-" + std::to_string(id));
  Require(fs::create_directory(rom.root), "Temporary ADP directory");
  fs::create_directory(rom.root / "add_param");
  Song song;
  song.id = 11;
  ChartTimeline tl;
  auto write = [&](std::string prefix, std::uint64_t offset) {
    std::ofstream out(rom.root / "add_param/pv_011.adp", std::ios::binary);
    const std::uint64_t header[] = {2, 64, offset};
    const std::uint32_t lines[] = {
        0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1, std::bit_cast<unsigned>(.37f),
        0};
    out.write(reinterpret_cast<const char*>(header), sizeof header);
    out.write(prefix.data(), prefix.size());
    out.write(reinterpret_cast<const char*>(lines), sizeof lines);
    out.close();
    RenderParamTrack params(rom, song, tl);
    return Near(params.Sample("", 0, true).exposure, .37f) &&
           !Near(params.Sample("", 0, false).exposure, .37f);
  };
  const bool ok = write("", 24) && write(R"({"data":null})", 37) &&
                  !write("xx", 26) && !write("{}", 25) &&
                  !write("", std::numeric_limits<std::uint64_t>::max());
  fs::remove(rom.root / "add_param/pv_011.adp");
  fs::remove(rom.root / "add_param");
  fs::remove(rom.root);
  Require(ok, "Extended ADP block offset or validation");
}

// 只依赖内存中的合成脚本，检查未挂载 ROM 时的默认值、数值边界和 PSE。
void Controls() {
  // 先反向映射红通道，再给出零宽区间验证重置。
  const std::int32_t words[]{
      0x16030121, 1,      0,    25,   1,    100000, 53,     1000, 0,   0,
      0,          500,    1000, 54,   750,  86,     1200,   88,   0,   3000,
      4000,       0,      99,   1,    0,    1,      106,    700,  800, 1,
      200000,     53,     0,    0,    0,    0,      1000,   1000, 99,  0,
      -1,         -1,     106,  -1,   -1,   1,      300000, 106,  0,   1000,
      1,          400000, 106,  2000, 1500, 1, 500000, 106, -1, 500, 54, 4500,
      1,          600000, 106,  500,  -1,   0};
  auto bytes =
      std::span(reinterpret_cast<const std::uint8_t*>(words), sizeof words);
  auto tl = ChartTimeline::Project(DscScript::Decode(bytes));
  Rom rom;
  rom.root = "__absent_render_fixture__";
  RenderParamTrack track(rom, Song{}, tl);
  auto p = track.Sample("", 1.5);
  Require(p.DrawContour(false) && !p.additional_light &&
              !track.Sample("", 2).DrawContour(false) &&
              !track.Sample("", 0).DrawContour(false),
          "DSC TOON boundaries and rewind");
  Require(Near(p.saturation, .75f) && Near(p.tone_scale[0], -1) &&
              Near(p.tone_offset[0], 1) && Near(p.tone_scale[1], 2),
          "DSC tone transform");
  Require(p.shadow_range && Near(*p.shadow_range, 1.2f) &&
              Near(p.shadow_direction[1], .6f) &&
              Near(p.shadow_direction[2], .8f),
          "DSC shadow direction or range");
  Require(track.Sample("", 2).tone_scale == RenderParams::RGB{1, 1, 1},
          "tone reset");
  Require(Near(p.exposure, 1.4f) && Near(p.pse_exposure_scale, .7f) &&
              Near(p.gamma, .8f) && p.auto_exposure &&
              Near(track.Sample("", 1.5, true).exposure, 1.4f),
          "DSC PSE exposure and gamma");
  Require(Near(track.Sample("", 3).exposure, .2f) &&
              Near(track.Sample("", 4).exposure, 2.f) &&
              Near(track.Sample("", 4).gamma, 1.f) &&
              Near(track.Sample("", 5).exposure, .2f) &&
              Near(track.Sample("", 5).gamma, .5f) &&
              Near(track.Sample("", 5).saturation, 4.5f) &&
              Near(track.Sample("", 6).exposure, 1.f) &&
              Near(track.Sample("", 6).gamma, .1f) &&
              track.Sample("", 2).pse_exposure_scale == 1.f &&
              track.Sample("", 2).gamma == 1.f,
          "DSC PSE clamp, reset or rewind");
  auto initial = track.Sample("", 0);
  Require(initial.exposure == 2 && initial.auto_exposure &&
              initial.saturation == 1 && !initial.reflection &&
              !initial.shadow_range && initial.dof_ratio == 0,
          "rewind or defaults");
  Require(track.Sample("", std::numeric_limits<double>::quiet_NaN()).gamma == 1,
          "invalid sample time");
}

// 93/94 的起点是已完成预设，95 的起点是最后写入的四个数值。合成带重复 ID
// 的小表，以不同步长交叉检查三条控制器、直接定位和同拍二次取景。
void PresetTransitions() {
  namespace fs = std::filesystem;
  const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
  Rom rom;
  rom.root = fs::temp_directory_path() / ("anydiva-post-" + std::to_string(id));
  Song song;
  song.id = 11;
  const auto dir = rom.root / "pv_param/pv011";
  Require(fs::create_directories(dir), "Temporary preset directory");
  std::ofstream(dir / "bloom.txt") << "0,1,2,3,0,0,0,2\n"
                                     "1,3,4,5,.1,.2,.3,3\n"
                                     "1,7,7,7,0,0,0,7\n"
                                     "2,5,6,7,0,0,0,4\n"
                                     "100,2,2,2,0,0,0,4\n"
                                     "68,1,1,1,0,0,0,3\n";
  std::ofstream(dir / "cc.txt") << "0,1,.5,1,.5,1,1,1,1\n"
                                  "1,1,1.5,1,1.5,2,0,1,1\n"
                                  "1,1,7,1,7,1,1,1,1\n"
                                  "2,1,2.5,1,2.5,1,1,1,1\n";
  std::ofstream(dir / "dof.txt") << "0,2,1,1,1\n"
                                   "1,8,1,1,1\n"
                                   "1,98,1,1,1\n"
                                   "2,14,1,-1,1\n";
  auto script = [](const auto& words) {
    return DscScript::Decode(
        {reinterpret_cast<const std::uint8_t*>(words), sizeof words});
  };
  const std::int32_t words[]{
      0x16030121, 1, 0, 25, 93, 0, 0, 94, 1, 0, 0, 95, 1, 0, 0,
      1, 100000, 93, 1, 60, 94, 1, 1, 60, 95, 1, 1, 60,
      1, 125000, 94, 0, 0, 0, 54, 250, 53, 0, 0, 0, 500, 500, 500,
      95, 0, -1, -1,
      1, 150000, 93, 2, 30, 94, 1, 2, 30, 95, 1, 2, 30,
      1, 225000, 54, 250,
      1, 300000, 93, 1, -1, 94, 1, 1, -1, 95, 1, 1, -1,
      1, 400000, 93, 2, 10, 94, 1, 2, 10, 95, 1, 2, 10,
      1, 500000, 93, 0, 0, 93, 1, 10, 94, 1, 0, 0, 94, 1, 1, 10,
      95, 1, 0, 0, 95, 1, 1, 10, 0};
  const auto tl = ChartTimeline::Project(script(words));
  RenderParamTrack track(rom, song, tl);

  // EdenF2ndPack 的 PV721 四条普通分支和 PV764 两条公共指令。保留
  // 时间与长度，改用有色差的表值，确保中间帧能区分跳过、瞬时切换和过渡。
  const std::int32_t mod[]{
      0x16030121, 1, 0, 25, 93, 0, 0, 65, 1,
      1, 5958333, 93, 1, 10, 1, 12660000, 93, 1, 60,
      1, 14593333, 93, 0, 30, 1, 18445000, 93, 1, 12, 65, 0, 0};
  const std::int32_t pair[]{
      0x16030121, 1, 0, 25, 93, 68, 0, 1, 14850000, 93, 100, 10,
      1, 14896666, 93, 68, 15, 0};
  const auto normal = ChartTimeline::Project(script(mod), 1);
  const auto success = ChartTimeline::Project(script(mod), 2);
  const auto common = ChartTimeline::Project(script(pair), 2);
  RenderParamTrack a(rom, song, normal), b(rom, song, success),
      c(rom, song, common);
  for (const auto& file : {"bloom.txt", "cc.txt", "dof.txt"})
    fs::remove(dir / file);
  fs::remove(dir);
  fs::remove(dir.parent_path());
  fs::remove(rom.root);
  Require(Near(a.Sample("", 59.58333 + 5. / 60.).bloom_intensity[0], 2) &&
              a.Sample("", 126.6).bloom_preset.value().transition == 60 &&
              Near(a.Sample("", 145.93333 + .25).bloom_intensity[0], 2) &&
              Near(a.Sample("", 184.55).bloom_intensity[0], 2) &&
              b.Sample("", 184.55).bloom_preset.value().transition == 0 &&
              Near(c.Sample("", 148.5 + 5. / 60.).bloom_intensity[0], 1.5f) &&
              Near(c.Sample("", 148.96666 + .125).bloom_intensity[0], 1.5f),
          "93 PV721 branch or PV764 consecutive preset timing");
  const auto quarter = track.Sample("", 1.25);
  Require(Near(quarter.bloom_intensity[2], 3.5f) &&
              Near(quarter.saturation, .75f) && Near(quarter.exposure, 1.5f) &&
              Near(quarter.tone_scale[0], std::pow(.95f, -1.125f)) &&
              Near(quarter.tone_scale[1], 1 / (1 - std::pow(.075f, .875f))) &&
              Near(quarter.dof_distance, 3.5f) && quarter.dof_ratio == 0,
          "93/94 lookup, nonlinear tone blend or 95 disabled progression");
  const auto interrupt = track.Sample("", 1.5);
  Require(Near(interrupt.bloom_intensity[0], 1) &&
              Near(interrupt.saturation, .5f) &&
              Near(interrupt.dof_distance, 5) &&
              Near(track.Sample("", 2.25).saturation, .25f),
          "93/94 interrupted preset cache or independent 54 write");
  PostProcessClock clock;
  auto take = [&](double t, float step = 1.f) {
    track.AdvancePost(clock, t, step);
    return track.Sample("", t, false, false, false, &clock);
  };
  take(0.);
  take(1.002, 30);
  const auto half = take(1.35, 25);
  Require(Near(half.bloom_intensity[0], 2) && Near(half.saturation, 1) &&
              Near(half.dof_distance, 5) && !half.dof_ratio &&
              take(1.35).bloom_intensity == half.bloom_intensity,
          "post process step, disabled DOF or duplicate dispatch");
  const auto start = take(1.5, 20);
  const auto last = take(1.56, 20);
  Require(Near(start.bloom_intensity[0], 1) && Near(start.saturation, .5f) &&
              Near(start.dof_distance, 5) && start.dof_ratio > 0 &&
              Near(last.bloom_intensity[0], 1 + 8.f / 3) &&
              Near(take(1.9).saturation, .5f + 4.f / 3),
          "post process interruption or extra terminal write");
  const auto negative = take(3.);
  const auto next = take(4., 10);
  Require(Near(negative.bloom_intensity[0], 5) &&
              Near(negative.saturation, 2.5f) &&
              Near(next.bloom_intensity[0], 3) && Near(next.saturation, 1.5f) &&
              Near(next.dof_distance, last.dof_distance),
          "negative duration must cache a target only for 93 and 94");
  Require(Near(take(4.2).bloom_intensity[0], 5), "93 inclusive endpoint");
  for (const auto& p : {take(5.), track.Sample("", 5.)})
    Require(Near(p.bloom_intensity[0], 5) && Near(p.saturation, 2.5f) &&
                Near(p.dof_distance, 14) && Near(p.dof_fuzz, -1),
            "unsubmitted same-tick targets must not seed a transition");
  Require(take(1.25).bloom_intensity == quarter.bloom_intensity,
          "93 rewind must restore the nominal preset cache");
  // 换到只有 93 的轨道，旧的颜色和景深游标都已越界。仍应依实播步长取样。
  c.AdvancePost(clock, 148.5, 5);
  c.AdvancePost(clock, 148.51);
  const auto bloom = c.Sample("", 148.51, false, false, false, &clock);
  Require(Near(bloom.bloom_intensity[0], 1.5f) && !bloom.color_preset &&
              !bloom.dof_ratio,
          "93 independent playback, stale track cursor or incorrect step");
}

// 深度与高度使用不同的方向约定。额外验证极大坐标下 0.01 的浮点舍入。
void FogRanges() {
  using Fog = RenderParams::Fog;
  Require(Fog{}.DepthRange().inverse_range == 0 &&
              Fog{}.HeightRange().inverse_range == 0,
          "disabled fog range");
  const auto forward = Fog{1, 3, 5}.DepthRange();
  Require(forward.start == 3 && Near(forward.inverse_range, .5f),
          "forward depth fog range");
  const auto height = Fog{1, 5, 3}.HeightRange();
  Require(height.start == 5 && Near(height.inverse_range, -.5f),
          "reverse height fog range");
  const auto equal = Fog{1, 3, 3}.DepthRange();
  Require(Near(equal.start, 2.99f) && Near(equal.inverse_range, 100.f),
          "active depth fog with coincident endpoints");
  const auto large = Fog{1, 2.e8f, 1.e8f}.DepthRange();
  Require(large.start == 1.e8f && large.inverse_range == 0.f,
          "rounded depth fog range must not divide by zero");
}

// 同舞台 C043 和 C044 的原始雾方向不同。按顶点着色器的线性项
// 检查近端、过渡带、远端，并倒跳回上一场，排除跨场次污染。
void FieldFog(const RenderParamTrack& track) {
  constexpr auto kStage = "STGPV272S05_CLONE1";
  for (bool toon : {false, true}) {
    const auto next = track.Sample(kStage, 77.6, toon).depth_fog;
    const auto forward = next.DepthRange();
    Require(Near(forward.start, 2.9f) && Near(next.end, 8.1f) &&
                Near(forward.inverse_range, 1.f / 5.2f) &&
                Near(next.density, .98f),
            "PV272 C044 forward depth fog");
    const auto f = track.Sample(kStage, 4617. / 60., toon).depth_fog;
    const auto depth = f.DepthRange();
    Require(Near(f.start, 3.9f) && Near(f.end, 2.1f) && Near(f.density, .98f) &&
                Near(f.color[2], .2f) && Near(depth.start, 2.09f),
            "PV272 C043 authored fog and shader start");
    auto amount = [&](float z) {
      return std::clamp((z - depth.start) * depth.inverse_range, 0.f, 1.f) *
             f.density;
    };
    Require(Near(amount(.814f), 0.f) && Near(amount(2.095f), .49f) &&
                Near(amount(3.f), .98f),
            "PV272 C043 near, transition and far fog");
  }
}

// 用同一条线性过渡切换三种混合方式，验证模式独立、阈值与浮点预乘。
void FadeControls() {
  const std::int32_t words[]{
      0x16030121, 1,    0,      25,  55,  -1,  1,      100000, 52,     2000,
      0,          1000, 533,    772, 160, 1,   200000, 55,     1,      55,
      3,          1,    250000, 55,  2,   54,  700,    1,      300000, 52,
      0,          0,    9,      600, 500, 400, 1,      400000, 55,     0,
      52,         0,    0,      500, 600, 500, 400,    0};
  auto bytes =
      std::span(reinterpret_cast<const std::uint8_t*>(words), sizeof words);
  auto tl = ChartTimeline::Project(DscScript::Decode(bytes));
  for (std::size_t i = 0; i < tl.script.commands.size(); ++i) {
    const auto& c = tl.script.commands[i];
    if (c.op != 55)
      continue;
    auto mode = tl.script.Args(c)[0];
    Require(tl.routed[i] == (mode >= 0 && mode <= 2),
            "FADE_MODE invalid dispatch");
  }
  Rom rom;
  rom.root = "__absent_render_fixture__";
  RenderParamTrack track(rom, Song{}, tl);
  auto add = track.Sample("", 2.5);
  Require(add.fade_mode == 2 && Near(add.fade_color[0], .39975f) &&
              Near(add.fade_color[1], .579f) && Near(add.fade_color[2], .12f) &&
              Near(add.fade_color[3], .75f) && Near(add.saturation, .7f),
          "FADE_MODE add with uninterrupted interpolation");
  auto mul = track.Sample("", 2, true);
  Require(mul.fade_mode == 1 && Near(mul.fade_color[0], .2665f) &&
              Near(mul.fade_color[3], .5f),
          "FADE_MODE multiply or invalid mode reset");
  auto mix = track.Sample("", 1.5);
  Require(mix.fade_mode == 0 && Near(mix.fade_color[0], .533f) &&
              Near(mix.fade_color[3], .25f) && !tl.VisualAt(.9).fade,
          "SCENE_FADE rewind or premature pre-multiplication");
  Require(track.Sample("", 3).fade_color[3] == 0 &&
              Near(track.Sample("", 4).fade_color[0], .6f) &&
              track.Sample("", 4).fade_mode == 0 &&
              track.Sample("", 2.5).fade_color == add.fade_color,
          "FADE_MODE threshold or reset");
}

// 两种指令的书写顺序在真实谱面中均有出现，另检查独立终场幕的颜色和计时。
void FadeTracks(int pv, const ChartTimeline& tl,
                const RenderParamTrack& track) {
  switch (pv) {
    case 81: {
      auto p = track.Sample("", 135);
      Require(p.fade_mode == 2 && Near(p.fade_color[0], .361f) &&
                  Near(p.fade_color[1], .1558f) &&
                  Near(p.fade_color[3], .38f) &&
                  track.Sample("", 175).fade_mode == 0,
              "PV081 orange addition");
      break;
    }
    case 426: {
      auto p = track.Sample("", 6);
      Require(p.fade_mode == 1 && Near(p.fade_color[0], .9f) &&
                  p.fade_color[1] == 0 && p.fade_color[2] == 0 &&
                  track.Sample("", 9.55).fade_color[3] == 0,
              "PV426 red multiplier");
      break;
    }
    case 437: {
      auto p = track.Sample("", 12);
      Require(p.fade_mode == 2 && Near(p.fade_color[0], .06f) &&
                  Near(p.fade_color[1], .3f) && Near(p.fade_color[2], .12f) &&
                  track.Sample("", 25.7).fade_mode == 1 &&
                  track.Sample("", 12.3).fade_mode == 0,
              "PV437 FADE_MODE before SCENE_FADE");
      break;
    }
    case 621:
      Require(tl.EndFadeAt(185.5) == 0xff000000u && tl.EndFadeAt(184.75) == 0 &&
                  tl.EndFadeAt(185) == 0x55000000u,
              "PV621 black curtain over 45 frames");
      break;
    case 739:
      Require(
          tl.EndFadeAt(206.06666) == 0x80ffffffu && tl.EndFadeAt(205.55) == 0,
          "PV739 white curtain over movie");
      break;
  }
}

// 使用原始表的帧号验证分支、切镜和倒退跳转，区分 ADP 零倍率与 PSE 下限。
void ExposureControls(const Rom& rom, const Song& song, const ChartTimeline& tl,
                      const RenderParamTrack& track) {
  auto mm = [&](int frame) {
    return track.Sample("", frame / 60. - tl.music_start, true);
  };
  switch (song.id) {
    case 11: {
      auto manual = mm(3140);
      Require(!manual.auto_exposure && Near(manual.exposure, 1.3f) &&
                  mm(3640).auto_exposure && mm(3139).auto_exposure &&
                  track.Sample("", 52.34, false).auto_exposure,
              "PV011 manual ADP exposure override or restoration");
      break;
    }
    case 16:
      Require(Near(mm(0).exposure, 1.62f) && Near(mm(432).exposure, 1.26f) &&
                  Near(mm(666).exposure, 1.8f) && Near(mm(432).gamma, .77f) &&
                  Near(track.Sample("", 7.2, false).exposure, 1.8f),
              "PV016 PSE and MM exposure multipliers");
      break;
    case 30: {
      // 分支 1 在零时刻取得槽 46 的控制权，后续公共渐变仅作用于分支 2。
      auto alternate = tl;
      alternate.branch = 2;
      RenderParamTrack success(rom, song, alternate);
      Require(Near(mm(3141).exposure, 2.f) &&
                  success.Sample("", 52.35, true).exposure == 0.f &&
                  success.Sample("", 52.37, true).exposure > 0.f,
              "PV030 branch-specific ADP slot");
      break;
    }
    case 91:
      Require(Near(track.Sample("", 149, false).exposure, 1.4f) &&
                  Near(track.Sample("", 149, true).exposure, .98f) &&
                  Near(track.Sample("", 151.5).exposure, 1.6f) &&
                  Near(track.Sample("", 153).exposure, 1.8f) &&
                  Near(track.Sample("", 154).exposure, 2.f),
              "PV091 DSC exposure steps");
      break;
    case 413: {
      // 第 858 帧的槽 84 载荷为 0x3F866601，只有低字节有意义。
      const auto prior = mm(857).meter_event;
      const auto event = mm(858).meter_event;
      Require(prior && event > prior && mm(868).meter_event == event &&
                  mm(857).meter_event == prior &&
                  track.Sample("", 14.304833 - tl.music_start, true, true)
                          .meter_event == event &&
                  !track.Sample("", 14.304833 - tl.music_start).meter_event,
              "PV413 ADP exposure request, rewind or style routing");
      break;
    }
    case 723:
      Require(Near(mm(3541).exposure, .0666f) && mm(3542).exposure == 0.f &&
                  Near(mm(3543).exposure, .085f) && mm(3542).exposure == 0.f &&
                  Near(track.Sample("", 3542 / 60., false).exposure, 2.f),
              "PV723 single-frame ADP blackout");
      break;
    case 734:
      Require(Near(mm(1990).exposure, .8f) && mm(2011).exposure == 0.f &&
                  mm(2030).exposure == 0.f && mm(2030).auto_exposure &&
                  Near(mm(2031).exposure, .23f) &&
                  Near(mm(2034).exposure, .92f) && mm(3694).exposure == 0.f &&
                  Near(mm(3695).exposure, 1.f / 15) && !mm(2011).auto_exposure,
              "PV734 ADP blackout across a camera change and rewind");
      break;
  }
}

// 将 PV710 的原始预设表与舞台动画分开测试，验证 53、54 与 94 的同帧写入顺序。
void PostProcessPresets(const Rom& rom, const RenderParamTrack& live) {
  auto intro = live.Sample("", 29);
  Require(intro.bloom_preset && intro.color_preset &&
              Near(intro.bloom_preset->range, 2) &&
              Near(intro.color_preset->exposure, .95f) &&
              Near(intro.saturation, .5f) &&
              Near(intro.tone_scale[0], 1.056147f) &&
              Near(intro.tone_scale[1], 1.144043f) &&
              Near(intro.tone_offset[2], -.144043f),
          "PV710 DSC color and bloom presets");
  Require(Near(live.Sample("", 10).exposure, 2.3f) &&
              Near(live.Sample("", 32.4).exposure, 2.4f) &&
              Near(live.Sample("", 32.4).bloom_intensity[0], .6f),
          "PV710 A3DA post-process override");
  Require(Near(live.Sample("", 41.5).saturation, .75f) &&
              Near(live.Sample("", 54).saturation, .5f) &&
              Near(live.Sample("", 28.99).saturation, 1.f),
          "PV710 saturation override and rewind");
  auto warm = live.Sample("", 83.5, true);
  Require(Near(warm.tone_scale[0], 1.0728f) && Near(warm.tone_scale[1], 1.f) &&
              Near(warm.tone_offset[2], 0.f) && Near(warm.saturation, 1.f),
          "PV710 MM gamma and contrast");

  const std::int32_t words[]{
      0x16030121, 1,  0,    25,   54,   800, 1,      100000, 54,     250, 93,
      102,        0,  94,   1,    102,  0,   1,      200000, 94,     1,   2,
      0,          54, 750,  94,   0,    102, 0,      1,      300000, 53,  0,
      0,          0,  1000, 1000, 1000, 1,   400000, 65,     1,      93,  999,
      0,          94, 1,    999,  0,    65,  2,      93,     30,     0,   94,
      1,          30, 0,    65,   0,    0};
  auto bytes =
      std::span(reinterpret_cast<const std::uint8_t*>(words), sizeof words);
  auto script = DscScript::Decode(bytes);
  auto tl = ChartTimeline::Project(script, 1),
       success = ChartTimeline::Project(script, 2);
  Song bare;
  bare.id = 710;
  RenderParamTrack normal(rom, bare, tl), alternate(rom, bare, success);
  auto neutral = normal.Sample("", 1);
  Require(Near(neutral.saturation, .5f) && Near(neutral.exposure, 1.9f) &&
              Near(neutral.bloom_intensity[0], 1.4f) &&
              Near(neutral.bloom_intensity[2], 1.35f),
          "PV710 preset without A3DA");
  auto mixed = normal.Sample("", 2);
  Require(Near(mixed.exposure, 1.8f) && Near(mixed.saturation, .75f) &&
              Near(mixed.tone_scale[0], 1.068955f) &&
              Near(mixed.tone_offset[1], -.093339f) &&
              normal.Sample("", 3).tone_scale == RenderParams::RGB{1, 1, 1},
          "PV710 independent tone and saturation writes");
  auto fallback = normal.Sample("", 4);
  Require(fallback.bloom_intensity == RenderParams::RGB{} &&
              fallback.exposure == 2.f && fallback.saturation == 1.f &&
              Near(alternate.Sample("", 4).bloom_intensity[0], 1.8f) &&
              Near(alternate.Sample("", 4).tone_scale[0], 1.0728f),
          "PV710 missing preset or branch leak");
}

// 原版 38173 只提交舞台代理。17617 只有角色，18379、7011 则同时提交两类几何。
// 按镜头读取两种画风，并检查强制打开、切场和回退对反射来源的影响。
void ReflectionSources(int pv, const RenderParamTrack& track) {
  auto check = [&](double t, bool configured, bool actor_allowed) {
    for (bool toon : {false, true}) {
      const auto params = track.Sample("", t, toon, false);
      Require(params.reflection == configured &&
                  params.AllowsActorReflection(false) == actor_allowed &&
                  params.AllowsActorReflection(true),
              "stage reflection source selection");
    }
  };
  if (pv == 44) {
    check(5.714657, true, false);
    check(21.395948, false, true);
    check(3.956936, true, false);
  } else if (pv == 219) {
    check(98.005233, true, true);
    check(112.12758, true, true);
  } else if (pv == 413) {
    // 另一资源包的原版 23375 同样只提交舞台代理。
    check(113.457520, true, false);
    // p05 的 FT 和 MM 均使用 AETBACK 的 DIFF_COEF 1 及固定曝光，返回舞台时恢复。
    for (bool toon : {false, true}) {
      const auto back = track.Sample("", 64.74, toon);
      Require(back.script.stage_hidden && !back.reflection &&
                  back.probe->file.stem() == "aetback" &&
                  Near(back.exposure, 3.f) && !back.auto_exposure,
              "AETBACK environment");
      const auto stage = track.Sample("", 14.458, toon);
      Require(!stage.script.stage_hidden &&
                  stage.probe->file.stem() == "d2ns068" && stage.reflection &&
                  stage.auto_exposure,
              "stage environment on rewind");
    }
  } else if (pv == 832) {
    check(.967, true, true);
  }
}

// 与角色 PS 的 Scene 常量比方向。非单位的 TXT 舞台位置应先保留，
// 也检查单位方向、不同行进顺序和两种画风下的探针选择。
void LightSources(int pv, const RenderParamTrack& track) {
  const auto close = [](RenderParams::RGB a, RenderParams::RGB b) {
    return std::equal(a.begin(), a.end(), b.begin(),
                      [](float x, float y) { return std::abs(x - y) < 2e-6f; });
  };
  if (pv == 43) {
    const auto p = track.Sample("", 1.3467, true);
    Require(close(p.stage.direction, {.108636f, .559171f, .821904f}) &&
                close(p.character.direction, {.229146f, .385384f, .893852f}),
            "capture 26148 static unit light");
  } else if (pv == 617) {
    for (double t : {8.934024, 18.805269}) {
      const auto p = track.Sample("", t, true);
      Require(close(p.stage.direction, {.1487369f, .8626741f, -.483395f}),
              "captures 12649/13163 authored stage position");
    }
    // 先看后一个含雾的片段，再直接回跳到无雾轨的场次。两者都以
    // 原版 MM 顶点常量 cb1[37] 和 cb1[41] 核对，避免依赖先前的采样顺序。
    const auto next = track.Sample("", 18.805269, true).depth_fog;
    Require(close(next.color, {2.1f, 3.01f, 3.63f}) && Near(next.start, 94.f) &&
                Near(next.end, 1000.f) && Near(next.density, .24f),
            "capture 13163 explicit fog replacement");
    const auto prior = track.Sample("", 8.934024, true).depth_fog;
    Require(close(prior.color, {2.52f, 3.01f, 3.63f}) &&
                Near(prior.start, 13.f) && Near(prior.end, 197.f) &&
                Near(prior.density, .24f),
            "capture 12649 missing fog track preserves animated fog");
  } else if (pv == 638) {
    // 连续两个场次均没有灯光句柄，基础 TXT 中的 0.4 不能覆盖上一轨写入的 0.5。
    for (double t : {21.061749, 17.576963}) {
      const auto fog = track.Sample("", t, true).depth_fog;
      Require(close(fog.color, {.2f, .1f, .5f}) && Near(fog.start, -5.f) &&
                  Near(fog.end, 25.f) && Near(fog.density, .5f),
              "captures 9848/10020 preserve fog without light handles");
    }
  } else if (pv == 413) {
    // 原版两种画风分开抓取，按各自 DSC 时间验证各段 ADP，不共用帧号。
    struct Pair {
      double ft_time;
      double mm_time;
      float npr_x;
      float npr_y;
      float diffuse_b;
    };

    constexpr Pair kPairs[] = {
        {22.952972, 22.951742, .90f, 1.60f, 1.1f},
        {4.271367, 4.274955, .85f, 1.70f, 1.1f},
        {14.458140, 14.458710, .95f, 1.75f, 1.1f},
        {45.215572, 45.228931, .90f, 1.50f, 1.f},
    };
    for (bool toon : {false, true}) {
      const auto back = track.Sample("", toon ? 64.733887 : 64.744003, toon);
      Require(close(back.stage.direction, {-.594598f, .392729f, .701582f}) &&
                  close(back.character.direction, back.stage.direction) &&
                  close(back.character.diffuse, {.7f, .7f, .7f}),
              "PV413 p05 backdrop light");
      for (const Pair& pair : kPairs) {
        const auto p =
            track.Sample("", toon ? pair.mm_time : pair.ft_time, toon);
        Require(close(p.stage.direction, {.01069923f, -.9999278f, .0054671f}) &&
                    close(p.character.direction,
                          {-.4588581f, .3255681f, .8267132f}) &&
                    close(p.stage.diffuse, {1.1f, 1.2f, 1.4f}) &&
                    close(p.character_specular_base, {1.f, 1.f, 1.f}),
                "PV413 p01-p04 stage and character lights");
        if (toon)
          Require(Near(p.npr[0][0], pair.npr_x) &&
                      Near(p.npr[0][1], pair.npr_y) &&
                      close(p.character.diffuse, {1.f, 1.05f, pair.diffuse_b}),
                  "PV413 MM additional light");
        else
          Require(close(p.character.diffuse, {1.f, 1.f, 1.f}),
                  "PV413 FT light unaffected by ADP");
      }
    }
  }
}

// 四分之一进度的大角度绕拍能区分等角速度与四元数归一化混合。
void CheckEditOrbit() {
  ChartTimeline timeline;
  EditCamera c{};
  c.duration = 1;
  c.speed = 1;
  c.orbit = true;
  c.eye = {1, 0, 0};
  c.to_eye = {0, 0, 3};
  c.up = c.to_up = {0, 1, 0};
  timeline.edit_cameras.push_back(c);
  auto view = timeline.CameraAt(.25);
  Require(
      view && Near(view->eye.x, 1.39468245f) && Near(view->eye.z, .55214206f),
      "MOVE_CAMERA orbit radius and rotation");
  timeline.edit_cameras[0].orbit = false;
  view = timeline.CameraAt(.25);
  Require(view && Near(view->eye.x, .75f) && Near(view->eye.z, .75f),
          "linear camera inadvertently rotated");
}

// 先设场表，再让同刻 TOON 覆盖，下一场必须清除上一次写入。倒序采样不读播放历史。
void CheckFieldRendering() {
  Rom rom;
  rom.root = "__absent_render_fixture__";
  Song song;
  song.npr_lightness = -1.f;
  song.field_length = 3;
  song.field_data[1] = {{"npr_type", "1"}, {"sdw_off", "1"}};
  song.field_data[2] = {{"spr_set_back", "SPR_EDIT_TEST"}};
  song.field_data[3] = {{"stage", "STGMISSING"}};
  ChartTimeline timeline;
  timeline.fields = {{1, 1, 8}, {2, 2, 28}, {3, 3, 64}, {4, 0, 80}};
  timeline.toon = {{2, 1, 1, 0, 48}};
  const RenderParamTrack track(rom, song, timeline);
  auto last = track.Sample("", 3.);
  Require(last.DrawContour(true) && !last.DrawContour(false) &&
              last.character_lightness == 1 && track.StageVisible(3.) &&
              !track.StageVisible(4.),
          "field reset, absent package or clear");
  const auto sprite = track.Sample("", 2.);
  Require(!track.StageVisible(2.) && sprite.DrawContour(false) &&
              !sprite.script.shadow_off && !sprite.reflection,
          "sprite and same tick TOON");
  const auto first = track.Sample("", 1.);
  Require(first.script.shadow_off && first.DrawContour(false) &&
              !track.Sample("", .99).DrawContour(false),
          "field flags on rewind");
}

// 对真实曲库的两种风格逐曲采样，检查参数范围并复核关键镜头。
void Integration(const Rom& rom) {
  int count = 0, dof = 0, mirrors = 0, checks = 0;
  for (const auto& entry : rom.songs) {
    auto chart = entry.Choose();
    if (!chart)
      continue;
    auto song = entry.ForChart(*chart);
    auto tl = ChartTimeline::Load(chart->path, 1);
    RenderParamTrack track(rom, song, tl);
    // 79 号槽给场次动画使用。按原始脚本秒数验证回退、切换画风及显式零值。
    if (song.id == 638) {
      const auto at = [&](double script_time, bool toon = true) {
        return track.AetOpacity(script_time - tl.music_start, toon);
      };
      Require(at(4.7) == 1.f && at(4.8) == .9f && at(19.3) == .6f &&
                  at(19.3, false) == 1.f && at(29.5) == 1.f && at(17.) == .9f,
              "AET opacity clock, rewind or style");
    }
    if (song.id == 734)
      Require(track.AetOpacity(33.81 - tl.music_start, true) == 0.f,
              "AET opacity zero was ignored");
    ReflectionSources(song.id, track);
    LightSources(song.id, track);
    // 从原版 tone_map 常量核对区间方向，同时覆盖非零黑点与低于 1 的白点。
    if (song.id == 266 || song.id == 271) {
      auto p = track.Sample("", song.id == 266 ? 54.463 : 13.132, true, false);
      int i = song.id == 266 ? 1 : 0;
      Require(Near(p.tone_scale[i], 1.f / .9f) &&
                  Near(p.tone_offset[i], -.1f / .9f),
              "Incorrect glow input range");
      if (song.id == 271)
        Require(Near(p.tone_scale[2], 1.f / .9f) && Near(p.tone_offset[2], 0),
                "Blue white point");
    }
    if (song.id == 32) {
      // 无 DOF 的镜头仍有饱和度，用倒序跳转排除残留状态。
      for (bool toon : {false, true}) {
        Require(Near(track.Sample("", 17.693, toon).saturation, 1) &&
                    Near(track.Sample("", 13.891, toon).saturation, 0) &&
                    Near(track.Sample("", 2.403, toon).saturation, 0),
                "Missing camera saturation");
      }
    }
    ExposureControls(rom, song, tl, track);
    FadeTracks(song.id, tl, track);
    ++count;
    bool has_dof = false, has_mirror = false;
    for (double t = 0; t < tl.end_time; t += .25) {
      for (bool toon : {false, true}) {
        auto p = track.Sample("", t, toon);
        const auto depth = p.depth_fog.DepthRange();
        Require(std::isfinite(depth.start) &&
                    std::isfinite(depth.inverse_range) &&
                    depth.inverse_range >= 0,
                "invalid shader depth fog");
        const auto& light = p.shadow_direction;
        Require(Near(std::hypot(light[0], light[1], light[2]), 1),
                "invalid key light");
        bool authored_black =
            ((toon && p.additional_light) || p.authored_exposure) &&
            p.exposure == 0.f;
        Require((p.exposure > 0 || authored_black) && p.exposure <= 16 &&
                    p.gamma > 0 && p.gamma <= 4 &&
                    p.pse_exposure_scale >= .1f &&
                    p.pse_exposure_scale <= 1.f && p.tone_map >= 0 &&
                    p.tone_map <= 2 && std::isfinite(p.dof_distance) &&
                    std::isfinite(p.dof_ratio) && std::isfinite(p.dof_range) &&
                    std::isfinite(p.dof_fuzz),
                "invalid render controls");
        has_dof |= p.dof_ratio > 0;
        has_mirror |= p.reflection;
        ++checks;
      }
    }
    dof += has_dof;
    mirrors += has_mirror;
    if (song.id == 243) {
      Require(!track.Sample("", .24999).DrawContour(false) &&
                  track.Sample("", .25).DrawContour(false),
              "PV243 TOON at 250 ms");
    } else if (song.id == 251) {
      // 同一镜头只移除 DSC 描边要求，其他色彩和光照参数必须保持一致。
      auto plain = tl;
      plain.toon.clear();
      RenderParamTrack reference(rom, song, plain);
      auto check_contour = [&](double t, bool expected) {
        auto ft = track.Sample("", t, false);
        auto base = reference.Sample("", t, false);
        Require(ft.DrawContour(false) == expected &&
                    track.Sample("", t, true).DrawContour(false) == expected &&
                    !base.DrawContour(false),
                "PV251 TOON on/off or seek");
        Require(!ft.additional_light && ft.npr == base.npr &&
                    ft.character.diffuse == base.character.diffuse &&
                    ft.stage.diffuse == base.stage.diffuse &&
                    ft.shadow_direction == base.shadow_direction &&
                    ft.exposure == base.exposure,
                "PV251 TOON changed FT lighting");
      };
      check_contour(15.08332, false);
      check_contour(15.08333, true);
      check_contour(47.33333, false);
      check_contour(66, true);
      check_contour(47.33332, true);
      check_contour(0, false);
    } else if (song.id == 271) {
      // 两个角色使用相同的场景参数，只有第二位应受到亮度映射影响。
      for (bool toon : {false, true}) {
        const auto p = track.Sample("STGPV271S01", 183.5, toon);
        Require(Near(p.char_color1[3], .74f) &&
                    !tl.CharaColorEnabled(0, 183.5) &&
                    tl.CharaColorEnabled(1, 183.5),
                "PV271 selective character tint");
      }
    } else if (song.id == 272) {
      FieldFog(track);
    } else if (song.id == 618) {
      // 两条指令在同一音频 tick 交换开关。倒跳后仍应取得前一项的状态。
      Require(!tl.CharaColorEnabled(0, 107 - .00001) &&
                  tl.CharaColorEnabled(1, 107 - .00001) &&
                  tl.CharaColorEnabled(0, 107) &&
                  !tl.CharaColorEnabled(1, 107) &&
                  !tl.CharaColorEnabled(0, 108.33333) &&
                  !tl.CharaColorEnabled(1, 105.39999) &&
                  tl.CharaColorEnabled(1, 105.4),
              "PV618 simultaneous CHARA_COLOR swap");
    } else if (song.id == 85) {
      auto f = track.Sample("STGPV085S01", 92).depth_fog;
      const auto depth = f.DepthRange();
      Require(Near(f.InverseRange(), -1.f / 9.f) && Near(f.density, .15f) &&
                  Near(f.color[2], 1.48f) && Near(depth.start, f.end - .01f) &&
                  depth.inverse_range > 0,
              "PV085 reverse raw range and forward shader fog");
    } else if (song.id == 637) {
      auto p = track.Sample("STGPV637S01", 40);
      Require(Near(p.bloom_sigma[1], 2.4f) &&
                  Near(p.bloom_intensity[0], 1.9f) &&
                  Near(p.depth_fog.start, 25) && Near(p.depth_fog.end, 60) &&
                  Near(p.shadow_direction[2], .9222f) && !p.reflection,
              "PV637 field lights");
    } else if (song.id == 728) {
      auto p = track.Sample("STGPV728S04", 10);
      Require(p.reflection && !p.auto_exposure &&
                  Near(p.dof_distance, 1.8362f) && Near(p.dof_ratio, .5003f) &&
                  Near(p.dof_range, .6f),
              "PV728 camera focus");
      auto end = track.Sample("STGPV728S03", 204.5);
      Require(end.fade_mode == 2 && Near(end.fade_color[3], .5f),
              "PV728 animated fade");
      auto rewind = track.Sample("STGPV728S04", 10);
      Require(p.shadow_direction == rewind.shadow_direction &&
                  p.fade_color == rewind.fade_color &&
                  p.dof_distance == rewind.dof_distance,
              "animated state leaked through rewind");
    } else if (song.id == 740) {
      auto p = track.Sample("STGPV740S01", 0);
      Require(Near(p.dof_distance, 4.353569f) && Near(p.dof_fuzz, 2.28632f) &&
                  Near(p.dof_ratio, 1) &&
                  track.Sample("STGPV740S01", 10).dof_ratio == 0,
              "PV740 DOF table");
    } else if (song.id == 710) {
      PostProcessPresets(rom, track);
      // 在 60 帧过渡中途插入新预设，再直接跳入替代过渡的中间帧。
      auto custom = tl;
      custom.dof = {{0, true, 1, 0},
                    {1, true, 2, 60},
                    {1.5, true, 1, 60},
                    {3, false, -1, 0}};
      RenderParamTrack interrupted(rom, song, custom);
      Require(Near(interrupted.Sample("", 2).dof_distance, 42.15f) &&
                  Near(interrupted.Sample("", 1.5).dof_distance, 28.1f) &&
                  interrupted.Sample("", 3).dof_ratio == 0,
              "interrupted focus interpolation");
    }
  }
  Require(count > 0 && dof > 0 && mirrors > 0,
          "no authored lens or reflection settings");
  std::cout << count << " songs, " << checks << " samples, " << dof
            << " with depth of field, " << mirrors
            << " with reflection settings\n";
}
}  // namespace

int main(int argc, char** argv) {
  try {
    ExtendedParameters();
    Controls();
    PresetTransitions();
    CheckEditOrbit();
    CheckFieldRendering();
    FogRanges();
    FadeControls();
    if (argc > 1)
      Integration(anydiva::Rom::Open(argv[1]));
    std::cout << "Render parameters passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Render parameters failed: " << error.what() << '\n';
    return 1;
  }
}
