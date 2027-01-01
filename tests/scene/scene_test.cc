#include "scene/scene.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>

#include "actors/assets.h"
#include "app/load_cancel.h"
#include "pipeline/billboard.h"
#include "pipeline/mip_chain.h"
#include "pipeline/projection.h"
#include "pipeline/stage_monitor.h"
#include "resources/a3da.h"
#include "resources/dsc.h"
#include "resources/object_set.h"
#include "resources/rom.h"
#include "scene/monitor_binding.h"
#include "scene/render_params.h"
#include "scene/stage_clock.h"
#include "scene/stage_memory.h"
#include "scene/stages.h"
#include "scene/view_camera.h"

using namespace anydiva;
namespace fs = std::filesystem;

// 循环声明须为独立字段。所有资源均保留未声明循环的 -1、帧定位及其他模式。
static_assert(StagePlaybackMode(-1, "STG_LOOP_C", 240) == -2);
static_assert(StagePlaybackMode(-1, "LOOP_FX", 120) == -2);
static_assert(StagePlaybackMode(-1, "FX_LOOP", 50) == -2);
static_assert(StagePlaybackMode(-1, "STG_C", 240) == -1);
static_assert(StagePlaybackMode(-1, "STG_LOOPING_C", 240) == -1);
static_assert(StagePlaybackMode(-1, "STG_NOLOOP", 240) == -1);
static_assert(StagePlaybackMode(-1, "STG_LOOP_C", 0) == -1);
static_assert(StagePlaybackMode(-1, "STG_LOOP_C", 1) == -1);
static_assert(StagePlaybackMode(-5, "STG_LOOP_C", 240) == -5);
static_assert(StagePlaybackMode(-3, "STG_LOOP_C", 240) == -3);
static_assert(StagePlaybackMode(0, "STG_LOOP_C", 240) == 0);
static_assert(StagePlaybackMode(15, "STG_LOOP_C", 240) == 15);

// 同一头饰两批几何都带顶点透明标记，主体仍须写深度，发光层则保留透明混合。
static_assert(!object::UsesAlphaBlend(0x10000a80, 4));
static_assert(object::UsesAlphaBlend(0x00000a80, 4));
static_assert(object::UsesAlphaBlend(0x00000a81, 0));
static_assert(!object::UsesAlphaBlend(0x00000a85, 0));
static_assert(!object::UsesAlphaBlend(0x10000a82, 0));

// 与原版 GPU 主场景常量对照。1920×1080 输出曾使用 1920×1088 场景目标。
constexpr bool RasterProjectionFixture() {
  SceneMatrix p{};
  p[0] = 3.7f;
  p[5] = 6.58f;
  p[10] = 0.0000083f;
  p[11] = -1;
  p[14] = 0.05f;
  for (auto [w, h] :
       {std::pair{2560, 1440}, std::pair{1920, 1088}, std::pair{3840, 2160}}) {
    auto q = pipeline_detail::RasterProjection(p, w, h);
    if (q[8] * w * 0.5f != 0.25f || q[9] * h * 0.5f != 0.25f)
      return false;
    q[8] = q[9] = 0;
    if (q != p)
      return false;
  }
  return pipeline_detail::RasterProjection(p, 0, 1) == p;
}

static_assert(RasterProjectionFixture());

static void Require(bool ok, const char* why) {
  if (!ok)
    throw std::runtime_error(why);
}

// 原版 D3D11 帧 14493，事件 1388。A3DA 采样和实机相差不到一毫秒，
// 比较方向时给原始动画留出插值误差，同时要求支点和转轴完全不变。
static void AxialBillboardFixture() {
  using pipeline_detail::AxialBillboard;
  const SceneMatrix world{
      .485046f,  0,        .874488f,   0, .869885f, -.102469f, -.482493f, 0,
      .0896078f, .994736f, -.0497021f, 0, 3.7245f,  .258523f,  -5.681f,   1};
  const auto model = AxialBillboard(world, {.448037f, 1.053559f, 1.331726f});
  const SceneMatrix gpu{
      -.073886f, -.994197f, .078187f, 0, .869872f,  -.102591f, -.482486f,  0,
      .487707f,  .032363f,  .872404f, 0, 3.724505f, .258555f,  -5.681006f, 1};
  for (int i = 0; i < 16; ++i) {
    Require(std::abs(model[i] - gpu[i]) < .0005f, "beam orientation vs GPU");
    if ((i >= 4 && i < 8) || i >= 12)
      Require(model[i] == world[i], "beam axis and pivot");
  }
  const SceneMatrix mirror{-2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 4, 0, 0, 0, 0, 1};
  Require(AxialBillboard(mirror, {0, 0, 1}) == mirror, "mirror facing camera");
  const auto side = AxialBillboard(mirror, {1, 2, 0});
  Require(side[2] == 2 && side[8] == 4, "mirror and nonuniform scale");
  Require(AxialBillboard(mirror, {0, 1, 0}) == mirror, "collinear camera");
  Require(AxialBillboard({}, {1, 2, 3}) == SceneMatrix{}, "collapsed node");
}

// MM 9848 的事件 1779。用 VS CB1[58..60] 的视图与 A3DA 位置重建
// VS CB2[4..6]，并检查同时标记两种朝向时不会再绕 Y 轴旋转。
static void CameraBillboardFixture() {
  using pipeline_detail::BillboardModel;
  using pipeline_detail::BillboardRotation;
  const SceneMatrix view{.97878605f,  .16323622f,  -.12382174f,  0,
                         -.19598959f, .92210484f,  -.33363250f,  0,
                         .05971572f,  .35082260f,  .93453598f,   0,
                         1.13690722f, -.76552689f, -1.38200891f, 1};
  const SceneMatrix gpu{.97878611f,  -.19598961f, .05971573f,   0,
                        .16323623f,  .92210495f,  .35082263f,   0,
                        -.12382175f, -.33363253f, .93453610f,   0,
                        -.238589f,   1.74599695f, -3.56985998f, 1};
  const auto rotation = BillboardRotation(view.data());
  auto world = rig::Identity();
  world[12] = -.238589f;
  world[13] = 1.746f;
  world[14] = -3.56986f;
  SceneBatch batch;
  Require(BillboardModel(batch, world, rotation, {}) == world,
          "ordinary instance follows camera");
  batch.camera_billboard = true;
  const auto model = BillboardModel(batch, world, rotation, {});
  for (int i = 0; i < 16; ++i) {
    if (i >= 12)
      Require(model[i] == world[i], "billboard pivot moved");
    Require(std::abs(model[i] - gpu[i]) < .000005f,
            "camera billboard model vs GPU");
  }
  batch.axial_billboard = true;
  Require(BillboardModel(batch, world, rotation, {1, 2, 3}) == model,
          "axial flag overrides camera-facing flag");
  // 非等比缩放能区分左右乘，退化的视图则不应改变原有节点。
  world[0] = -2;
  world[5] = 3;
  const auto mirror = BillboardModel(batch, world, rotation, {});
  Require(mirror[4] == -2 * rotation[4] && mirror[1] == 3 * rotation[1],
          "billboard local mirror and scale");
  const SceneMatrix singular{};
  Require(BillboardModel(batch, world, BillboardRotation(singular.data()),
                         {}) == world,
          "singular billboard view");
}

// 合成脚本与原始 DSC 一样按小端编码，避免依赖测试机的字节序。
static DscScript FixtureScript(std::span<const std::int32_t> words) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(
          static_cast<std::uint8_t>(static_cast<std::uint32_t>(word) >> shift));
  return DscScript::Decode(bytes);
}

// CLOTH_WET 只修改指定演员的装备材质，旧格式省略槽号，现代格式保留分支与同帧顺序。
static void WetnessFixture() {
  const std::int32_t old[]{1, 0, 25, 35, 600, 0};
  auto legacy = ChartTimeline::Project(FixtureScript(old));
  Require(std::abs(legacy.ClothWet(0, 0) - .6f) < 1e-6f &&
              legacy.ClothWet(1, 0) == 0,
          "legacy CLOTH_WET actor or scale");
  const std::int32_t words[]{
      0x16030121, 1,  0, 25,     50, 1,  1500, 50, 0,  -20,  1,
      100000,     50, 0, 800,    50, 0,  250,  72, 0,  0,    1,
      200000,     65, 1, 50,     1,  0,  65,   2,  50, 0,    1000,
      65,         0,  1, 300000, 50, -1, 1000, 50, 6,  1000, 0};
  const auto script = FixtureScript(words);
  const auto normal = ChartTimeline::Project(script, 1);
  const auto success = ChartTimeline::Project(script, 2);
  Require(normal.ClothWet(1, -.01) == 0 && normal.ClothWet(1, 0) == 1 &&
              normal.ClothWet(0, 0) == 0 && normal.ClothWet(0, 1) == .25f &&
              !normal.CharaColorEnabled(0, 1) && normal.ClothWet(1, 1) == 1,
          "CLOTH_WET clamp, order or independent tint");
  const auto count = normal.routed.size();
  Require(normal.ClothWet(0, 2) == .25f && normal.ClothWet(1, 2) == 0 &&
              success.ClothWet(0, 2) == 1 && success.ClothWet(1, 2) == 1 &&
              success.ClothWet(0, 1) == .25f && !normal.routed[count - 2] &&
              !normal.routed[count - 3] && normal.ClothWet(-1, 3) == 0 &&
              normal.ClothWet(6, 3) == 0,
          "CLOTH_WET branch, seek or bounds");
}

// 原始 PV013 用两条指令切换湿润度，以十万分之一秒核对两端，不加虚构的渐变。
static void WetnessTracks(const Rom& rom) {
  const auto* song = rom.Find(13);
  Require(song && song->Choose(), "missing PV013 CLOTH_WET fixture");
  for (const auto& chart : song->charts)
    if (chart.exists) {
      for (int branch : {1, 2}) {
        const auto tl = ChartTimeline::Load(chart.path, branch);
        Require(tl.ClothWet(0, 54.33329) == 0 &&
                    tl.ClothWet(0, 54.33330) == 1 && tl.ClothWet(1, 56) == 0 &&
                    tl.ClothWet(0, 59.28332) == 1 &&
                    tl.ClothWet(0, 59.28333) == 0 && tl.ClothWet(0, 55) == 1,
                "PV013 CLOTH_WET range");
      }
    }
}

// 原始 PV013 的湿润度要送到已装配的身体、头发和衣服批次，两个独立道具保持干燥。
// 前后跳转沿用同一套资源，以便捕获上一帧的湿润度未被清除的问题。
static void WetnessBatches(const Rom& rom) {
  const auto* song = rom.Find(13);
  Require(song && song->Choose(), "missing PV013 actor fixture");
  auto timeline = ChartTimeline::Load(song->Choose()->path);
  Actors actors(rom, *song, timeline, "");
  const auto sample = [&](double seconds, float expected) {
    actors.Sample(seconds);
    bool hair = false, skin = false, cloth = false, prop = false;
    for (const auto& batch : actors.scene.batches) {
      if (batch.is_prop) {
        prop = true;
        Require(batch.cloth_wet == 0, "CLOTH_WET leaked to a prop");
        continue;
      }
      if (batch.transforms.empty())
        continue;
      Require(batch.cloth_wet == expected,
              "PV013 wetness lost between timeline and batch");
      hair |= batch.material.shader == "HAIR";
      skin |= batch.material.shader == "SKIN";
      cloth |= batch.material.shader == "CLOTH";
    }
    Require(hair && skin && cloth && prop,
            "missing PV013 garment, hair, skin or prop");
  };
  sample(54.3, 0);
  sample(55.1, 1);
  sample(59.4, 0);
  sample(56, 1);
}

// 不同角色共用同一盏灯，在同帧内可选择不同的亮度映射，角色可见性与道具不随之改变。
static void CharaColorFixture() {
  const std::int32_t words[]{
      0x16030121, 1, 0,  25,     4,  0,      1,  47, 0, 0,  4,  72, 0,  1, 72,
      0,          0, 1,  100000, 72, 1,      0,  65, 1, 72, 0,  2,  65, 2, 72,
      1,          1, 65, 0,      1,  200000, 72, 6,  0, 72, -1, 0,  0};
  const auto script = FixtureScript(words);
  const auto normal = ChartTimeline::Project(script, 1);
  const auto success = ChartTimeline::Project(script, 2);
  Require(
      normal.CharaColorEnabled(0, -.01) && !normal.CharaColorEnabled(0, 0) &&
          normal.CharaColorEnabled(1, 0) && normal.CharaColorEnabled(0, 1) &&
          !normal.CharaColorEnabled(1, 1) && !success.CharaColorEnabled(0, 1) &&
          success.CharaColorEnabled(1, 1) && !normal.CharaColorEnabled(0, .5),
      "CHARA_COLOR initial state, same-frame precedence or branch");
  const auto count = normal.routed.size();
  auto owner = normal.Place(0, 0);
  Require(!normal.routed[count - 2] && !normal.routed[count - 3] &&
              normal.CharaColorEnabled(6, 3) &&
              normal.CharaColorEnabled(-1, 3) && owner && owner->visible &&
              normal.CostumeVisible(0, 0) && normal.hand_items.size() == 1 &&
              normal.hand_items.front().index == 4 &&
              normal.ItemAlpha(0, 0) == 1,
          "CHARA_COLOR changed item or actor state");
}

