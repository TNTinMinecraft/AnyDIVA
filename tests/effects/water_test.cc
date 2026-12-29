#include "effects/water.h"

#include <iostream>
#include <stdexcept>

#include "animation/motion.h"
#include "resources/dsc.h"
#include "resources/rom.h"
using namespace anydiva;

void Check(bool condition, const char* message) {
  if (!condition)
    throw std::runtime_error(message);
}

// 蓝通道存放当前波高。除新输入脉冲处外，下一帧的 RG 偏移应符合这一帧的邻点差。
void CheckOffsets(const std::vector<uint8_t>& before, const SceneImage& after) {
  int w = after.width, active = 0, matches = 0;
  for (int y = 1; y < after.height - 1; ++y)
    for (int x = 1; x < w - 1; ++x) {
      int i = (y * w + x) * 4;
      int left = before[i - 4 + 2], right = before[i + 4 + 2],
          up = before[i - 4 * w + 2];
      if (std::abs(left - right) < 4 && std::abs(right - up) < 4)
        continue;
      ++active;
      int u = 2 * (int(after.rgba[i]) - 128),
          v = 2 * (int(after.rgba[i + 1]) - 128);
      if (std::abs(u - (left - right)) <= 2 && std::abs(v - (right - up)) <= 2)
        ++matches;
    }
  std::cout << "ripple offsets matched " << matches << "/" << active
            << " active texels\n";
  Check(active > 200 && matches * 10 > active * 9,
        "ripple offsets use the wrong source or axes");
}

// 在同一帧移动相机，验证 water_particle_vs 的线性深度系数和 720p 像素直径范围。
void CheckProjection(Water& water, double time, FxCamera cam,
                     const FxFrame& original) {
  FxFrame far, back;
  cam.eye.z += 4;
  auto revision = water.Sample(time, cam, far)->map.revision;
  Check(far.emitted == original.emitted, "moving camera changed splash count");
  auto& a = original.batches.front().vertices;
  auto& b = far.batches.front().vertices;
  for (size_t i = 0; i < a.size(); i += 4) {
    auto near_center = (a[i].pos + a[i + 3].pos) * .5f;
    auto far_center = (b[i].pos + b[i + 3].pos) * .5f;
    Check(rig::Length2(near_center - far_center) < 1e-10f,
          "moving camera displaced a drop");
    float z = Dot(far_center - cam.eye, cam.forward);
    float ratio = std::sqrt((.7f + .4f * (z - 4)) / (.7f + .4f * z));
    for (int k = 0; k < 4; ++k)
      Check(std::abs(a[i].color[k] * ratio - b[i].color[k]) < .0001f,
            "splash colour attenuation");
    float px = 360.f / std::tan(.5f * cam.fov);
    float near_d = rig::Length(a[i + 1].pos - a[i].pos) * px / (z - 4);
    float far_d = rig::Length(b[i + 1].pos - b[i].pos) * px / z;
    Check(near_d >= .9998f && near_d <= 60.0002f &&
              std::abs(far_d - std::max(1.f, near_d * ratio)) < .0003f,
          "splash projection");
    Check(std::abs(b[i].color[0] - 100.f / std::sqrt(.7f + .4f * z)) < .0001f,
          "PV233 splash attenuation");
    Check(b[i].v == 1 && b[i + 2].v == 0, "splash UV orientation");
  }
  cam.forward = -cam.forward;
  Check(water.Sample(time, cam, back)->map.revision == revision &&
            !back.emitted && back.batches.empty(),
        "drops behind the camera or camera cut changed the water");
}

// 比较完整波高、两轴偏移、脚步和飞溅。图像修订号只用于通知上传，不属于模拟结果。
void MatchWater(const WaterSurface* a, const FxFrame& left,
                const WaterSurface* b, const FxFrame& right) {
  Check(a && b && a->map.rgba == b->map.rgba,
        "seek diverged from continuous wave field");
  Check(a->contacts == b->contacts && left.emitted == right.emitted &&
            left.batches.size() == right.batches.size(),
        "seek changed contact or spray counts");
  for (size_t i = 0; i < left.batches.size(); ++i) {
    const auto& x = left.batches[i].vertices;
    const auto& y = right.batches[i].vertices;
    Check(x.size() == y.size(), "seek changed splash mesh size");
    for (size_t k = 0; k < x.size(); ++k)
      Check(rig::Length2(x[k].pos - y[k].pos) == 0 && x[k].color == y[k].color,
            "seek changed splash position or colour");
  }
}