// 物理与风力倍率共用角色槽，但需各自读历史。长耗时参数不能把步长变成渐变。
static void OsageStepFixture() {
  const std::int32_t words[]{
      0x16030121, 1,  0,    70,     0,  0,     250,  1,    100000, 25,     69,
      0,          0,  2000, 70,     1,  10000, 500,  70,   1,      10000,  750,
      71,         1,  250,  750,    71, 6,     1000, 1000, 1,      200000, 65,
      1,          70, 0,    0,      0,  65,    2,    70,   0,      0,      1500,
      65,         0,  1,    300000, 70, 0,     0,    -1,   70,     6,      0,
      0,          70, -1,   0,      0,  0};
  const auto script = FixtureScript(words);
  const auto normal = ChartTimeline::Project(script, 1);
  const auto success = ChartTimeline::Project(script, 2);
  Require(normal.osage_steps.size() == 5 && normal.OsageStep(0, -1.01) == 1 &&
              normal.OsageStep(0, -1) == .25f && normal.WindScale(0, 0) == 2 &&
              normal.OsageStep(0, 0) == .25f,
          "OSAGE_STEP pre-roll or independent wind scale");
  Require(normal.osage_follow.size() == 1 && normal.osage_follow[0].slot == 1 &&
              normal.osage_follow[0].time == 0 &&
              std::abs(normal.osage_follow[0].hair - .25f) < 1e-6f &&
              std::abs(normal.osage_follow[0].outer - .75f) < 1e-6f,
          "OSAGE_MV_CCL slot or group order");
  Require(std::abs(normal.OsageStep(1, 0) - .75f) < 1e-6f &&
              normal.OsageStep(1, -.01) == 1 && normal.OsageStep(0, 1) == 0 &&
              std::abs(success.OsageStep(0, 1) - 1.5f) < 1e-6f &&
              normal.OsageStep(0, 2) == 1 && normal.OsageStep(0, .5) == .25f,
          "OSAGE_STEP branch or seek");
  const auto count = normal.routed.size();
  Require(!normal.routed[count - 2] && !normal.routed[count - 3] &&
              normal.OsageStep(6, 3) == 1 && normal.OsageStep(-1, 3) == 1 &&
              std::abs(normal.OsageStep(1, 3) - .75f) < 1e-6f,
          "OSAGE_STEP slot bounds");
}

// PV732 的四个难度均含一个恰好 60 帧的 0.1 倍速段。核对两端前一个 DSC tick 和回跳。
static void OsageStepTracks(const Rom& rom) {
  const auto* song = rom.Find(732);
  Require(song && song->Choose(), "missing PV732 OSAGE_STEP fixture");
  for (const auto& chart : song->charts)
    if (chart.exists) {
      for (int branch : {1, 2}) {
        const auto tl = ChartTimeline::Load(chart.path, branch);
        Require(tl.osage_steps.size() == 3 && tl.OsageStep(0, 110.63332) == 1 &&
                    std::abs(tl.OsageStep(0, 110.63333) - .1f) < 1e-6f &&
                    tl.OsageStep(1, 111) == 1 &&
                    std::abs(tl.OsageStep(0, 111.63332) - .1f) < 1e-6f &&
                    tl.OsageStep(0, 111.63333) == 1 &&
                    std::abs(tl.OsageStep(0, 111) - .1f) < 1e-6f,
                "PV732 OSAGE_STEP clock");
      }
    }
}

// EDIT_EFFECT 在同槽循环时仅变速。切槽、单次特效或中途停止后重播都应从首帧开始。
static void EditEffectFixture() {
  Song song;
  song.edit_effects = {{0, 69}, {1, 19}, {2, 69}, {3, 84}, {4, 71}};
  song.edit_effect_low = {0};
  const std::int32_t words[]{
      0x16030121, 1,    0,  25,     43,   0,       1000,   1,  100000, 43,
      0,          2000, 1,  200000, 43,   2,       1000,   1,  300000, 43,
      1,          1000, 1,  400000, 43,   1,       2000,   1,  500000, 43,
      0,          1000, 1,  600000, 43,   0,       0,      1,  700000, 43,
      -1,         1000, 43, 0,      1000, 1,       800000, 65, 1,      43,
      4,          1000, 65, 2,      43,   0,       500,    65, 0,      1,
      900000,     43,   -1, 1000,   1,    1000000, 43,     77, 1000,   1,
      1100000,    43,   3,  1000,   1,    1200000, 43,     -2, 1,      43,
      0,          -1,   0};
  const auto script = FixtureScript(words);
  const auto tl = ChartTimeline::Project(script, 1);
  const auto normal = tl.EditEffects(song);
  const auto success = ChartTimeline::Project(script, 2).EditEffects(song);
  Require(normal.size() == 12 && success.size() == 12,
          "EDIT_EFFECT route count or duplicate key");
  Require(normal[1].id == 69 && normal[1].low && normal[1].loop &&
              normal[1].frame == 60 && normal[1].FrameAt(1.25, 59) == 30 &&
              normal[1].FrameAt(1.25, 99) == 90,
          "EDIT_EFFECT loop phase or time scale");
  Require(normal[2].id == 69 && !normal[2].low && normal[2].frame == 0 &&
              normal[3].id == 19 && !normal[3].loop &&
              normal[4].FrameAt(4, 59) == 0 &&
              normal[4].FrameAt(4.75, 59) == 59,
          "EDIT_EFFECT repeated file or one-shot phase");
  Require(normal[6].FrameAt(6.75, 99) == 60 && normal[7].FrameAt(7, 99) == 0 &&
              normal[8].id == 71 && !normal[8].loop &&
              success[8].FrameAt(8.5, 99) == 75 &&
              normal[1].FrameAt(1.5, 59) == 0,
          "EDIT_EFFECT pause, same-tick stop, branch or seek");
  Require(normal[9].index == -1 && normal[9].id < 0 && normal[10].index == 77 &&
              normal[10].id < 0 && normal[11].index == 3 && normal[11].id < 0 &&
              !tl.routed[tl.routed.size() - 2] &&
              !tl.routed[tl.routed.size() - 3],
          "EDIT_EFFECT stop, unsupported rate or unknown file");
  // 扩展资源不能借用相同槽位的原版循环属性，也不能把负编号解析成文件名。
  song.mod_definition = true;
  song.edit_effects[2] = -3;
  song.edit_effects[0] = 1042;
  const auto extended = tl.EditEffects(song);
  Require(extended[0].id == 1042 && extended[0].low && !extended[0].loop &&
              extended[1].frame == 0 && extended[2].id < 0 &&
              extended[6].FrameAt(6.75, 99) == 0 && extended[11].id == 84 &&
              extended[11].FrameAt(15, 99) == 99,
          "Extended EDIT_EFFECT binding, restart or pause");
}

// 核对真实谱面的预演负时间、低层槽、冻结帧与显式停止。相位按音频原点前的事件累加。
static void EditEffectTracks(const Rom& rom) {
  const auto cues = [&](int pv) {
    const auto* song = rom.Find(pv);
    Require(song && song->Choose(), "missing EDIT_EFFECT fixture chart");
    return ChartTimeline::Load(song->Choose()->path).EditEffects(*song);
  };
  const auto low = cues(436);
  Require(low.size() > 1 && low[0].time < 0 && low[0].id == 69 && low[0].low &&
              low[0].loop && low[0].speed == .2 && low[1].index == 0 &&
              low[1].speed == 3 && std::abs(low[1].frame - 182) < .001,
          "PV436 first phase or low layer");
  auto frozen = std::find_if(low.begin(), low.end(), [](const auto& key) {
    return std::abs(key.time - 35.5) < .001;
  });
  Require(frozen != low.end() && frozen->id == 51 && frozen->speed == 0 &&
              frozen->FrameAt(35.5, 3599) == frozen->FrameAt(35.8, 3599),
          "PV436 frozen frame");
  const auto single = cues(413);
  auto hit = std::find_if(single.begin(), single.end(), [](const auto& key) {
    return std::abs(key.time - 11.286) < .001;
  });
  Require(hit != single.end() && hit->id == 18 && !hit->loop &&
              std::abs(hit->speed - 2.2) < 1e-7,
          "PV413 one-shot trigger");
  ++hit;
  Require(hit != single.end() && hit->id == -1 &&
              std::abs(hit->time - 11.886) < .001,
          "PV413 effect stop");
}

// 终点与 MUSIC_PLAY 同一时基。PV_END 后的指令仍可供检查，不能重新开始淡出。
static void PlaybackEndFixture() {
  const std::int32_t words[]{0x16030121, 1,      200000, 25,   1,      600000,
                             83,         1500,   1,      1,    700000, 32,
                             1,          900000, 83,     2000, 0,      0};
  const auto timeline = ChartTimeline::Project(FixtureScript(words));
  Require(timeline.end_time == 5. && timeline.PlaybackEnd() == 5.5 &&
              timeline.EndFadeAt(5.5) == 0xff000000u,
          "End cue or fade used a command after PV_END");
  const std::int32_t fallback[]{0x16030121, 1, 100000, 25, 1, 300000, 0};
  Require(ChartTimeline::Project(FixtureScript(fallback)).PlaybackEnd() == 2.,
          "END did not close script without PV_END");
  Require(ChartTimeline{}.PlaybackEnd() == 0.,
          "Empty script must fall back to the media clock");
}

// 52 在场景着色器内插值，83 最后覆盖整个画面。两者允许重叠，回跳只按音频时刻重算。
static void EndFadeFixture() {
  const std::int32_t words[]{0x16030121, 1, 0,      25, 52,    2000, 0, 1000,
                             1000,       0, 0,      1,  50000, 65,   1, 83,
                             1000,       0, 65,     2,  83,    750,  1, 65,
                             0,          1, 200000, 83, 0,     1,    0};
  const auto script = FixtureScript(words);
  const auto normal = ChartTimeline::Project(script, 1);
  const auto success = ChartTimeline::Project(script, 2);
  Require(normal.EndFadeAt(1) == 0x80ffffffu && normal.Fade(1) == 0x80ff0000u,
          "overlapping scene and end fades");
  Require(normal.EndFadeAt(1.5) == 0xffffffffu &&
              success.EndFadeAt(1.25) == 0xff000000u,
          "white and black end fade modes");
  Require(normal.EndFadeAt(.5 + 1. / 60) == 0x04ffffffu &&
              normal.EndFadeAt(.51) == 0 && normal.EndFadeAt(.49999) == 0,
          "end fade 60 Hz clock or seek");
  Require(normal.EndFadeAt(2) == 0xff000000u &&
              normal.EndFadeAt(1.9) == 0xffffffffu,
          "zero duration end fade");
}

// 两种指令在现有曲库没有混用。合成输入单独覆盖同帧重写、活动槽变化及另一分支的屏蔽。
static void ShadowFixture() {
  const std::int32_t words[]{
      0x16030121, 1,      0,  25,     37, 1, 39, 0,  // 当前演员 1 禁止整组投影。
      90,         2,      0,      // 演员 2 单独关闭，同时成为当前演员。
      1,          100000, 39, 0,  // 共享组关闭。
      1,          200000, 39, 1,  // 恢复共享组，演员 2 装备仍为关闭。
      37,         1,      39, 1,      39, 0,  // 同一时刻以末条为准。
      1,          300000, 65, 1,      90, 2, 1,  65, 2,  37, 1, 39, 1,
      65,         0,      1,  400000, 37, 6, 39, 0,  90, -1, 0, 0};
  auto script = FixtureScript(words);
  auto normal = ChartTimeline::Project(script, 1);
  auto success = ChartTimeline::Project(script, 2);
  Require(normal.CastsShadow(1, -.01) && !normal.CastsShadow(1, 0),
          "EDIT_SHADOW initial state");
  Require(normal.CastsShadow(0, .99999) && !normal.CastsShadow(0, 1) &&
              !normal.CastsShadow(5, 1) && !normal.CastsShadow(1, 1),
          "EDIT_SHADOW group dispatch");
  Require(normal.CastsShadow(0, 2) && !normal.CastsShadow(2, 2) &&
              !normal.CastsShadow(1, 2),
          "shadow override precedence");
  Require(!normal.CastsShadow(1, 3) && normal.CastsShadow(2, 3) &&
              success.CastsShadow(1, 3) && !success.CastsShadow(2, 3),
          "shadow branch isolation");
  Require(!normal.CastsShadow(2, 1.5) && normal.CastsShadow(2, 4) &&
              normal.CastsShadow(0, 4),
          "invalid slot or backwards seek changed a shadow");
  const auto count = script.commands.size();
  Require(!normal.routed[count - 2] && !normal.routed[count - 3],
          "out-of-range shadow was reported as routed");
}

// 同帧混用全件与单件、演员切换以及手持物。部件开关不参与姿态、投影和道具轨道。
static void PartsFixture() {
  const std::int32_t words[]{
      0x16030121, 1, 0,   25, 4,  0,   1,  4,   1,  0, 47, 0,      1,  7,
      96,         0, 750, 0,  0,  101, 0,  500, 0,  0, 1,  100000, 57, 0,
      31,         0, 57,  0,  18, 1,   57, 1,   19, 0, 1,  200000, 57, 0,
      0,          0, 57,  0,  18, 0,   57, 0,   31, 1, 1,  300000, 65, 1,
      57,         0, 31,  0,  65, 2,   57, 1,   31, 0, 65, 0,      1,  400000,
      57,         6, 31,  1,  57, 1,   -1, 1,   57, 0, 32, 1,      0};
  auto script = FixtureScript(words);
  auto normal = ChartTimeline::Project(script, 1);
  auto success = ChartTimeline::Project(script, 2);
  Require(normal.CostumeVisible(0, .99999) && !normal.CostumeVisible(0, 1) &&
              normal.CostumeVisible(1, 1) && normal.PartVisible(0, 0, 1),
          "PARTS_DISP bulk range");
  for (int part = 1; part <= 30; ++part) {
    Require(normal.PartVisible(0, part, 1) == (part == 18) &&
                normal.PartVisible(1, part, 1) == (part != 19),
            "PARTS_DISP independent positions");
    Require(normal.PartVisible(0, part, 2),
            "PARTS_DISP bulk did not override previous single part");
  }
  Require(!normal.PartVisible(0, 0, 2) && !normal.CostumeVisible(0, 3) &&
              normal.CostumeVisible(1, 3) && success.CostumeVisible(0, 3) &&
              !success.CostumeVisible(1, 3),
          "PARTS_DISP branch or slot zero");
  const auto owner = normal.Place(0, 1), hidden = normal.Place(1, 1);
  Require(owner && owner->visible && hidden && !hidden->visible &&
              normal.CastsShadow(0, 1),
          "PARTS_DISP changed owner visibility or shadows");
  Require(std::abs(normal.ActorAlpha(0, 1) - .75f) < 1.e-6f &&
              std::abs(normal.ItemAlpha(0, 1) - .5f) < 1.e-6f,
          "PARTS_DISP changed actor or item opacity");
  Require(normal.hand_items.size() == 1 && normal.hand_items.front().index == 7,
          "PARTS_DISP changed hand equipment");
  const auto count = normal.routed.size();
  Require(!normal.routed[count - 2] && !normal.routed[count - 3] &&
              !normal.routed[count - 4] && !normal.CostumeVisible(0, 4) &&
              normal.PartVisible(-1, 1, 4) && normal.PartVisible(0, 32, 4) &&
              normal.PartVisible(0, 18, 1),
          "PARTS_DISP bounds or seek");
}

// 使用当前 ROM 的普通谱面与成功分支对照；只按原始对象位置断言，不将服装槽强行对应。
static void PartsTracks(const Rom& rom) {
  const auto chart = [&](int pv, int branch = 1) {
    const auto* song = rom.Find(pv);
    Require(song && song->Choose(), "missing PARTS_DISP fixture chart");
    return ChartTimeline::Load(song->Choose()->path, branch);
  };
  auto duet = chart(413);
  Require(duet.CostumeVisible(0, 9.7) && !duet.CostumeVisible(1, 9.7) &&
              duet.CostumeVisible(1, 9.75) && !duet.CostumeVisible(1, 11.9) &&
              duet.CostumeVisible(1, 9.75),
          "PV413 bulk swaps or seek");
  auto mixed = chart(728);
  for (int part : {15, 18, 19, 20, 21}) {
    Require(
        !mixed.PartVisible(0, part, 88.8) && mixed.PartVisible(1, part, 88.8) &&
            mixed.PartVisible(0, part, 88.9) &&
            !mixed.PartVisible(1, part, 88.9) && mixed.PartVisible(1, part, 92),
        "PV728 simultaneous single part changes");
  }
  Require(mixed.CostumeVisible(0, 88.8) && mixed.CostumeVisible(1, 88.9) &&
              mixed.PartVisible(0, 16, 88.8),
          "PV728 isolated changes affected other parts");
  auto alternate = chart(739, 2);
  Require(chart(739).PartVisible(0, 21, 203) &&
              !alternate.PartVisible(0, 21, 202.16666) &&
              alternate.PartVisible(0, 21, 202.16),
          "PV739 success-only part change");
  // PV726 成功分支重复关闭开场已隐藏的位置，不能把它当成翻转操作。
  auto repeat = chart(726, 2);
  Require(!chart(726).PartVisible(1, 19, 144) &&
              !repeat.PartVisible(1, 19, 143.5) &&
              !repeat.PartVisible(1, 19, 143.49),
          "PV726 duplicate hide must be idempotent");
}

// 原始编辑谱面会在同一帧对调两个演员的投影。逆序抽样检查回跳时不会沿用旧的开关。
static void ShadowTracks(const Rom& rom) {
  const auto chart = [&](int pv) {
    const auto* song = rom.Find(pv);
    Require(song && song->Choose(), "missing shadow fixture chart");
    return ChartTimeline::Load(song->Choose()->path);
  };
  auto duet = chart(413);
  const auto pair = [&](double time, bool first, bool second) {
    Require(duet.CastsShadow(0, time) == first &&
                duet.CastsShadow(1, time) == second,
            "PV413 shadow pair");
  };
  pair(9.70, true, false);
  pair(9.75, false, true);
  pair(11.80, true, false);
  pair(120.80, false, false);
  pair(122.20, true, true);
  pair(9.75, false, true);
  std::size_t edits = 0;
  for (std::size_t i = 0; i < duet.script.commands.size(); ++i) {
    if (duet.script.commands[i].op != 39)
      continue;
    Require(duet.routed[i], "PV413 shadow not routed");
    ++edits;
  }
  Require(edits == 23, "PV413 edit shadow count");
  auto solo = chart(420);
  Require(solo.CastsShadow(0, 90.73) && !solo.CastsShadow(0, 90.77) &&
              !solo.CastsShadow(0, 119.67) && solo.CastsShadow(0, 119.70),
          "PV420 shadow gate");
  auto cast = chart(737);
  Require(cast.CastsShadow(0, 130) && !cast.CastsShadow(1, 130) &&
              cast.CastsShadow(1, 166),
          "PV737 per-performer SHADOW_CAST");
}

static void Verify(const StageScene& scene) {
  Require(!scene.batches.empty(), "no geometry");
  Require(!scene.images.empty(), "no stage images");
  for (const auto& image : scene.images) {
    if (image.mip_format != MipFormat::kRgba8) {
      Require(!image.revision &&
                  material::MipBytes(image) == image.source_mips.size(),
              "invalid packed stage image");
      continue;
    }
    Require(image.rgba.size() == std::size_t(image.width) * image.height * 4 *
                                     (image.cube ? 6 : 1),
            "invalid image");
  }
  for (auto& b : scene.batches) {
    Require(
        !b.vertices.empty() && !b.indices.empty() && b.indices.size() % 3 == 0,
        "invalid triangles");
    Require(*std::max_element(b.indices.begin(), b.indices.end()) <
                b.vertices.size(),
            "invalid index");
    auto& m = b.material;
    for (int id : {b.image, m.normal_image, m.specular_image, m.second_image,
                   m.opacity_image})
      Require(id == -1 || (id >= 0 && id < int(scene.images.size()) &&
                           !scene.images[id].cube),
              "bad 2D texture binding");
    Require(m.cube_image == -1 ||
                (m.cube_image >= 0 && m.cube_image < int(scene.images.size()) &&
                 scene.images[m.cube_image].cube),
            "bad cube binding");
    Require(b.surfaces.empty() || b.surfaces.size() == b.transforms.size(),
            "bad instance bindings");
    for (auto& v : b.vertices)
      Require(std::isfinite(v.u2) && std::isfinite(v.v2),
              "invalid secondary UV");
  }
}

// 覆盖保底帧、只读引用和活跃容量上限。
static void PatternFixture() {
  a3da::StageTextures textures;
  for (int i = 1; i <= 40; ++i)
    textures.frames["FIRE_" + a3da::Id3(i)] = {
        1, 1, 2, {std::uint8_t(i), 0, 0, 255}};
  StageScene stage;
  textures.Reserve(stage);
  Require(stage.images.size() == 32 && stage.dynamic_start == 0,
          "streaming cache capacity");
  Require(textures.Sample(stage, 1, "FIRE_001", 1) == -1 &&
              textures.Sample(stage, 1, "FIRE_001", 41) == -1,
          "missing frame fallback");
  for (int i = 2; i <= 33; ++i) {
    auto slot = textures.Sample(stage, 1, "FIRE_001", i);
    Require(slot >= 0 && stage.images[slot].rgba[0] == i,
            "incorrect streamed image");
  }
  Require(textures.Sample(stage, 1, "FIRE_001", 34) == -1,
          "active frame evicted");
  auto slot = textures.Sample(stage, 2, "FIRE_001", 34);
  Require(slot >= 0 && stage.images[slot].revision == 3,
          "stale streaming revision");
  Require(textures.Sample(stage, 3, "FIRE_001", 34) == slot &&
              stage.images[slot].revision == 3,
          "streamed texture not reused");

  // 只剩两种尺寸的槽时，同形帧优先原位更新，已绑定的另一种尺寸不能被驱逐。
  textures.frames["FIRE_035"] = {2, 1, 2, {35, 0, 0, 255, 35, 0, 0, 255}};
  textures.frames["FIRE_036"] = {2, 1, 2, {36, 0, 0, 255, 36, 0, 0, 255}};
  StageScene mixed;
  mixed.dynamic_start = 0;
  mixed.images.resize(2);
  const int small = textures.Sample(mixed, 1, "FIRE_001", 2);
  const int large = textures.Sample(mixed, 2, "FIRE_001", 35);
  Require(small >= 0 && large >= 0 && small != large,
          "texture cache not filled");
  Require(textures.Sample(mixed, 3, "FIRE_001", 36) == large,
          "same-size slot not reused");
  Require(textures.Sample(mixed, 3, "FIRE_001", 2) == small,
          "unrelated frame evicted");
  Require(textures.Sample(mixed, 3, "FIRE_001", 4) == -1,
          "active slot overwritten");
  Require(textures.Sample(mixed, 40, "FIRE_001", 35) == small,
          "stale slot pinned");
  textures.frames["FIRE_037"] = {2, 1, 2, {37}};
  Require(textures.Sample(mixed, 41, "FIRE_001", 37) == -1 &&
              textures.Sample(mixed, 41, "FIRE_001", 36) == large,
          "failed decode evicted valid slot");
}

// 视频重定位同时核对编号与名称。脚本槽、实时监视器、原表直接命中的视频优先。
static void RelocatedMovieFixture() {
  StageScene scene;
  for (int i = 0; i < 5; ++i) {
    auto& image = scene.images.emplace_back();
    image.name = "F_DIVA_STGTEST_AM_FB04";
    image.width = image.height = 512;
    image.rom_texture_id = 500123;
    scene.batches.emplace_back().image = i;
  }
  scene.images[1].rom_texture_id = 500124;
  scene.images[2].name = "F_DIVA_STGTEST_AM_FB05";
  scene.images[3].cube = true;
  scene.batches[4].material.frame_slot = 2;
  auto& material = scene.batches.front().material;
  material.second_image = material.opacity_image = 0;
  material.opacity_frame_slot = SceneMaterial::kStageMonitorSlot;
  scene.movie_image = 1;
  scene_detail::BindRelocatedMovie(scene, "STGTEST", 123);
  Require(scene.movie_image == 1 && material.frame_slot < 0,
          "relocated movie replaced the declared screen");
  scene.movie_image = -1;
  scene_detail::BindRelocatedMovie(scene, "STGOTHER", 123);
  scene_detail::BindRelocatedMovie(scene, "STGTEST", -1);
  Require(scene.movie_image < 0 && material.frame_slot < 0,
          "movie bound by id alone or without a declared video");
  scene_detail::BindRelocatedMovie(scene, "stgtest", 123);
  Require(scene.movie_image == 0 &&
              material.frame_slot == SceneMaterial::kMovieFrameSlot &&
              material.second_frame_slot == SceneMaterial::kMovieFrameSlot &&
              material.opacity_frame_slot == SceneMaterial::kStageMonitorSlot &&
              scene.batches[1].material.frame_slot < 0 &&
              scene.batches[2].material.frame_slot < 0 &&
              scene.batches[3].material.frame_slot < 0 &&
              scene.batches[4].material.frame_slot == 2,
          "movie relocation crossed a stage, texture, or reserved slot");
}

// 首帧、暂停、跳转、换舞台和重开曲目均不应读取失效内容或反馈到同一张纹理。
static void StageMonitorFixture() {
  pipeline_detail::StageMonitor monitor;
  StageScene scene;
  scene.stage_monitor_image = 0;
  auto& image = scene.images.emplace_back();
  image.width = image.height = 256;
  for (int loop = 0; loop < 2; ++loop) {
    image.rom_texture_id = 1;
    Require(monitor.Select(1, 0) && monitor.read < 0,
            "monitor first frame not cleared");
    monitor.Bind(&scene);
    Require(monitor.AcquireWrite() == 0 && monitor.read == 0,
            "monitor prefill");
    Require(!monitor.Select(1, .016) && monitor.AcquireWrite() == 1 &&
                monitor.read == 0,
            "monitor read/write conflict");
    Require(!monitor.Select(1, .016) && monitor.AcquireWrite() == -1 &&
                monitor.read == 0,
            "paused monitor fed back");
    Require(!monitor.Select(1, .033) && monitor.AcquireWrite() == 0 &&
                monitor.read == 1,
            "monitor did not advance");
    Require(monitor.Select(1, .05, true) && monitor.read < 0,
            "single-step seek reused monitor");
    monitor.Bind(&scene);
    Require(monitor.AcquireWrite() == 0, "single-step monitor prefill");
    Require(monitor.Select(1, 12) && monitor.read < 0,
            "forward seek reused monitor");
    monitor.Bind(&scene);
    Require(
        monitor.AcquireWrite() == 0 && monitor.Select(1, 5) && monitor.read < 0,
        "backward seek reused monitor");
    Require(monitor.Select(2, 5) && monitor.read < 0, "monitor target change");
    monitor.Bind(&scene);
    Require(monitor.AcquireWrite() < 0,
            "monitor used a previous stage during preload");
    image.rom_texture_id = 2;
    image.width = 8192;
    monitor.Bind(&scene);
    Require(monitor.AcquireWrite() < 0, "oversized monitor accepted");
    image.width = 256;
    monitor.Bind(&scene);
    Require(monitor.AcquireWrite() == 0, "monitor target did not recover");
    Require(!monitor.Select(-1, 5) && monitor.read < 0, "monitor not released");
  }

  // 声明只提供候选，未引用的纹理和同名图片不能改变实际使用的材质。
  StageScene shared;
  for (int id : {17, 21, 21}) {
    auto& candidate = shared.images.emplace_back();
    candidate.rom_texture_id = id;
    candidate.name = "SAME_NAME";
    candidate.width = candidate.height = 256;
  }
  auto& batch = shared.batches.emplace_back();
  auto& material = batch.material;
  batch.image = 0;
  scene_detail::BindSharedMonitor(shared, {21});
  Require(shared.stage_monitor_image < 0 && material.frame_slot < 0,
          "unreferenced monitor selected");
  material.second_image = 1;
  material.opacity_image = 2;
  scene_detail::BindSharedMonitor(shared, {17, 21});
  Require(shared.stage_monitor_image < 0 && material.frame_slot < 0 &&
              material.second_frame_slot < 0 && material.opacity_frame_slot < 0,
          "ambiguous targets partially rebound");
  material.frame_slot = 5;
  material.second_frame_slot = SceneMaterial::kMovieFrameSlot;
  shared.images[2].cube = true;
  scene_detail::BindSharedMonitor(shared, {17, 21});
  Require(shared.stage_monitor_image < 0 && material.frame_slot == 5 &&
              material.second_frame_slot == SceneMaterial::kMovieFrameSlot,
          "scripted, movie, or cubemap target overridden");
  shared.images[2].cube = false;
  material.second_frame_slot = -1;
  scene_detail::BindSharedMonitor(shared, {17, 21});
  Require(shared.stage_monitor_image == 1 && material.frame_slot == 5 &&
              material.second_frame_slot == SceneMaterial::kStageMonitorSlot &&
              material.opacity_frame_slot == SceneMaterial::kStageMonitorSlot,
          "shared ROM texture in multiple slots");
}