// 从场次开头分段连续推进作为参考。每段 89 步，短于原先会触发重置的 120 步阈值。
void CheckSeek(const Rom& rom, int pv, double target, const FxCamera& camera) {
  const auto& song = *rom.Find(pv);
  auto timeline = ChartTimeline::Load(song.Choose()->path);
  Water live(rom, song, timeline, song.cast),
      seek(rom, song, timeline, song.cast);
  FxFrame a, b;
  for (int tick = 0; tick < target * 60; tick += 89) {
    a.Clear();
    Check(live.Sample(tick / 60., camera, a),
          "interrupted continuous reference");
  }
  a.Clear();
  auto expected = live.Sample(target, camera, a);
  auto compare = [&](double time) {
    b.Clear();
    auto actual = seek.Sample(time, camera, b);
    MatchWater(expected, a, actual, b);
  };
  compare(target);
  // 回退、跨越已有快照，以及恰好落在快照上的情况都要恢复完整状态。
  for (double previous : {target + .125, target * .35, 0.}) {
    b.Clear();
    seek.Sample(previous, camera, b);
    compare(target);
  }
  if (pv == 233) {
    // 同一采样时刻切换阵容，不能复用旧脚步的快照。重新进入同名场景也要清掉上一场的历史。
    seek.SetCast({});
    b.Clear();
    auto without = seek.Sample(target, camera, b);
    Check(without && !without->contacts && !b.emitted,
          "cast removal reused foot snapshots");
    seek.SetCast(song.cast);
    compare(target);
    b.Clear();
    Check(!seek.Sample(20, camera, b), "missing dry cut");
    compare(target);
    b.Clear();
    seek.Sample(54.03333, camera, b);
    compare(target);
  }
  if (pv == 54) {
    // 无效超长输入不能按歌曲秒数逐帧重算，亦不得污染已有的精确快照。
    b.Clear();
    seek.Sample(1.e9, camera, b);
    compare(target);
  }
  a.Clear();
  expected = live.Sample(target + 1. / 60, camera, a);
  compare(target + 1. / 60);
  std::cout << "PV" << pv << " continuous/seek RGBA and spray matched at "
            << target << "s\n";
}

// 以实际 ROM 预设从第零帧开始，只保留静态源和降雨，避免脚步时机影响波高检查。
void CheckEmitters(const Rom& rom) {
  auto first = [&](const char* name) {
    Song song;
    song.fields[1] = name;
    ChartTimeline timeline;
    timeline.fields = {{0., 1}};
    timeline.end_time = 1;
    Water water(rom, song, timeline, {});
    FxFrame frame;
    auto* surface = water.Sample(0, {}, frame);
    Check(surface && !frame.skipped, "Invalid emitter fixture");
    return *surface;
  };
  // PV236 的四滴雨均为最大强度。0x3E92B9 使用 127 减去强度，中央波高必须低于静水。
  auto rain = first("STGPV236S02");
  int low = 0;
  for (size_t i = 2; i < rain.map.rgba.size(); i += 4) {
    Check(rain.map.rgba[i] <= 128, "Inverted raindrop impulse");
    low += rain.map.rgba[i] < 16;
  }
  Check(low > 0 && low <= 4, "Unexpected rain emitter footprint");

  // PV054 的源直径为八格。验证第一步已产生多格大幅脉冲，且覆盖范围仅为六处固定源附近。
  auto fixed = first("STGD2NS064");
  constexpr float sources[][3] = {{-3.5f, -4.42f, .5f}, {3.5f, -4.42f, 2},
                                  {-2.85f, 1.32f, 1},   {3.05f, 4.44f, 1.2f},
                                  {2.75f, 11.44f, 1},   {-4.5f, 8, 2}};
  int pulses[6]{};
  auto& tex = fixed.map;
  for (int y = 0; y < tex.height; ++y)
    for (int x = 0; x < tex.width; ++x) {
      int height = int(tex.rgba[(y * tex.width + x) * 4 + 2]) - 128;
      if (std::abs(height) < 100)
        continue;
      bool found = false;
      for (size_t j = 0; j < 6; ++j) {
        auto [sx, sz, spread] = sources[j];
        float radius = 5 + spread * fixed.scale * tex.width * .25f;
        if (std::abs((1 + sx * fixed.scale) * tex.width * .5f - x) > radius ||
            std::abs((1 + sz * fixed.scale) * tex.height * .5f - y) > radius)
          continue;
        found = true;
        ++pulses[j];
      }
      Check(found, "Ripple source outside its XZ spread");
    }
  for (int n : pulses)
    Check(n >= 36 && n <= 64, "Missing square emitter");
  std::cout << "PV236 negative drops=" << low
            << " PV054 fixed pulses=" << pulses[0] << '\n';
}