// GPU 13163、35534 和 16824 在 MLAA 后写入 256×256 目标。最后一例的
// S09 表项为负，实际从材质读取 S03 声明的目标，直接定位不能依赖播放顺序。
static void StageMonitorTracks(const Rom& rom) {
  struct Sample {
    int id, texture;
    const char* stage;
    double time;
    bool shared = false;
  };

  for (const auto& s :
       {Sample{617, 46108, "STGPV617S02", 18.805269},
        Sample{271, 66918, "STGPV271S01", 13.132194},
        Sample{269, 66236, "STGPV269S09", 174.99734497070312, true}}) {
    const auto* source = rom.Find(s.id);
    const auto* stage = rom.FindStage(s.stage);
    Require(source && source->Choose() && source->frame_textures[5].empty(),
            "unexpected scripted monitor");
    const auto* chart = source->Choose();
    if (s.shared) {
      const auto normal = std::find_if(
          source->charts.begin(), source->charts.end(),
          [](const Chart& c) { return c.exists && c.label == "NORMAL"; });
      Require(normal != source->charts.end(), "missing monitor chart");
      chart = &*normal;
    }
    const auto song = source->ForChart(*chart);
    Require(stage && stage->monitor_texture_id == (s.shared ? -1 : s.texture) &&
                stage->movie_texture_id < 0,
            "stage_data monitor ID confused with movie");
    const auto timeline = ChartTimeline::Load(chart->path);
    Stages stages(rom, song, timeline);
    Require(stages.MonitorAt(s.time) == stage->monitor_texture_id &&
                stages.Cached() == 0,
            "monitor cut lookup");
    Require(stages.PrepareMonitorAt(s.time, true) == s.texture &&
                stages.MonitorAt(s.time) == s.texture && stages.name.empty() &&
                stages.Cached() == (s.shared ? 1u : 0u),
            "monitor preparation changed the stage or lost the target");
    const auto* frame = stages.Sample(s.time, true);
    Require(frame && stages.name == s.stage &&
                frame->scene.stage_monitor_image >= 0,
            "missing monitor texture");
    const auto& scene = frame->scene;
    const auto& image = scene.images.at(scene.stage_monitor_image);
    Require(image.width == 256 && image.height == 256 &&
                int(image.rom_texture_id) == s.texture,
            "monitor destination disagrees with GPU");
    int visible = 0;
    for (const auto& batch : scene.batches) {
      const auto& m = batch.material;
      for (const auto [slot, index] :
           {std::pair(m.frame_slot, batch.image),
            std::pair(m.second_frame_slot, m.second_image),
            std::pair(m.opacity_frame_slot, m.opacity_image)}) {
        const bool matches =
            index >= 0 &&
            int(scene.images.at(index).rom_texture_id) == s.texture;
        Require((slot == SceneMaterial::kStageMonitorSlot) == matches,
                "monitor assigned to wrong map");
        if (matches && !batch.transforms.empty())
          ++visible;
      }
    }
    Require(visible > 0, "monitor not visible at GPU time");
    if (s.shared) {
      // 顺播异步请求首帧沿用旧场景，下一帧即使时钟暂停也必须能接管结果。
      const auto next = std::find_if(
          timeline.fields.begin(), timeline.fields.end(),
          [&](const FieldCue& cue) {
            const auto it = song.fields.find(cue.index);
            return it != song.fields.end() && it->second == "STGPV269S04";
          });
      Require(next != timeline.fields.end(),
              "missing asynchronous monitor cut");
      const double time = next->time;
      Require(!stages.PrepareMonitorAt(time, false).has_value() &&
                  stages.Sample(time, false) == frame &&
                  stages.name == s.stage && frame->sampled_at == s.time,
              "pending monitor did not preserve previous scene");
      const auto other = stages.PrepareMonitorAt(time, true);
      Require(other.has_value() && stages.Sample(time, true) &&
                  stages.name == "STGPV269S04" &&
                  stages.MonitorAt(time) == *other,
              "paused monitor never collected the next stage");
    }
  }
}

static void CaptureFixtures(const Rom& rom) {
  for (int id : {243, 739}) {
    auto song = rom.Find(id);
    Require(song && song->Choose(), "capture chart missing");
    auto timeline = ChartTimeline::Load(song->Choose()->path);
    auto name = "STGPV" + std::to_string(id) + "S01";
    auto stage = rom.FindStage(name);
    Require(stage && stage->movie_texture_id == -1,
            "capture names must not select video textures");
    auto scene = StageScene::Load(rom, *song, name, &timeline);
    Require(scene.movie_image == -1, "capture stage assigned a movie target");
    int slots = 0;
    for (auto& b : scene.batches) {
      auto& m = b.material;
      for (auto [slot, index] :
           {std::pair(m.frame_slot, b.image),
            std::pair(m.second_frame_slot, m.second_image),
            std::pair(m.opacity_frame_slot, m.opacity_image)}) {
        if (slot < 0)
          continue;
        Require(slot < 6 && scene.images.at(index).name ==
                                song->frame_textures.at(slot),
                "capture assigned to the wrong material");
        slots |= 1 << slot;
      }
    }
    Require(slots == (id == 243 ? 15 : 33), "photo / monitor slot missing");
    if (id == 739) {
      auto cut = std::find_if(timeline.fields.begin(), timeline.fields.end(),
                              [](auto& c) { return c.index == 55; });
      Require(cut != timeline.fields.end(), "PV739 monitor cue");
      auto lead = [&](int frame) {
        scene.Sample(55, frame / 60., cut->time + frame / 60.);
        return std::any_of(
            scene.batches.begin(), scene.batches.end(), [](auto& batch) {
              return batch.name == "effchrpv739mik100_monitor01_000" &&
                     !batch.transforms.empty();
            });
      };
      Require(!lead(79) && lead(80) && !lead(79),
              "PV739 paired monitor visibility and seek");
      auto success = ChartTimeline::Load(song->Choose()->path, 2);
      for (int field : {112, 113}) {
        auto match = [field](auto& c) { return c.index == field; };
        Require(std::none_of(timeline.fields.begin(), timeline.fields.end(),
                             match) &&
                    std::any_of(success.fields.begin(), success.fields.end(),
                                match),
                "PV739 guest branch");
        for (auto& [slot, name] : song->field_auth.at(field))
          if (name.starts_with("EFFCHRPV739_"))
            Require(!rom.Auth(name),
                    "PV739 guest effect incorrectly mapped to a monitor");
      }
    }
  }
  auto song = rom.Find(219);
  Require(song && song->Choose(), "PV219 missing");
  auto timeline = ChartTimeline::Load(song->Choose()->path);
  auto scene = StageScene::Load(rom, *song, "STGPV219S01", &timeline);
  int count = 0;
  for (auto& b : scene.batches)
    if (b.material.name == "YSD018Z_rock_02_caustics_02") {
      Require(!b.alpha_test && !b.additive && !b.transparent,
              "PV219 force_opaque");
      ++count;
    }
  Require(count > 0, "PV219 material missing");
}

static void MovieFixtures(const Rom& rom) {
  struct Screen {
    int pv;
    const char* stage;
    int texture;
    const char* name;
    int width, height, field, mode, bindings;
  };

  for (auto screen : {Screen{604, "STGPV604S02", 40653,
                             "F_DIVA_STGPV604_HR_MOVIE", 2048, 2048, 34, 2, 2},
                      Screen{723, "STGPV723S01", 53836,
                             "F_DIVA_STGPV723_AM_MOVIE", 2048, 2048, 3, 2, 1},
                      Screen{255, "STGPV255S01", 63493, "F_DIVA_STGPV255_MOVIE",
                             1024, 512, 4, 1, 2},
                      Screen{627, "STGPV627S02", 51999, "F_DIVA_STGPV627_MOVIE",
                             2048, 1024, 13, 1, 2}}) {
    auto song = rom.Find(screen.pv);
    auto stage = rom.FindStage(screen.stage);
    Require(song && song->Choose() && stage &&
                stage->movie_texture_id == screen.texture,
            "incorrect stage movie target");
    auto timeline = ChartTimeline::Load(song->Choose()->path);
    auto scene = StageScene::Load(rom, *song, screen.stage, &timeline);
    Require(scene.movie_image >= 0 &&
                std::size_t(scene.movie_image) < scene.dynamic_start,
            "movie destination must be a static material image");
    const auto& image = scene.images.at(scene.movie_image);
    Require(image.name == screen.name &&
                image.rom_texture_id == std::uint32_t(screen.texture) &&
                image.width == screen.width && image.height == screen.height,
            "wrong movie viewport");
    auto cue =
        std::find_if(timeline.fields.begin(), timeline.fields.end(),
                     [&](auto& field) { return field.index == screen.field; });
    Require(cue != timeline.fields.end() &&
                song->fields.at(cue->index) == screen.stage,
            "missing movie field");
    const auto seconds = cue->time + .1;
    Require(timeline.MovieAt(seconds).second == screen.mode,
            "wrong movie display mode");
    scene.Sample(cue->index, .1, seconds);
    if (screen.pv == 604) {
      // At frame 3420 the phone fills the middle of the view. Skipping
      // camera_root's half turn would place it 315 units behind the eye.
      auto camera = CameraTrack::Load(rom.root, *song);
      auto cut = std::find_if(timeline.cameras.begin(), timeline.cameras.end(),
                              [&](auto& c) { return c.time == cue->time; });
      Require(cut != timeline.cameras.end(), "PV604 phone shot");
      auto view = camera.Sample(timeline, *cut, seconds);
      Require(view && std::abs(view->eye[0] + 157.985f) < .002f &&
                  std::abs(view->eye[2] + 160.f) < .002f &&
                  std::abs(view->target[0] + 158.093f) < .002f &&
                  std::abs(view->target[2] + 160.f) < .002f,
              "PV604 camera root rotation");
    }
    int count = 0;
    bool active = false;
    for (const auto& batch : scene.batches) {
      const auto& m = batch.material;
      for (auto [slot, index] :
           {std::pair(m.frame_slot, batch.image),
            std::pair(m.second_frame_slot, m.second_image),
            std::pair(m.opacity_frame_slot, m.opacity_image)}) {
        bool movie = index >= 0 && scene.images.at(index).rom_texture_id ==
                                       std::uint32_t(screen.texture);
        Require((slot == SceneMaterial::kMovieFrameSlot) == movie,
                "wrong stage video binding");
        if (!movie)
          continue;
        Require(scene.images.at(index).name == screen.name,
                "wrong stage movie texture ID");
        ++count;
      }
      if (m.frame_slot == SceneMaterial::kMovieFrameSlot &&
          !batch.transforms.empty()) {
        Require((m.opacity_frame_slot == SceneMaterial::kMovieFrameSlot) ==
                    (screen.bindings == 2),
                "wrong movie mask binding");
        active = true;
      }
    }
    Require(active && count == screen.bindings,
            "missing active movie material");
    std::cout << screen.stage << " movie " << image.width << "x" << image.height
              << " t=" << seconds << " mode=" << screen.mode
              << " bindings=" << count << '\n';
  }
}

// 需另装 X Song Pack。以实播相邻拍的局部帧和步长核对回绕，避免用脚本秒数
// 反推原版的显示节奏。场次 115 的屏幕则按 DSC 音轨时钟检查，与图案循环无关。
static void Pv800Screens(const Rom& rom) {
  const auto* source = rom.Find(800);
  const auto* chart = source ? source->Choose("HARD", 0) : nullptr;
  Require(chart && source->mod_definition && source->HasMovie(),
          "Missing X Song Pack PV800 HARD or movie");
  auto song = source->ForChart(*chart);
  auto tl = ChartTimeline::Load(chart->path, 1, song.edit);
  auto scene = StageScene::Load(rom, song, song.fields.at(31), &tl);
  StageClock clock;
  clock.Advance(tl, 14.7);
  clock.Advance(tl, 36.705409, 118.946434f);
  auto sample = [&](double time, float step, std::string_view mob,
                    float glow_u, float panel_v) {
    clock.Advance(tl, time, step);
    scene.Sample(31, time, time, &clock);
    bool crowd = false, screen = false, glow = false, panel = false;
    for (const auto& b : scene.batches) {
      if (b.image < 0 || b.surfaces.empty())
        continue;
      const auto& surface = b.surfaces.front();
      const auto& base = scene.images.at(b.image);
      const auto& selected =
          surface.image < 0 ? base : scene.images.at(surface.image);
      if (base.name == "F_DIVA_STGPV800_OK_MOB_A_000")
        crowd = selected.name == mob;
      if (base.name == "F_DIVA_STGPV800_C_MONITOR_000")
        screen = selected.name == "F_DIVA_STGPV800_C_MONITOR_030";
      if (base.name == "F_DIVA_STGPV800_SS_GLOW_COL")
        glow = std::abs(surface.uv[2] - glow_u) < .00001f;
      if (base.name == "F_DIVA_STGPV800_SS_HAKKOU01_COL")
        panel = std::abs(surface.uv[5] - panel_v) < .00001f;
    }
    Require(crowd && screen && glow && panel, "PV800 pattern/UV wrap");
  };
  sample(36.722906, 1.04784f, "F_DIVA_STGPV800_OK_MOB_A_029", -.50206816f,
         -2.0082726f);
  sample(36.738811, .95730f, "F_DIVA_STGPV800_OK_MOB_A_000", -.50607353f,
         -2.0242941f);
  const auto [seconds, display] = tl.MovieAt(170.);
  Require(display == 2 && std::abs(seconds - 24.86667) < .00001 &&
              song.GetVideoLayer(display) == VideoLayer::kTextureOnly,
          "PV800 texture-only movie clock");
  scene.Sample(115, 170., 170.);
  Require(scene.movie_image >= 0 &&
              scene.images.at(scene.movie_image).name ==
                  "F_DIVA_STGPV800_AM_FB04",
          "PV800 FB04 target");
  int bound = 0, visible = 0;
  for (const auto& b : scene.batches) {
    if (b.material.frame_slot != SceneMaterial::kMovieFrameSlot)
      continue;
    Require(b.image >= 0 && scene.images.at(b.image).rom_texture_id == 572103,
            "PV800 movie leaked onto another screen");
    ++bound;
    if (!b.transforms.empty())
      ++visible;
  }
  Require(bound == 4 && visible == 2, "PV800 visible FB04 instances");
  // 眼点与目标来自同一实播的机位表。纵向视场角独立按 CAMPV800_BASE
  // 的 10191–10211 帧水平视角 Hermite 曲线和 1.76471 宽高比换算。
  auto cameras = CameraTrack::Load(rom.root, song);
  auto check_view = [&](double time, float y, float x, float fov) {
    const auto view = ResolveCamera(tl, cameras, time, false);
    Require(std::abs(view.eye.x + 5.240549f) < .0001f &&
                std::abs(view.eye.y - y) < .0001f &&
                std::abs(view.eye.z - 10.37789f) < .0001f &&
                std::abs(view.target.x - x) < .0001f &&
                std::abs(view.fov - fov) < .00002f,
            "PV800 movie camera position or zoom");
  };
  check_view(169.993416, .8300994f, -3.9764056f, .431305f);
  check_view(170.017347, .8302454f, -3.9885864f, .406077f);
  std::cout << "PV800 pattern 29 -> 0, movie=" << seconds << "s bound="
            << bound << " visible=" << visible << " zoom OK\n";
}

// 按原版 cb2[22:23] 校验主图 UV。先在相同网格上检查 ROM 静态矩阵，
// 再取不同时间的 A3DA，确保没有重复相乘或沿用上个实例。
static void StageUvTracks(const Rom& rom) {
  auto check = [](const StageScene& scene, std::string_view name,
                  const std::array<float, 6>& expected) {
    const auto it =
        std::find_if(scene.batches.begin(), scene.batches.end(),
                     [name](const SceneBatch& b) {
                       return b.name == name && !b.transforms.empty();
                     });
    Require(it != scene.batches.end() && !it->surfaces.empty() &&
                it->surfaces.size() == it->transforms.size(),
            "missing stage texture transform");
    const auto& uv = it->surfaces.front().uv;
    for (size_t i = 0; i < uv.size(); ++i)
      Require(std::abs(uv[i] - expected[i]) < .001f,
              "incorrect stage UV matrix");
  };
  {
    const auto raw = StageScene::Load(rom.root / "objset/stgpv269s03.farc");
    check(raw, "stgpv269s03_gnd", {8, 0, 0, 0, 8, 0});
    check(raw, "stgpv269s03_tvfilter12", {32, 0, 0, 0, 8, 0});
  }
  // PV413 近景场景同时含静态 U 平移和单位矩阵，平移在每行的第四项。
  {
    const auto raw = StageScene::Load(rom.root / "objset/stgd2ns068.farc");
    const auto found = std::any_of(
        raw.batches.begin(), raw.batches.end(), [](const SceneBatch& batch) {
          return batch.name == "stgd2ns068_gnd" && !batch.surfaces.empty() &&
                 batch.surfaces.front().uv ==
                     std::array<float, 6>{1, 0, 6, 0, 1, 0};
        });
    Require(found, "missing static U offset");
  }
  const auto* source = rom.Find(269);
  Require(source != nullptr, "stage UV fixture missing");
  const auto chart = std::find_if(
      source->charts.begin(), source->charts.end(),
      [](const Chart& c) { return c.exists && c.label == "NORMAL"; });
  Require(chart != source->charts.end(), "stage UV chart missing");
  const auto song = source->ForChart(*chart);
  const auto timeline = ChartTimeline::Load(chart->path);
  Stages stages(rom, song, timeline);
  auto sample = [&](double seconds, float du, float dv) {
    const auto* frame = stages.Sample(seconds, true);
    Require(frame, "stage UV sample missing");
    check(frame->scene, "stgpv269s03_gnd", {8, 0, 0, 0, 8, 0});
    check(frame->scene, "stgpv269s03_tvfilter12", {32, 0, -31, 0, 8, -7});
    check(frame->scene, "stgpv269s03_tvmoji12", {1, 0, du, 0, 1, dv});
  };
  sample(140.01087951660156, -28.1218f, -28.5f);
  sample(147.9811553955078, -29.7896f, -30.f);
  sample(140.01087951660156, -28.1218f, -28.5f);
}

// 只用主视口跨过事件的第一拍。首拍、重复取景、重播和重置不能虚构历史。
static void StageClockFixture() {
  ChartTimeline timeline;
  timeline.fields = {{1., 1}, {2., 2}, {2., 3}, {2.01, 4}, {3., 5}};
  StageClock clock;
  clock.Advance(timeline, 1.8);
  Require(clock.Start(1., 1.8) == 1., "seek invented a start time");
  clock.Advance(timeline, 2.04);
  clock.Advance(timeline, 2.04);
  Require(clock.Start(2., 2.04) == 2.04 && clock.Start(2.01, 2.04) == 2.04,
          "batched field dispatch did not start at zero");
  Require(clock.Start(2., 2.02) == 2., "history read a future observation");
  clock.Advance(timeline, 3.2);
  Require(clock.Start(2., 3.2) == 2.04 && clock.Start(3., 3.2) == 3.2,
          "second field replaced another start");
  clock.Reset();
  clock.Advance(timeline, 3.2);
  Require(clock.Start(2., 3.2) == 2., "same-time seek retained offsets");
  clock.Advance(timeline, 1.9);
  clock.Advance(timeline, 2.06);
  Require(clock.Start(2., 2.06) == 2.06, "replay retained a stale observation");
  clock.Advance(timeline, 2.16, 3.f);
  clock.Advance(timeline, 2.16, 3.f);
  Require(std::abs(2.16 - clock.Start(2., 2.16) - .05) < 1e-8,
          "measured step repeated or substituted with script seconds");
}

// 用不等间隔的派发帧验证同一 UID 的上限、回绕、离场重入和跳转。
// 时间原点有意放在音乐前，且同一场号重复，避免用场号或相对曲时算上限。
static void StageLoopFixture() {
  ChartTimeline tl;
  tl.music_start = .5;
  tl.end_time = 8.;
  tl.fields = {{-.5, 1}, {2.5, 1}, {3.6, 2}, {4., 3}, {5., 1}};
  StageLoop track;
  track.Bind(tl, {{1, -1}, {2, -1}}, "SET_LOOP_A", 240.);
  StageClock clock;
  auto sample = [&](double t, float m, double origin = -.5) {
    clock.Advance(tl, t, m);
    return track.Frame(clock, origin, t).value_or(-1.);
  };
  Require(sample(-.5, 1.f) == 0, "loop did not start on dispatch");
  Require(sample(2.47, 178.256409f) > 178., "discarded a measured tick");
  Require(sample(2.489, 1.08132f) == 179., "missed UID upper frame");
  Require(sample(2.51, 1.125f) == 180.125 && sample(2.51, 1.125f) == 180.125,
          "continued loop recovered the clipped time or stepped twice");
  Require(sample(3.51, 61.f) == 1.125, "loop failed after field repeat");
  Require(!track.Frame(clock, -.5, 2.48), "monitor rewound playback cursor");
  Require(sample(3.61, 5.f) == 6.125, "lost cursor on history read");
  clock.Advance(tl, 4.1);
  clock.Advance(tl, 5.02, 1.f);
  Require(sample(5.04, .75f, 5.) == .75, "reentry inherited stale phase");
  clock.Reset();
  Require(std::abs(sample(5.04, 1.f, 5.) - 2.4) < 1e-5,
          "seek dropped the partial final frame");
  Require(std::abs(sample(5.05, .25f, 5.) - 2.65) < 1e-5,
          "resumed loop ignored measured time after seek");
  clock.Reset();
  Require(std::abs(sample(2.47, 1.f) - 178.2) < 1e-5 &&
              sample(2.489, 1.1f) == 179. && sample(2.51, 1.125f) == 180.125,
          "seek disabled subsequent field limits");
  // 舞台可能在进入场次后才装入缓存，新图层必须复现同一段进度。
  StageLoop reloaded;
  reloaded.Bind(tl, {{1, -1}, {2, -1}}, "SET_LOOP_A", 240.);
  Require(reloaded.Frame(clock, -.5, 2.51) == 180.125,
          "reloaded stage lost phase after seek");
  Require(sample(-.5, 1.f) == 0. && sample(-.48, 1.25f) == 1.25,
          "replay reused a previous integration");
  track.Bind(tl, {{1, -1}}, "SET_NOLOOP_A", 240.);
  Require(!track.Frame(clock, -.5, -.48), "ordinary UID used loop caps");
  track.Bind(tl, {{1, -2}}, "SET_LOOP_A", 240.);
  Require(!track.Frame(clock, -.5, -.48), "explicit mode was reinterpreted");
}

// 交互定位使用本局观测，不把拖动滑块当作顺播；缓存重建和重复定位结果一致。
static void StageSeekFixture() {
  ChartTimeline tl;
  tl.end_time = 2.;
  tl.fields = {{0., 1}, {.051, 1}, {.22, 2}, {.315, 1}};
  StageClock clock;
  StageLoop track;
  auto bind = [&] { track.Bind(tl, {{1, -1}}, "STG_LOOP_A", 12.); };
  bind();
  auto sample = [&](double t, float m) {
    clock.Advance(tl, t, m);
    return track.Frame(clock, t < .315 ? 0. : .315, t).value_or(-1.);
  };
  auto seek = [&](double t) {
    clock.Seek();
    return sample(t, 99.f);
  };
  Require(sample(0., 1.f) == 0. && sample(.049, 2.8f) == 2.,
          "loop cap not applied before first repeat");
  const double before = sample(.055, 1.2f);
  const double after = sample(.08, .6f);
  Require(std::abs(before - 3.2) < 1e-6 && std::abs(after - 3.8) < 1e-6,
          "unexpected sequential phase");
  Require(seek(.055) == before && seek(.08) == after && seek(.08) == after,
          "seeking discarded the observed clock");
  bind();
  Require(sample(.08, 1.f) == after && !track.Frame(clock, 0., .055),
          "cache reload or historical monitor changed seek result");
  // 补齐的 .05 秒仍在旧场，限值 2 继续生效，只有末尾 .002 秒可以推进。
  Require(std::abs(seek(.052) - 2.12) < 1e-6 && seek(.049) == 2.,
          "intermediate seek used a future sample");
  // 改写重叠段内实际走过的拍子，开头的历史仍然有效。
  Require(seek(.055) == before, "observed boundary was not retained");
  const double edited = sample(.06, .25f);
  Require(std::abs(edited - 3.45) < 1e-6 && seek(.06) == edited &&
              seek(.055) == before && seek(.049) == 2.,
          "overlapping playback invalidated the wrong interval");
  // 直接定位时重放 60 Hz 派发，0.05 秒已在旧场达到第 2 帧上限。
  clock.Reset();
  Require(std::abs(sample(.065, 7.f) - 2.9) < 1e-6,
          "cold seek skipped the cap at the previous fixed tick");
  Require(
      seek(.315) == 0. && seek(.316) == 0. && std::abs(seek(.32) - .2) < 1e-6,
      "fractional cue did not start at first dispatch");

  // 实际鉴赏时钟以 MUSIC_PLAY 为零。即使脚本起点不在格点上也不能偏移派发。
  tl.music_start = .007;
  bind();
  clock.Reset();
  Require(std::abs(sample(.32, 1.f) - .2) < 1e-6,
          "post-music seek used the wrong fixed grid");
  Require(sample(.33, .4f) > .59 && std::abs(seek(.33) - .6) < 1e-6,
          "resume after a cold seek did not archive the initial anchor");
}

// 原版两帧间有四次 CHANGE_FIELD。只用第一组墙体反推起播时刻，
// 第二组碎石独立检查保留句柄的相位。以同秒重定位验证缓存失效。
static void StageDispatchTracks(const Rom& rom) {
  const auto* source = rom.Find(272);
  Require(source && source->Choose(), "missing stage dispatch fixture");
  const auto song = source->ForChart(*source->Choose());
  const auto timeline = ChartTimeline::Load(source->Choose()->path);
  Stages stage(rom, song, timeline);
  auto depth = [&](double time, std::string_view name) {
    stage.AdvancePlayback(time);
    auto* frame = stage.Sample(time, true);
    Require(frame != nullptr, "missing scheduled stage");
    for (auto& batch : frame->scene.batches)
      if (batch.name == name && !batch.transforms.empty())
        return batch.transforms.front()[14];
    throw std::runtime_error("missing movement in stage dispatch fixture");
  };
  stage.AdvancePlayback(11.);
  stage.AdvancePlayback(11.01666 + 1.073106 / 60.);
  constexpr auto debris = "stgpv272s02_gareksa90";
  Require(std::abs(depth(13.865877, "stgpv272s02_bknkabe130") - 17.979368f) <
              .0001f,
          "A3DA did not start at dispatch");
  const float continued = depth(16.94976, debris);
  Require(std::abs(continued - 24.177193f) < .00015f,
          "A3DA did not retain phase over intervening fields");
  stage.ResetPlayback();
  Require(std::abs(depth(16.94976, debris) - continued) > .001f,
          "same-frame seek retained the continuous transform");
}