// 将水滴四角还原为中心，既检查世界零高度的退场线，也区分足底与高位飞溅。
float HighestDrop(const FxFrame& frame) {
  float height = 0;
  for (const auto& batch : frame.batches) {
    Check(batch.vertices.size() % 4 == 0, "invalid spray mesh");
    for (size_t i = 0; i < batch.vertices.size(); i += 4) {
      float y = (batch.vertices[i].pos.y + batch.vertices[i + 3].pos.y) * .5f;
      Check(y >= -1e-6f && std::isfinite(y), "splash below zero");
      height = std::max(height, y);
    }
  }
  return height;
}

// 用原始 MOT 配无雨、无固定发射源的 NS123，独立验证身体挂点，不把换场测试当作实际演出。
void CheckBodyContacts(const Rom& rom, const FxCamera& camera) {
  for (auto [pv, t] :
       {std::pair{95, 67.9}, std::pair{272, 170.4}, std::pair{271, 96.4}}) {
    Song song = *rom.Find(pv);
    auto tl = ChartTimeline::Load(song.Choose()->path);
    song.fields[123] = "STGNS123";
    tl.fields = {{pv == 271 ? 95. : t, 123}};
    tl.end_time = t + 1;
    Water water(rom, song, tl, song.cast);
    FxFrame frame;
    auto* surface = water.Sample(t, camera, frame);
    Check(surface && !frame.skipped, "missing contact fixture");
    if (pv == 271) {
      // 手掌先浸水，再升到 0.8 以上。只有从低位推进过来的挂点保有发射余量。
      float peak = HighestDrop(frame);
      Check(peak > .8f, "hand no longer emits after leaving water");
      water.SetCast({});
      frame.Clear();
      Check(water.Sample(t, camera, frame) && !frame.emitted,
            "removed hand still sprays");
      water.SetCast(song.cast);
      frame.Clear();
      Check(water.Sample(t, camera, frame) && HighestDrop(frame) == peak,
            "restored hand spray drift");
      continue;
    }
    // 场内第一帧没有残余波纹。按 MOT 局部偏移独立算出球心，检查该处出现负脉冲。
    MotionPlayer player(rom, song, tl, 0, song.cast.at(0).substr(0, 3));
    Check(player.Sample(t), "missing contact pose");
    auto pulse = [&](int joint, rig::Vec local) {
      auto pos = rig::TransformPoint(
          player.model, rig::TransformPoint(player.world.at(joint), local));
      const auto& map = surface->map;
      int x =
          int(((pos.x - surface->x) * surface->scale + 1) * map.width * .5f);
      int y =
          int(((pos.z - surface->z) * surface->scale + 1) * map.height * .5f);
      Check(x >= 0 && x < map.width && y >= 0 && y < map.height,
            "contact outside wave map");
      Check(map.rgba[(y * map.width + x) * 4 + 2] < 16,
            "missing body contact pulse");
    };
    if (pv == 95) {
      Check(surface->contacts == 0, "ankle counted as toe");
      pulse(182, {.03f, -.02f, .01f});
      pulse(189, {.03f, -.02f, -.01f});
    } else {
      Check(surface->contacts == 2, "palm changed foot count");
      pulse(110, {.08f, 0, 0});
      pulse(146, {.08f, 0, 0});
    }
  }
}

// 原场景下检查触水前后、离场暂存及登场。不能把离场期间在地下的腰部当作浸水挂点。
void CheckEntry(const Rom& rom, const FxCamera& camera) {
  for (int pv : {219, 233}) {
    const auto& song = *rom.Find(pv);
    auto tl = ChartTimeline::Load(song.Choose()->path);
    Water water(rom, song, tl, song.cast), empty(rom, song, tl, {});
    FxFrame live, dry;
    double start = pv == 219 ? 113. : 9.1;
    auto* initial = water.Sample(start, camera, live);
    auto* baseline = empty.Sample(start, camera, dry);
    MatchWater(initial, live, baseline, dry);
    live.Clear();
    auto* next = water.Sample(pv == 219 ? 113.5 : 9.5, camera, live);
    Check(next && next->contacts == 2, "missing stage entry contacts");
    if (pv == 233)
      Check(HighestDrop(live) < .4f, "hidden body carried water on stage");
    else
      Check(next->map.rgba != baseline->map.rgba,
            "first contacts produced no waves");
  }
}