// 原版 GPU 在 100 秒提交箱体，140 和 148 秒不再提交。两个动画共享起点和
// -1 请求，只有短层在重新入场前播完。跳转顺序不应改变排程结果。
static void LayerReentry(const Rom& rom) {
  const auto* source = rom.Find(269);
  Require(source != nullptr, "PV269 layer fixture missing");
  const auto chart = std::find_if(
      source->charts.begin(), source->charts.end(),
      [](const Chart& c) { return c.exists && c.label == "NORMAL"; });
  Require(chart != source->charts.end(), "PV269 NORMAL missing");
  const auto song = source->ForChart(*chart);
  const auto timeline = ChartTimeline::Load(chart->path);
  auto visible = [](const StageScene& scene, std::string_view prefix) {
    return std::any_of(scene.batches.begin(), scene.batches.end(),
                       [prefix](const SceneBatch& batch) {
                         return !batch.transforms.empty() &&
                                a3da::Upper(batch.name).starts_with(prefix);
                       });
  };
  constexpr auto boxes = "STGPV269S04_BOXA_ARROW";
  // 乐器文件只有 71 帧，场次 4 在第 66 帧撤下它们，场次 19 才再次列出。
  // 这些是恒定变换的布景，不能因场次间隔超过文件长度而一同消失。
  {
    const auto* props = rom.Find(605);
    Require(props && props->Choose(), "PV605 static props missing");
    const auto cues = ChartTimeline::Load(props->Choose()->path);
    Stages stages(rom, *props, cues);
    const auto* frame = stages.Sample(36.3, true);
    Require(frame && visible(frame->scene, "STGPV605S02_EFF_HORN"),
            "static props lost after reentry");
  }
  {
    Stages stages(rom, song, timeline);
    auto check = [&](double seconds, bool expected) {
      const auto* frame = stages.Sample(seconds, true);
      Require(frame && visible(frame->scene, boxes) == expected,
              "interrupted A3DA layer has incorrect draw state");
      if (!expected)
        Require(visible(frame->scene, "STGPV269S03"),
                "unexpired A3DA layer lost on reentry");
    };
    check(100, true);
    check(132.94, false);
    check(140.01088, false);
    check(147.981, false);
    check(96, true);
  }

  // 在独立时间轴重排原有场次。恢复时请求最后有效帧 6542，后续连续场次
  // 可保持末姿。再次离场后能恢复已显示的末姿。
  ChartTimeline control;
  control.fields = {{0, 1},       {108, 63}, {109.03333, 73}, {110, 74},
                    {111, 63},    {112, 75}, {113, 1},        {222.03333, 63},
                    {222.05, 73}, {223, 1},  {332.05, 63},    {332.05, 74}};
  auto scene = StageScene::Load(rom, song, song.fields.at(1), &control);
  scene.Sample(73, 0, 109.03333);
  Require(visible(scene, boxes), "last valid frame rejected on reentry");
  scene.Sample(74, 0, 110);
  Require(visible(scene, boxes), "continuous A3DA lost terminal pose");
  scene.Sample(75, 0, 112);
  Require(visible(scene, boxes), "held A3DA pose lost on reentry");
  // 第二次恰在末帧起点撤下，重入时请求 6543，已无可恢复的姿态。
  scene.Sample(73, 0, 222.05);
  Require(!visible(scene, boxes), "expired A3DA returned on reentry");
  scene.Sample(1, 0, 223);
  Require(visible(scene, boxes), "explicit A3DA restart remained hidden");
  scene.Sample(74, 0, 332.05);
  Require(visible(scene, boxes), "simultaneous fields interrupted A3DA");
}

static void TerminalCamera(const Rom& rom) {
  auto song = rom.Find(214);
  Require(song && song->Choose(), "PV214 missing");
  auto track = CameraTrack::Load(rom.root, *song);
  auto last = track.Sample(91, 300);
  auto base = track.Sample(1, 11096);
  Require(last && base && !track.Sample(92, 0) &&
              std::abs(last->fov - .513101f) < .00001f &&
              std::abs(last->fov - base->fov) > .1f,
          "PV214 raw missing camera and distinct authored lenses");
  for (const auto& chart : song->charts)
    if (chart.exists)
      for (int branch : {1, 2}) {
        auto tl = ChartTimeline::Load(chart.path, branch);
        Require(tl.cameras.size() >= 2 && tl.cameras.back().index == 92,
                "PV214 last shot");
        const auto cue = tl.cameras.back();
        auto& previous = tl.cameras[tl.cameras.size() - 2];
        Require(previous.index == 91 &&
                    std::abs(cue.time - previous.time - 2) < .0001,
                "PV214 cut timing");
        for (int i = 120; i <= 304; ++i) {
          auto view = track.Sample(tl, cue, previous.time + i / 60.);
          auto original = track.Sample(91, std::min(i, 300));
          Require(view && original && view->eye == original->eye &&
                      view->target == original->target &&
                      view->roll == original->roll &&
                      view->fov == original->fov,
                  "PV214 terminal continuation");
        }
        previous.time -= .5;
        Require(!track.Sample(tl, cue, cue.time),
                "mismatched BASE must not continue");
        previous.time += .5;
        tl.cameras.push_back({cue.time + 1, 1, cue.offset + 1, 0});
        Require(!track.Sample(tl, cue, cue.time),
                "nonterminal gap must not continue");
      }
}

// 预处理只消费静态纹理。动画槽保留原始内容，取消时不能把半成品交给后续上传器。
static void StageMaterialFixture() {
  StageScene scene;
  scene.images = {
      {2, 1, {0, 0, 0, 255, 100, 120, 140, 255}}, {1, 1, {1, 2, 3, 4}, 7}, {}};
  const auto before = scene.images;
  std::atomic_bool stop{true};
  bool cancelled = false;
  try {
    (void)material::PrepareMips(scene, stop);
  } catch (const std::runtime_error&) {
    cancelled = true;
  }
  Require(cancelled && scene.images[0].rgba == before[0].rgba,
          "cancelled stage material consumed input");
  stop = false;
  auto mips = material::PrepareMips(scene, stop);
  Require(mips.size() == 3 && mips[0].size() == 12 && mips[0][8] == 50 &&
              mips[0][10] == 70 && scene.images[0].rgba.empty(),
          "static stage mip ownership");
  Require(mips[1].empty() && scene.images[1].revision == 7 &&
              scene.images[1].rgba == before[1].rgba && mips[2].empty(),
          "dynamic stage texture was consumed");
  constexpr std::int64_t mi_b = 1 << 20;
  Require(Stages::BudgetFor(0, 0) == 512 * mi_b &&
              Stages::BudgetFor(4096 * mi_b, -1) == 512 * mi_b,
          "unknown stage memory budget");
  Require(Stages::BudgetFor(1024 * mi_b, 768 * mi_b) == 64 * mi_b &&
              Stages::BudgetFor(1024 * mi_b, 1024 * mi_b) == 0 &&
              Stages::BudgetFor(1024 * mi_b, 2048 * mi_b) == 0 &&
              Stages::BudgetFor(8192 * mi_b, 1024 * mi_b) == 1024 * mi_b,
          "stage memory budget clamp");
}

// 预取不应改变当前帧。检查重复轮询、A→B 期间跳到另一个 A→C，以及无法同时驻留的场次。
static void StageStreaming(const Rom& rom) {
  auto song = rom.Find(1);
  Require(song && song->Choose(), "PV001 streaming fixture missing");
  auto tl = ChartTimeline::Load(song->Choose()->path);
  StageFrame* next{};
  Stages stages(rom, *song, tl);
  auto first = stages.Sample(0, true);
  Require(first && stages.name == "STGPV001S01" && stages.Cached() == 1,
          "initial streaming stage");
  // 已取消的同步请求不能修改当前入口或被记录成损坏包。可选资源也不能吞掉取消异常。
  const std::atomic_bool stop{true};
  bool interrupted = false;
  try {
    (void)stages.Sample(13, true, &stop);
  } catch (const LoadCancelled&) {
    interrupted = true;
  }
  Require(interrupted && stages.error.empty() && stages.name == "STGPV001S01" &&
              stages.Cached() == 1,
          "cancelled stage seek modified residency");
  interrupted = false;
  try {
    (void)StageScene::Load(rom, *song, "STGPV001S02", &tl, nullptr, &stop);
  } catch (const LoadCancelled&) {
    interrupted = true;
  }
  Require(interrupted, "stage asset reader ignored cancellation");
  stages.Stream(768u << 20);
  stages.Stream(0);
  Require(stages.Budget() == (768u << 20),
          "streaming stage budget changed during playback");
  Require(stages.Prefetch(0, next, true, true) && !next && stages.Cached() == 1,
          "opening prefetch exceeded five seconds");
  // 不假定后台线程是否已完成。等待时必须得到新目标，不能把旧任务完成当成新目标就绪。
  if (!stages.Prefetch(0, next))
    Require(!next, "unfinished prefetch published a stage");
  Require(stages.Sample(77, true) == first, "seek to cached A");
  Require(stages.Prefetch(77, next, true, true) && next && !next->gpu &&
              !next->upload && std::isnan(next->sampled_at),
          "stale B request consumed C prefetch");
  Require(stages.name == "STGPV001S01" && first->sampled_at == 77 &&
              next->mips.size() == next->scene.images.size(),
          "prefetch activated C before its cut");
  std::size_t prepared = 0;
  for (std::size_t i = 0; i < next->mips.size(); ++i) {
    if (next->mips[i].empty())
      continue;
    Require(next->scene.images[i].rgba.empty(),
            "prefetch retained static RGBA");
    prepared += next->mips[i].size();
  }
  auto bytes = stages.Bytes();
  auto pending = next;
  Require(prepared && prepared <= bytes && stages.Prefetch(77, next) &&
              pending == next && stages.Bytes() == bytes,
          "duplicate stage prefetch");
  Require(stages.Sample(79, true) == next && stages.name == "STGPV001S03" &&
              stages.Bytes() == bytes,
          "stage prefetch ownership changed on activation");
  Require(
      stages.Prefetch(0, next, false, true) && !next && stages.Bytes() == bytes,
      "stale stage time evicted the visible stage");

  // B 可能已在 A→C 的跳转中被取消。回到 A 后必须还能重新预取并激活 B。
  Require(stages.Sample(0, true) == first &&
              stages.Prefetch(0, next, false, true) && next &&
              stages.Sample(13, true) == next && stages.name == "STGPV001S02" &&
              stages.error.empty(),
          "cancelled stage could not be requested again");

  // 比一个包还小的预算仍保留当前画面。下一包只在切到它时接管，反向跳转后还能重新载入。
  Stages tight(rom, *song, tl);
  tight.Stream(1);
  auto a = tight.Sample(0, true);
  auto cost = tight.Bytes();
  Require(a && tight.Budget() == 1 && cost > tight.Budget(),
          "tiny stage budget");
  Require(tight.Prefetch(0, next, false, true) && !next &&
              tight.Cached() == 1 && tight.Bytes() == cost &&
              a->sampled_at == 0,
          "oversized stage evicted current scene during prefetch");
  auto b = tight.Sample(13, true);
  Require(b && !b->mips.empty() && tight.name == "STGPV001S02" &&
              tight.Cached() == 1,
          "deferred stage was not adopted");
  Require(tight.Sample(0, true) && tight.name == "STGPV001S01" &&
              tight.Cached() == 1 && tight.Bytes() == cost,
          "stage residency leaked across seek");
}

// 只在临时副本中写入损坏包。预取失败不改变现有画面，手动定位可在文件修复后重试。
static void DamagedStage(const Rom& source) {
  const auto first = source.StagePath("STGPV001S01"),
             second = source.StagePath("STGPV001S02");
  Require(!first.empty() && !second.empty() && first != second,
          "stage fixture archives");
  Rom rom = source;
  auto unique = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  rom.root = fs::temp_directory_path() / ("AnyDIVA-stage-" + unique);
  auto dir = rom.root / "objset";
  Require(fs::create_directory(rom.root) && fs::create_directory(dir),
          "stage fixture directory");
  auto good = dir / first.filename(), bad = dir / second.filename();
  fs::copy_file(first, good);
  {
    std::ofstream out(bad, std::ios::binary);
    out << "bad stage";
    Require(bool(out), "write invalid stage fixture");
  }
  {
    Song song;
    song.id = 1;
    song.fields = {{0, "STGPV001S01"}, {1, "STGPV001S02"}};
    ChartTimeline tl;
    tl.fields = {{0, 0}, {1, 1}};
    Stages stages(rom, song, tl);
    stages.Stream(64u << 20);
    auto visible = stages.Sample(0, true);
    auto cost = stages.Bytes();
    StageFrame* next{};
    Require(visible && stages.Prefetch(0, next, true, true) && !next &&
                stages.error.empty() && stages.Bytes() == cost &&
                stages.Cached() == 1,
            "bad stage poisoned visible scene");
    Require(!stages.Sample(1, true) && !stages.error.empty(),
            "damaged stage seek silently substituted scene");
    Require(stages.Sample(1.1, false) == visible && visible->sampled_at == 0 &&
                stages.name == "STGPV001S01" && !stages.error.empty(),
            "bad stage advanced fallback clock");
    {
      std::ifstream src(second, std::ios::binary);
      std::ofstream out(bad, std::ios::binary | std::ios::trunc);
      out << src.rdbuf();
      Require(bool(out), "restore stage fixture");
    }
    Require(stages.Sample(1.2, true) && stages.error.empty() &&
                stages.name == "STGPV001S02" && stages.Cached() == 2,
            "repaired stage remained blocked");
  }
  fs::remove(bad);
  fs::remove(good);
  fs::remove(dir);
  fs::remove(rom.root);
}

// PV272 的原舞台与 CLONE1 共用归档。切场和倒跳都要更新可见名称，不重载网格。
static void StageAliases(const Rom& rom) {
  const auto* source = rom.Find(272);
  Require(source, "PV272 missing");
  Song song;
  song.id = source->id;
  const auto& clone = source->fields.at(1);
  const auto& original = source->fields.at(78);
  Require(clone != original && !rom.StagePath(clone).empty() &&
              rom.StagePath(clone) == rom.StagePath(original),
          "PV272 shared stage fixture");
  song.fields = {{1, clone}, {78, original}, {80, clone}};
  ChartTimeline timeline;
  timeline.fields = {{0, 1}, {1, 78}, {2, 79}, {3, 80}};
  Stages stages(rom, song, timeline);
  auto* first = stages.Sample(0, true);
  Require(first && stages.name == clone && stages.Cached() == 1,
          "Wrong initial stage alias");
  auto check = [&](double t, const std::string& expected) {
    Require(stages.Sample(t, true) == first && stages.Cached() == 1 &&
                stages.name == expected,
            "Shared archive replaced the active stage name");
  };
  check(1, original);
  check(2, original);  // 空场次继承最近的实际舞台。
  check(3, clone);
  check(1, original);
  check(0, clone);
}

static void MissingStage(const Rom& rom) {
  auto song = rom.Find(736);
  Require(song && song->Choose(), "PV736 missing");
  auto owner = rom.Owner("STGPV736S02_EFF_BAR");
  Require(owner && owner->archive == "stgpv736s02.farc" &&
              rom.StagePath("STGPV736S02").empty(),
          "PV736 unavailable stage must not be aliased");
  auto timeline = ChartTimeline::Load(song->Choose()->path);
  Stages stages(rom, *song, timeline);
  int calls = 0;
  for (const auto& cue : timeline.fields) {
    auto it = song->fields.find(cue.index);
    if (it == song->fields.end() || it->second != "STGPV736S02")
      continue;
    auto frame = stages.Sample(cue.time + .01, true);
    Require(frame && stages.name == "STGPV736S01" &&
                std::any_of(frame->scene.batches.begin(),
                            frame->scene.batches.end(),
                            [](auto& b) { return !b.transforms.empty(); }),
            "PV736 keep readable stage");
    ++calls;
  }
  Require(calls == 39 && stages.Cached() == 1, "PV736 missing stage calls");
}

// Exercise a small authored shot without a ROM installation.
static void CameraFixture() {
  const std::string member = "CAMPV001_BASE.a3da";
  const std::string shot =
      "#A3DA__________\n"
      "camera_root.0.view_point.aspect=2\n"
      "camera_root.0.view_point.fov_is_horizontal=1\n"
      "camera_root.0.view_point.fov.type=1\n"
      "camera_root.0.view_point.fov.value=1.57079633\n"
      "camera_root.0.view_point.trans.x.type=2\n"
      "camera_root.0.view_point.trans.x.raw_data_key_type=1\n"
      "camera_root.0.view_point.trans.x.raw_data.value_list=0,3,10,7,11,100,\n"
      "camera_root.0.view_point.trans.x.raw_data.value_list_size=6\n"
      "camera_root.0.interest.trans.z.type=1\n"
      "camera_root.0.interest.trans.z.value=3\n"
      "camera_root.0.rot.y.type=2\n"
      "camera_root.0.rot.y.key.length=2\n"
      "camera_root.0.rot.y.key.0.data=(11,0)\n"
      "camera_root.0.rot.y.key.1.data=(12,1.57079633)\n"
      "camera_root.0.scale.x.type=2\n"
      "camera_root.0.scale.x.key.length=2\n"
      "camera_root.0.scale.x.key.0.data=(11,1)\n"
      "camera_root.0.scale.x.key.1.data=(12,2)\n"
      "camera_root.0.trans.z.type=3\n"
      "camera_root.0.trans.z.key.length=2\n"
      "camera_root.0.trans.z.key.0.data=(0,0,0,1)\n"
      "camera_root.0.trans.z.key.1.data=(10,10,0,0)\n"
      "dof.rot.z.type=1\n"
      "dof.rot.z.value=1\n"
      "dof.trans.z.type=1\n"
      "dof.trans.z.value=-185\n";
  auto unique = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  auto folder = fs::temp_directory_path() / ("AnyDIVA-camera-" + unique);
  Require(fs::create_directory(folder), "fixture directory");
  fs::create_directory(folder / "auth_3d");
  auto file = folder / "auth_3d/CAMPV001.farc";
  {
    std::ofstream out(file, std::ios::binary);
    auto big = [&](std::size_t value) {
      for (int n = 3; n >= 0; --n)
        out.put(char((value >> (8 * n)) & 255));
    };
    out << "FArc";
    big(13 + member.size());
    big(1);
    out << member;
    out.put(0);
    big(21 + member.size());
    big(shot.size());
    out << shot;
    Require(out.good(), "fixture not written");
  }
  auto track = CameraTrack::Load(folder, 1);
  Rom rom;
  rom.root = folder;
  Song song;
  song.id = 1;
  ChartTimeline timeline;
  timeline.cameras = {{0, 1, 0, 0}};
  timeline.fields = {{.2, 1}};
  RenderParamTrack params(rom, song, timeline);
  fs::remove(file);
  fs::remove(folder / "auth_3d");
  fs::remove(folder);
  auto frame = track.Sample(1, 5);
  Require(frame && frame->eye[0] == 5 && frame->eye[2] == 6.25f &&
              frame->target[2] == 9.25f,
          "curve sample");
  Require(std::abs(frame->fov - .9272952f) < 1.e-6f, "horizontal FOV");
  Require(track.Sample(1, 10.5, 11)->eye[0] == 7 &&
              track.Sample(1, 11)->eye[0] == 100,
          "cut boundary");
  auto rotated = track.Sample(timeline, timeline.cameras.front(), .2);
  Require(
      rotated && std::abs(rotated->eye[0]) < .0001f &&
          std::abs(rotated->eye[2] + 190) < .0001f &&
          std::abs(rotated->target[0] - 3) < .0001f &&
          std::abs(rotated->target[2] - 10) < .0001f,
      "camera points must inherit scale, rotation and translation in order");
  Require(std::abs(params.Sample("", .2).dof_distance - 5) < .0001f,
          "camera focus needs world-space eye");
  Require(track.Sample(timeline, timeline.cameras.front(), 11.5 / 60)->eye[0] ==
                  100 &&
              std::abs(params.Sample("", 11.5 / 60).dof_distance -
                       std::hypot(100.f, 195.f)) < .0001f,
          "camera root and focus must hold at the same cut");
  Require(!track.Sample(1, std::numeric_limits<double>::quiet_NaN()) &&
              !track.Sample(999, 0),
          "bad shot");
}

static void MeshFixture() {
  using Bytes = std::vector<std::uint8_t>;
  auto word = [](Bytes& out, std::size_t offset, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      out.at(offset + i) = std::uint8_t(value >> (8 * i));
  };
  auto write = [](const fs::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Require(out.good(), "model fixture not written");
  };
  constexpr std::size_t base = 96;
  constexpr auto mesh = base + 80, sub = mesh + 216, positions = sub + 92;
  constexpr auto strip = positions + 48, material = strip + 16;
  Bytes obj(material + 1200);
  word(obj, 0, 0x05062500);
  word(obj, 4, 1);
  word(obj, 12, 64);
  word(obj, 20, 68);
  word(obj, 28, 72);
  word(obj, 32, 1);
  word(obj, 64, base);
  word(obj, 68, 76);
  word(obj, 72, 123);
  obj[76] = 'A';
  word(obj, base, 0x10000);
  word(obj, base + 24, 1);
  word(obj, base + 28, mesh - base);
  word(obj, base + 32, 1);
  word(obj, base + 36, material - base);
  word(obj, mesh + 20, 1);
  word(obj, mesh + 24, sub - base);
  word(obj, mesh + 36, 4);
  word(obj, mesh + 40, positions - base);
  word(obj, sub + 44, 5);  // triangle strip
  word(obj, sub + 48, 1);
  word(obj, sub + 52, 8);
  word(obj, sub + 56, strip - base);
  for (int i = 0; i < 4; ++i) {
    word(obj, positions + 12 * i, std::bit_cast<std::uint32_t>(float(i % 2)));
    word(obj, positions + 12 * i + 4,
         std::bit_cast<std::uint32_t>(float(i / 2)));
    word(obj, material + 984 + 4 * i, std::bit_cast<std::uint32_t>(1.f));
  }
  word(obj, strip, 0x00010000);
  word(obj, strip + 4, 0x00030002);
  word(obj, strip + 8, 0x0000ffff);
  word(obj, strip + 12, 0x00030001);
  word(obj, material + 24, 123);
  word(obj, material + 28, 1);
  Bytes tex(64);
  word(tex, 0, 0x03505854);
  word(tex, 4, 1);
  word(tex, 12, 16);
  word(tex, 16, 0x04505854);
  word(tex, 20, 1);
  word(tex, 28, 16);
  word(tex, 32, 0x02505854);
  word(tex, 36, 3);
  word(tex, 40, 2);
  word(tex, 44, 6);  // one cropped DXT1 block
  word(tex, 52, 8);
  word(tex, 56, 0xf800);
  auto unique = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  auto dir = fs::temp_directory_path() / ("AnyDIVA-geometry-" + unique);
  Require(fs::create_directory(dir), "geometry fixture directory");
  auto object = dir / "stage_obj.bin", texture = dir / "stage_tex.bin";
  write(object, obj);
  write(texture, tex);
  auto scene = StageScene::Load(object);
  Require(!scene.batches.empty() && !scene.batches.front().axial_billboard,
          "ordinary mesh rotated");
  Require(!scene.batches.front().stage_blend, "empty bounds became a sphere");
  // 网格球和子网格球故意给不同的半径，避免误把子网格半径当作前置排序键。
  for (unsigned attr : {2u, 4u, 6u, 8u, 12u}) {
    auto altered = obj;
    word(altered, mesh + 120, attr);
    word(altered, mesh + 16, std::bit_cast<std::uint32_t>(17.f));
    word(altered, sub + 12, std::bit_cast<std::uint32_t>(-4.f));
    word(altered, sub + 16, std::bit_cast<std::uint32_t>(2.f));
    write(object, altered);
    auto rotated = StageScene::Load(object);
    Require(!rotated.batches.empty(), "missing transformed mesh");
    const auto& batch = rotated.batches.front();
    Require(batch.axial_billboard == ((attr & 2u) != 0) &&
                batch.camera_billboard == ((attr & 8u) != 0),
            "mesh billboard attribute");
    Require(batch.stage_blend && batch.stage_blend->center[2] == -4.f &&
                batch.stage_blend->sort_by_radius == ((attr & 4u) != 0) &&
                (!(attr & 4u) || batch.stage_blend->mesh_radius == 17.f),
            "transparent queue mesh bounds");
  }
  // 由顶点可以确定可见范围时，无效的可选元数据不能导致整批舞台加载失败。
  for (auto offset : {mesh + 16, sub + 4, sub + 16}) {
    auto altered = obj;
    word(altered, mesh + 120, 4u);
    word(altered, mesh + 16, std::bit_cast<std::uint32_t>(17.f));
    word(altered, sub + 16, std::bit_cast<std::uint32_t>(2.f));
    word(altered, offset, 0x7fc00000u);
    write(object, altered);
    auto fallback = StageScene::Load(object);
    Require(!fallback.batches.empty() && !fallback.batches.front().stage_blend,
            "invalid optional bounds rejected geometry");
  }
  write(object, obj);
  // 两个外部物件使用一份共享库。只改临时副本的像素，检查同次构建复用、下次重读及结果所有权。
  {
    auto one = dir / "scene7s01_obj.bin", two = dir / "scene7s02_obj.bin";
    auto bank = dir / "scene7_obj.bin", shared = dir / "scene7_tex.bin";
    write(one, obj);
    write(two, obj);
    write(bank, obj);
    write(shared, tex);
    a3da::StageMeshLoader loader;
    auto first = loader.Load(one, nullptr, nullptr);
    auto blue = tex;
    word(blue, 56, 0x001f);
    write(shared, blue);
    auto second = loader.Load(two, nullptr, nullptr);
    auto later = StageScene::Load(two);
    Require(first.images.at(0).rgba.at(0) == 255 &&
                first.images.at(0).rgba == second.images.at(0).rgba &&
                later.images.at(0).rgba.at(2) == 255,
            "shared stage bank lifetime");
    const std::atomic_bool cancelled{true};
    bool aborted = false;
    try {
      (void)a3da::StageMeshLoader(&cancelled).Load(one, nullptr, nullptr);
    } catch (const LoadCancelled&) {
      aborted = true;
    }
    Require(aborted, "stage mesh did not observe cancellation");
    fs::remove(shared);
    fs::remove(bank);
    fs::remove(two);
    fs::remove(one);
  }
  // Add a TXP5 environment slot with two levels per face. The color
  // texture remains bound to the first slot.
  word(obj, 28, 80);
  word(obj, 32, 2);
  word(obj, 80, 123);
  word(obj, 84, 456);
  word(obj, material + 144, 456);
  word(obj, material + 148, 9);
  tex.insert(tex.begin() + 16, 4, 0);
  word(tex, 4, 2);
  word(tex, 12, 20);
  auto cube_offset = tex.size();
  word(tex, 16, cube_offset);
  tex.resize(cube_offset + 60);
  word(tex, cube_offset, 0x05505854);
  word(tex, cube_offset + 4, 12);
  word(tex, cube_offset + 8, 0x01010602);
  for (int i = 0; i < 12; ++i) {
    auto at = tex.size();
    auto side = 2 - (i % 2);
    tex.resize(at + 24 + side * side * 4, std::uint8_t(i));
    word(tex, cube_offset + 12 + i * 4, at - cube_offset);
    word(tex, at, 0x02505854);
    word(tex, at + 4, side);
    word(tex, at + 8, side);
    word(tex, at + 12, 2);
    word(tex, at + 16, (i / 2) * 256 + i % 2);
    word(tex, at + 20, side * side * 4);
  }
  write(object, obj);
  write(texture, tex);
  auto reflected = StageScene::Load(object);
  word(obj, mesh + 40, 0xffffffffu);
  write(object, obj);
  bool rejected = false;
  try {
    (void)StageScene::Load(object);
  } catch (const std::runtime_error&) {
    rejected = true;
  }
  fs::remove(texture);
  fs::remove(object);
  fs::remove(dir);
  Require(rejected, "invalid stream offset accepted");
  Verify(scene);
  Verify(reflected);
  Require(reflected.batches[0].image == 0 &&
              reflected.batches[0].material.cube_image == 1 &&
              reflected.images[0].rgba == scene.images[0].rgba,
          "2D and cube bindings");
  // 每面两个 mip，顶层红通道为源表的偶数编号。Z 两面须与 TXP5 文件顺序相反。
  constexpr std::array<int, 6> red{0, 2, 4, 6, 10, 8};
  for (std::size_t i = 0; i < red.size(); ++i)
    Require(reflected.images[1].rgba.at(i * 16) == red[i],
            "cube face / mip order");
  Require(scene.batches[0].indices ==
              std::vector<std::uint32_t>{0, 1, 2, 2, 1, 3, 0, 1, 3},
          "strip restart");
  Require(scene.batches[0].image == 0 && scene.images[0].rgba.size() == 24,
          "texture binding");
  auto& pixels = scene.images[0].rgba;
  for (int i = 0; i < 24; i += 4)
    Require(pixels[i] == 255 && pixels[i + 1] == 0 && pixels[i + 2] == 0 &&
                pixels[i + 3] == 255,
            "DXT1 block");
}