// 复用同一原始预设模拟空场和重新进入，覆盖暂停、反向查找和旧水面退出。
void CheckEmptyField(const Rom& rom) {
  Song song;
  song.fields[1] = "STGPV233S03";
  ChartTimeline timeline;
  timeline.fields = {{0, 1}, {1, 2}, {2, 1}, {3, 0}};
  timeline.end_time = 4;
  Water water(rom, song, timeline, {});
  for (double time : {1., 0., 1.5, 2., 3., .25}) {
    FxFrame frame;
    auto surface = water.Sample(time, {}, frame);
    const bool active = time < 1 || (time >= 2 && time < 3);
    Check(bool(surface) == active && bool(frame.active) == active,
          "Stale water after field change");
  }
}

int main(int argc, char** argv) {
  {
    Rom rom;
    Song song;
    ChartTimeline timeline;
    Water empty(rom, song, timeline, {});
    FxFrame frame;
    Check(!empty.Sample(10, {}, frame), "unexpected water for empty song");
  }
  if (argc < 2)
    return 0;
  auto rom = Rom::Open(argv[1]);
  CheckEmitters(rom);
  CheckEmptyField(rom);
  StageScene actors;
  FxCamera cam;
  cam.actors = &actors;
  cam.eye = {0, 1, 4.3f};
  CheckBodyContacts(rom, cam);
  CheckEntry(rom, cam);
  CheckSeek(rom, 271, 10, cam);
  CheckSeek(rom, 233, 10, cam);
  CheckSeek(rom, 54, 208, cam);
  for (int pv : {54, 95, 233, 219, 236}) {
    auto& s = *rom.Find(pv);
    auto tl = ChartTimeline::Load(s.Choose()->path);
    Water water(rom, s, tl, s.cast);
    FxFrame frame;
    auto sample = [&](double t) {
      frame.Clear();
      return water.Sample(t, cam, frame);
    };
    double t = pv == 219 ? 113 : pv == 236 ? 75 : 10;
    if (pv == 219 || pv == 236)
      Check(!sample(1), "water active before stage");
    auto w = sample(t);
    Check(w && w->map.width > 0 && !frame.skipped,
          "missing wave map or splash");
    auto tex = w->map.rgba;
    auto revision = w->map.revision;
    int emitted = frame.emitted;
    Check(sample(t)->map.revision == revision && frame.emitted == emitted,
          "pause advanced waves");
    int changed = 0;
    for (size_t i = 0; i < tex.size(); i += 4)
      changed += tex[i] != 128 || tex[i + 1] != 128;
    int total = 0, contacts = 0;
    for (int i = 1; i <= 60; ++i) {
      auto surface = sample(t + i / 60.0);
      if (!surface)
        break;
      if (pv == 233 && i == 1)
        CheckOffsets(tex, surface->map);
      if (pv == 233 && !total && frame.emitted)
        CheckProjection(water, t + i / 60.0, cam, frame);
      contacts += surface->contacts;
      total += frame.emitted;
      if (frame.emitted)
        Check(frame.batches[0].image &&
                  frame.batches[0].vertices.size() == size_t(4 * frame.emitted),
              "invalid spray");
    }
    std::cout << "PV" << pv << " gradient=" << changed
              << " contacts=" << contacts << " splash=" << total << std::endl;
    if (pv == 233)
      Check(changed && total && contacts, "no rain or foot spray");
    Check(sample(t)->map.rgba == tex && frame.emitted == emitted,
          "backwards reconstruction drift");
    if (pv == 233) {
      cam.show_actors = false;
      Check(sample(t) && !frame.emitted && !w->contacts,
            "disabled cast still splashes");
      cam.show_actors = true;
      cam.actors = nullptr;
      Check(sample(t) && !frame.emitted && !w->contacts,
            "hidden actors still splash");
      cam.actors = &actors;
      Check(sample(t)->map.rgba == tex, "actor restore drift");
    }
  }
}