/// 用 16、8、4、2、1 五级 BC1 复现舞台预算选择，验证原始低级别不是现场缩图。
static void PackedDetailFixture() {
  StageScene scene;
  const auto reset = [&] {
    scene.images.clear();
    scene.images.push_back({4, 4, std::vector<std::uint8_t>(64, 13)});
    scene.images[0].rom_texture_id = 7;
  };
  reset();
  a3da::StageDetail detail(2 * 100);
  auto& chain = detail.packed[7];
  chain.width = chain.height = 16;
  chain.mip_format = MipFormat::kBc1;
  chain.source_levels = 5;
  chain.source_mips.resize(184, 21);
  chain.source_mips[128] = 33;
  detail.Apply(scene, nullptr);
  const auto& image = scene.images[0];
  Require(image.width == 8 && image.height == 8 && image.source_levels == 4 &&
              image.mip_format == MipFormat::kBc1 && image.rgba.empty() &&
              image.source_mips.size() == 56 && image.source_mips[0] == 33 &&
              stage_memory::Bytes(scene) == 56 && image.rom_texture_id == 7,
          "stage mip budget or original levels lost");
  std::atomic_bool cancelled{};
  const auto data = material::PrepareMips(scene, cancelled);
  Require(data[0].size() == 56 && data[0][0] == 33 &&
              scene.images[0].source_mips.empty(),
          "packed stage upload skipped");
  reset();
  detail.limit = 184;
  detail.Apply(scene, nullptr);
  Require(scene.images[0].width == 16 && stage_memory::Bytes(scene) == 184,
          "exact BC budget rejected");
  reset();
  chain.source_mips.pop_back();
  detail.Apply(scene, nullptr);
  Require(scene.images[0].width == 4 && scene.images[0].rgba[0] == 13,
          "truncated compressed stage payload");
  chain.source_mips.push_back(21);
  scene.images[0].revision = 1;
  detail.Apply(scene, nullptr);
  Require(scene.images[0].width == 4,
          "animated texture replaced by static mip");
}

/// 每种 BC 格式独立判定。无支持和混合支持的设备都必须按实际提交字节计费。
static void StageFormatsFixture() {
  constexpr MipFormat kFormats[] = {MipFormat::kBc1, MipFormat::kBc3,
                                    MipFormat::kBc5};
  for (unsigned mask = 0; mask < 8; ++mask) {
    const StageFormats caps{bool(mask & 1), bool(mask & 2), bool(mask & 4)};
    a3da::StageDetail detail(1024, caps);
    StageScene scene;
    std::size_t expected = 0;
    for (unsigned id = 0; id < 3; ++id) {
      scene.images.push_back({4, 4, std::vector<std::uint8_t>(64, 13)});
      scene.images.back().rom_texture_id = id;
      auto& chain = detail.packed[id];
      chain.width = chain.height = 4;
      chain.mip_format = kFormats[id];
      chain.source_levels = 3;
      chain.source_mips.resize(id == 0 ? 24 : 48, 21);
      expected += (mask & (1u << id)) ? chain.source_mips.size() : 84;
    }
    detail.Apply(scene, nullptr);
    Require(stage_memory::Bytes(scene) == expected, "stage format budget");
    for (unsigned id = 0; id < 3; ++id) {
      const auto& image = scene.images[id];
      const bool packed = mask & (1u << id);
      Require(image.mip_format == (packed ? kFormats[id] : MipFormat::kRgba8) &&
                  image.rgba.empty() == packed,
              "stage format capability ignored");
    }
    std::atomic_bool cancelled{};
    const auto data = material::PrepareMips(scene, cancelled);
    Require(data[0].size() + data[1].size() + data[2].size() == expected,
            "stage upload exceeded format budget");
  }
}

// 静态图可选升级按整条 mip 链计费。预算不足、坏数据或序列帧都必须沿用基础资源。
static void DetailBudgetFixture() {
  static_assert(stage_memory::ImageBytes(4, 2) == 44);
  static_assert(stage_memory::ImageBytes(2, 2, true) == 120);
  StageScene scene;
  scene.images.push_back({1, 1, {11, 22, 33, 44}});
  scene.images[0].name = "BASE";
  scene.images[0].rom_texture_id = 42;
  scene.images.push_back(scene.images[0]);
  scene.images[1].revision = 1;
  scene.stream_bytes = 64;
  Require(stage_memory::Bytes(scene) == 68, "stream pool counted once");

  a3da::StageDetail detail(2 * 83);
  detail.frames.emplace(42, a3da::StageTextures::Frame{
                                2, 2, 2, std::vector<std::uint8_t>(16, 99)});
  detail.Apply(scene, nullptr);
  Require(scene.images[0].width == 1, "detail must reserve the mip tail");
  detail.limit = 84;
  auto& bytes = detail.frames.at(42).bytes;
  bytes.pop_back();
  detail.Apply(scene, nullptr);
  Require(scene.images[0].width == 1 && scene.images[0].rgba[0] == 11,
          "bad detail fallback");
  bytes.push_back(99);
  bool cancelled = false;
  std::atomic_bool stop{true};
  try {
    detail.Apply(scene, &stop);
  } catch (const LoadCancelled&) {
    cancelled = true;
  }
  Require(cancelled && scene.images[0].width == 1, "detail cancellation");
  detail.Apply(scene, nullptr);
  Require(stage_memory::Bytes(scene) == 84 && scene.images[0].rgba[0] == 99 &&
              scene.images[0].name == "BASE" &&
              scene.images[0].rom_texture_id == 42 &&
              scene.images[1].width == 1,
          "bounded static detail upgrade");
}

// 无 ROM 时跑合成场景，传入目录后再核验真实场次与舞台资源。
static int RunSceneTests(int argc, char** argv) {
  AxialBillboardFixture();
  CameraBillboardFixture();
  WetnessFixture();
  CharaColorFixture();
  OsageStepFixture();
  EditEffectFixture();
  PlaybackEndFixture();
  EndFadeFixture();
  PartsFixture();
  ShadowFixture();
  CameraFixture();
  StageClockFixture();
  StageLoopFixture();
  StageSeekFixture();
  MeshFixture();
  PatternFixture();
  RelocatedMovieFixture();
  StageMonitorFixture();
  DetailBudgetFixture();
  PackedDetailFixture();
  StageFormatsFixture();
  StageMaterialFixture();
  if (argc == 1)
    return 0;
  auto rom = Rom::Open(argv[1]);
  if (argc == 3 && std::string_view(argv[2]) == "--pv800") {
    Pv800Screens(rom);
    return 0;
  }
  WetnessTracks(rom);
  WetnessBatches(rom);
  OsageStepTracks(rom);
  EditEffectTracks(rom);
  ShadowTracks(rom);
  PartsTracks(rom);
  CaptureFixtures(rom);
  StageMonitorTracks(rom);
  MovieFixtures(rom);
  TerminalCamera(rom);
  StageUvTracks(rom);
  LayerReentry(rom);
  StageDispatchTracks(rom);
  StageAliases(rom);
  MissingStage(rom);
  StageStreaming(rom);
  DamagedStage(rom);
  auto camera = CameraTrack::Load(rom.root, 832);
  auto wide = camera.Sample(1, 105.5, 106);
  auto close = camera.Sample(1, 106);
  Require(wide && close && wide->eye[2] == 8.5f && close->eye[2] == .8f,
          "PV832 camera cut");
  auto basic = StageScene::Load(rom.root / "objset/stgd2ns069.farc");
  Verify(basic);
  std::cout << "Native stage " << basic.batches.size() << " batches, "
            << basic.images.size() << " textures\n";
  {
    auto scene = StageScene::Load(rom.root / "objset/stgd2ns045.farc");
    Verify(scene);
    auto sky =
        std::find_if(scene.batches.begin(), scene.batches.end(), [](auto& b) {
          return b.name == "stgd2ns045_sky" && b.material.name == "CGZ_sky";
        });
    Require(sky != scene.batches.end() && sky->vertices.front().color[0] == 5.f,
            "PV041 linear HDR sky intensity was clamped");
    int cube = -1, balloons = 0;
    for (auto& b : scene.batches)
      if (b.name == "stgd2ns045_eff_baloon_000") {
        if (b.material.shader == "BLINN") {
          Require(b.material.cube_image == -1,
                  "PV041 plain balloon attachment");
          continue;
        }
        if (cube == -1)
          cube = b.material.cube_image;
        Require(cube >= 0 && b.material.cube_image == cube &&
                    scene.images[cube].width == 128,
                "PV041 balloon environment map");
        ++balloons;
      }
    Require(balloons >= 2, "PV041 shared reflection map");
  }
  if (argc > 2) {
    auto loose = StageScene::Load(argv[2]);
    Verify(loose);
    std::cout << "Loose model " << loose.batches.size() << " batches, "
              << loose.images.size() << " textures\n";
  }
  {
    auto song = rom.Find(832);
    Require(song && song->Choose(), "PV832 missing");
    auto timeline = ChartTimeline::Load(song->Choose()->path);
    auto stage = StageScene::Load(rom, *song, "STGPV832S01", &timeline);
    Verify(stage);
    Require(stage.batches.size() == 215 && stage.images.size() >= 40,
            "PV832 geometry");
    Require(stage.halo_image >= 0 && stage.streak_image >= 0 &&
                stage.ghost_image >= 0 && stage.sun_image >= 0,
            "PV832 lens textures");
    Require(stage.dynamic_start < stage.images.size() && stage.stream_bytes > 0,
            "PV832 pattern bank");
    bool secondary = false, opacity = false;
    for (auto& batch : stage.batches) {
      auto& m = batch.material;
      opacity |= m.opacity_image >= 0;
      if (m.second_image < 0)
        continue;
      secondary |=
          std::any_of(batch.vertices.begin(), batch.vertices.end(),
                      [](auto& v) { return v.u2 != v.u || v.v2 != v.v; });
    }
    Require(secondary && opacity, "PV832 secondary UV / opacity slot");
    Require(std::any_of(stage.batches.begin(), stage.batches.end(),
                        [](const SceneBatch& batch) {
                          return !batch.reflection_only &&
                                 batch.material.shader == "FLOOR";
                        }),
            "PV832 missing mirror surface");
    auto shot = [&](double t) {
      auto it = std::find_if(timeline.fields.rbegin(), timeline.fields.rend(),
                             [=](auto& f) { return f.time <= t; });
      Require(it != timeline.fields.rend(), "PV832 no field");
      stage.Sample(it->index, t - it->time, t);
      std::array<std::vector<SceneMatrix>, 2> transforms;
      std::string pattern;
      int scrolls = 0;
      for (auto& b : stage.batches) {
        Require(
            b.reflection_only == (b.name.find("_reflect") != std::string::npos),
            "PV832 mirror pass assignment");
        for (auto& m : b.transforms)
          transforms[b.reflection_only].push_back(m);
        Require(b.surfaces.empty() || b.surfaces.size() == b.transforms.size(),
                "PV832 surface count");
        for (auto& s : b.surfaces) {
          if (s.uv != SceneSurface{}.uv ||
              s.second_uv != SceneSurface{}.second_uv)
            ++scrolls;
          for (int id : {s.image, s.second_image, s.opacity_image,
                         s.normal_image, s.specular_image}) {
            if (id < 0)
              continue;
            auto& image = stage.images.at(id);
            Require(image.revision > 1 && !image.rgba.empty(),
                    "PV832 incomplete pattern");
            if (pattern.empty())
              pattern = image.name;
          }
        }
      }
      Require(scrolls > 0 && pattern == (t == 2 ? "F_DIVA_STGPV832_MOB_B_014"
                                                : "F_DIVA_STGPV832_MOB_B_002"),
              "PV832 texture animation seek");
      return transforms;
    };
    auto a = shot(2), b = shot(20), c = shot(2);
    Require(!a[0].empty() && !b[0].empty() && a[0] != b[0] && a[0] == c[0],
            "PV832 layer seek");
    Require(!a[1].empty() && !b[1].empty() && a[1] == c[1],
            "PV832 mirror seek");
    constexpr SceneMatrix identity{1, 0, 0, 0, 0, 1, 0, 0,
                                   0, 0, 1, 0, 0, 0, 0, 1};
    Require(std::find(a[1].begin(), a[1].end(), identity) != a[1].end(),
            "PV832 static mirror transform");
    std::cout << "PV832 " << stage.batches.size() << " batches, "
              << stage.images.size() << " textures, " << a[0].size() << "/"
              << b[0].size() << " visible instances, " << a[1].size() << "/"
              << b[1].size() << " reflection instances\n";
    auto cuts = rom.Find(1);
    Require(cuts && cuts->Choose(), "PV001 missing");
    auto cues = ChartTimeline::Load(cuts->Choose()->path);
    Stages stages(rom, *cuts, cues);
    auto first = stages.Sample(0);
    Require(first && stages.name == "STGPV001S01", "PV001 first scene");
    Require(std::none_of(
                first->scene.batches.begin(), first->scene.batches.end(),
                [](const SceneBatch& batch) { return batch.reflection_only; }),
            "PV001 spurious reflection");
    bool morph = false, override = false;
    for (int i = 0; i < 16; ++i) {
      double t = (i * 23 + .37) / 60;
      first->scene.Sample(cues.fields.front().index, t,
                          cues.fields.front().time + t);
      for (auto& batch : first->scene.batches) {
        if (!batch.vertex_revision || batch.transforms.empty())
          continue;
        morph |= batch.vertex_revision > 1 && batch.morph_weight > 0 &&
                 batch.morph_weight < 1;
        for (auto& surface : batch.surfaces)
          if (surface.morph_vertices) {
            Require(surface.morph_vertices->size() == batch.vertices.size(),
                    "morph topology changed");
            override = true;
          }
      }
    }
    Require(morph && override, "PV001 instance morph animation");
    auto old = stages.Sample(13);
    Require(old && (stages.name == "STGPV001S02" || old == first),
            "late cut fallback");
    auto second = stages.Sample(13, true);
    Require(second && second != first && stages.name == "STGPV001S02",
            "synchronous cut");
    Require(stages.Sample(0, true) == first && stages.Cached() == 2 &&
                stages.Bytes() > 0,
            "stage cache seek");
    std::cout << "PV001 prefetch and seek OK, " << (stages.Bytes() >> 20)
              << " MiB cached\n";
  }
  return 0;
}

int main(int argc, char** argv) {
  try {
    return RunSceneTests(argc, argv);
  } catch (const std::exception& e) {
    std::cerr << "scene_test: " << e.what() << '\n';
    return 1;
  }
}
