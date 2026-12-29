#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "debug/rig_debug.h"
#include "physics/physics_carrier.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using namespace anydiva::rig;

// 每个用例用原始 DSC 和对应难度的动作覆盖，缺失数据不能作为空样本通过。
struct Scene {
  Song song;
  ChartTimeline timeline;

  Scene(const Rom& rom, int id, std::string_view difficulty = {}) {
    auto source = rom.Find(id);
    if (!source)
      throw std::runtime_error("Missing PV " + std::to_string(id));
    const auto* chart = source->Choose();
    if (!difficulty.empty()) {
      chart = nullptr;
      for (const auto& c : source->charts)
        if (c.exists && c.label == difficulty)
          chart = &c;
    }
    if (!chart)
      throw std::runtime_error("Missing chart for " + std::to_string(id));
    song = source->ForChart(*chart);
    timeline = ChartTimeline::Load(chart->path);
  }
};

// 发布构建同样保留断言，任何空采样都不能进入统计。
void Require(bool ok, std::string_view detail) {
  if (!ok)
    throw std::runtime_error(std::string(detail));
}

// 保存独立快照，避免下一次采样后继续使用 RigFrame 中借用的名称和层记录。
struct Sample {
  struct Tip {
    std::string name;
    Vec local, world;
  };

  Mat head;
  int tick;
  bool held;
  std::vector<Tip> tips;
};

// 采样时间以 60 Hz 帧数传入。发梢转回头部局部坐标，剔除整个人的平移和转身。
// 可选的 view 保留当前帧的世界坐标。其借用的动作层名称只在下次采样前有效。
Sample SampleHair(Actors& actors, double frame, RigFrame* snapshot = nullptr,
                  float step = 0.f) {
  actors.Sample(frame / 60., nullptr, step);
  RigFrame local_view;
  auto& view = snapshot ? *snapshot : local_view;
  Require(actors.Inspect(0, view, true) && !view.layers.empty(),
          "No visible actor or motion layer");
  Require(view.names[13] == "j_kao_wj" || view.names[13] == "J_KAO_WJ",
          "Unexpected head joint");
  Sample result{
      view.world[13], view.physics.tick, view.layers.front().held, {}};
  const auto local = Inverse(result.head);
  for (const auto& strand : view.physics.strands) {
    if (!strand.hair || !strand.count || strand.recorded)
      continue;
    const auto& last = view.physics.links.at(strand.start + strand.count - 1);
    result.tips.push_back(
        {std::string(strand.name), TransformPoint(local, last.b), last.b});
  }
  Require(!result.tips.empty(), "Expected live OSG strands");
  return result;
}

// 按整套实际装备的所有实时发链取最大端点差，单位为毫米。
float TipDelta(const Sample& a, const Sample& b) {
  Require(a.tips.size() == b.tips.size(), "Strand topology changed");
  float peak = 0;
  for (std::size_t i = 0; i < a.tips.size(); ++i) {
    Require(a.tips[i].name == b.tips[i].name, "Strand order changed");
    const auto d = 1000 * Length(a.tips[i].local - b.tips[i].local);
    Require(std::isfinite(d), "Nonfinite tip");
    peak = std::max(peak, d);
  }
  return peak;
}

// 快照恢复的是新姿态和粒子速度，跨镜头的端点差并非一个积分步的速度。
// 逐节读取实际速度（毫米/步），同时核对报告中链末端与当前显示端点来自同一帧。
float PeakSpeed(Actors& actors, const Sample& sample, bool at_entry) {
  HairReport report;
  Require(actors.InspectHair(0, report) && report.tick == sample.tick,
          "Missing current hair velocities");
  if (at_entry)
    Require(report.snapshot && report.remapped,
            "Expected a restored hair snapshot at the transfer");
  else
    Require(!report.snapshot, "Stale snapshot during ordinary motion");
  float peak = 0;
  std::size_t count = 0;
  for (const auto& link : report.links) {
    Require(std::isfinite(link.speed) && link.speed >= 0,
            "Invalid saved particle speed");
    peak = std::max(peak, 1000 * link.speed);
    if (link.index + 1 == link.count) {
      const auto& tip = sample.tips.at(count++);
      Require(link.strand == tip.name && Length(link.end - tip.world) < .00001f,
              "Hair speed and displayed tip belong to different poses");
    }
  }
  Require(count == sample.tips.size(), "Missing strand speed samples");
  return peak;
}

// 预演快照以新镜头的姿态和重力稳定发束。头部突然旋转时，原地悬垂的长发也会
// 产生很大的局部差。逐束计算前后姿态各自跟头刚性运动的弦长，取较长者作基线。
// 世界位移和去掉头部平移的位移都只能额外容许原来的单步上限，防止两者互相抵消。
void CheckSnapshotTips(const Sample& left, const Sample& right, float limit_mm,
                       std::string_view free_strand) {
  const Vec travel = Pos(right.head) - Pos(left.head);
  float world_peak = 0, relative_peak = 0;
  bool seen = false;
  for (std::size_t i = 0; i < left.tips.size(); ++i) {
    const auto& a = left.tips[i];
    const auto& b = right.tips.at(i);
    const Vec forward = TransformPoint(right.head, a.local) - a.world;
    const Vec backward = b.world - TransformPoint(left.head, b.local);
    const Vec step = b.world - a.world;
    const float world = 1000 * Length(step);
    const float relative = 1000 * Length(step - travel);
    const float world_bound =
        1000 * std::max(Length(forward), Length(backward));
    const float relative_bound =
        1000 * std::max(Length(forward - travel), Length(backward - travel));
    Require(
        world < world_bound + limit_mm && relative < relative_bound + limit_mm,
        "Snapshot displaced a tip beyond the carrier motion");
    world_peak = std::max(world_peak, world);
    relative_peak = std::max(relative_peak, relative);
    if (a.name == free_strand) {
      seen = true;
      std::cout << "frame=" << right.tick << " strand=" << a.name
                << " world_mm=" << world << " minus_head_travel_mm=" << relative
                << " rigid_mm=" << 1000 * Length(forward) << '\n';
      // 自由端到纯平移落点的距离应小于到随头旋转落点的距离。
      Require(Length(step - travel) < Length(step - forward) &&
                  world < 1000 * Length(forward),
              "Free tail rotated rigidly with the head");
    }
  }
  Require(free_strand.empty() || seen, "Missing free tail at snapshot");
  std::cout << "frame=" << right.tick << " world_mm=" << world_peak
            << " minus_head_travel_mm=" << relative_peak << '\n';
}

enum class Transfer { kOrdinary, kMoving, kSnapshot };

// 对比顺播、同帧暂停、回跳与省略半帧。读检查点后不能复用旧场景的接触或父矩阵。
void Transition(Actors& actors, int frame, float max_tip,
                Transfer transfer = Transfer::kOrdinary,
                std::string_view free_strand = {}) {
  const auto left = SampleHair(actors, frame - 1);
  const auto half = SampleHair(actors, frame - .5);
  const auto right = SampleHair(actors, frame);
  Require(
      half.held && half.tick == frame - 1 && right.tick == frame && !right.held,
      "Early cut simulation");
  const auto before = Length(Pos(half.head) - Pos(left.head));
  const auto after = Length(Pos(right.head) - Pos(half.head));
  const auto delta = TipDelta(left, right);
  std::cout << "frame=" << frame << " head_steps_m=" << before << "," << after
            << " tip_mm=" << delta << '\n';
  if (transfer == Transfer::kMoving) {
    Require(before > .35f && before < .4f && std::abs(before - after) < .01f,
            "Continuous carrier stalled");
    Require(RotationTrace(left.head, half.head) > 2.999f,
            "Turn appeared in previous camera");
  } else
    Require(before < .001f, "Actor teleported before the cut");
  Require(TipDelta(left, half) < .2f,
          "Hair changed relative to head before cut");
  float speed = 0;
  if (transfer == Transfer::kSnapshot) {
    speed = PeakSpeed(actors, right, true);
    std::cout << "frame=" << frame << " entry_peak_mm_step=" << speed << '\n';
    Require(speed < max_tip, "Snapshot injected excessive particle velocity");
    CheckSnapshotTips(left, right, max_tip, free_strand);
  } else {
    Require(delta < max_tip, "Excessive hair displacement at cut");
  }
  Require(TipDelta(right, SampleHair(actors, frame)) < .01f,
          "Pause advanced hair");
  SampleHair(actors, frame + 2);
  Require(TipDelta(half, SampleHair(actors, frame - .5)) < .01f,
          "Seeking back changed the held pose");
  SampleHair(actors, frame - 1);
  const auto replay = SampleHair(actors, frame);
  Require(TipDelta(right, replay) < .01f, "60/120 Hz result mismatch");
  if (transfer == Transfer::kSnapshot)
    Require(std::abs(PeakSpeed(actors, replay, true) - speed) < .01f,
            "Snapshot velocity changed on replay");
}

// 位置约束会在下一步反算出速度。单验切场帧会漏掉其后约 0.2 秒内的回弹。
void Rebound(Actors& actors, int frame, float limit_mm,
             bool check_speed = false) {
  auto previous = SampleHair(actors, frame);
  float peak = 0, speed = 0;
  for (int i = 1; i <= 13; ++i) {
    auto next = SampleHair(actors, frame + i);
    Require(next.tick == frame + i, "Skipped fixed step during rebound");
    peak = std::max(peak, TipDelta(previous, next));
    if (check_speed)
      speed = std::max(speed, PeakSpeed(actors, next, false));
    previous = std::move(next);
  }
  std::cout << "frame=" << frame << " post_cut_peak_mm=" << peak << '\n';
  Require(peak < limit_mm, "Cut injected excessive velocity");
  if (check_speed) {
    std::cout << "frame=" << frame << " post_cut_peak_mm_step=" << speed
              << '\n';
    Require(speed > 0 && speed < limit_mm,
            "Frozen or impulsive post-snapshot particle speeds");
  }
  SampleHair(actors, frame - 1);
  Require(TipDelta(previous, SampleHair(actors, frame + 13)) < .01f,
          "Rebound changed after seek");
}

// 只在确知是固定预演、后面 13 步无其它快照入口的动作使用。切后仍按原局部
// 阈值检查 13 步，同时限制每个节点的实际速度，避免漏掉链中间的反冲。
void SnapshotTransfer(Actors& actors, int frame, float entry_mm,
                      float rebound_mm, std::string_view free_strand = {}) {
  Transition(actors, frame, entry_mm, Transfer::kSnapshot, free_strand);
  Rebound(actors, frame, rebound_mm, true);
}

// 舞台载体能够持续高速行驶。第一步整体搬移后，连续的等速位移应改为抵消平移，
// 转向、瞬移和从隐藏返回则另起一段。用纯几何输入检验判定，不依赖某个舞台。
void CarrierMotion() {
  physics_detail::CarrierMotion motion;
  auto advance = [&](float x, bool first = false, bool resumed = false) {
    return motion.Advance(Translate({x, 1.4f, 0}), {x, 1, 0}, first, resumed,
                          .57f, false);
  };
  Require(!advance(0, true).Rebase(true),
          "Initial carrier should not teleport");
  const auto start = advance(.75f);
  Require(start.replaced && Length2(start.offset) == 0,
          "Carrier startup translated twice");
  for (int i = 2; i <= 25; ++i) {
    auto travel = advance(.75f * i);
    Require(!travel.Rebase(true) && std::abs(travel.offset.x - .75f) < 1.e-5f,
            "Continuous carrier classified as repeated cut");
  }
  Require(advance(18).replaced, "Reversal hidden by equal speed");
  Require(advance(17.25f, false, true).replaced && Length2(motion.travel) == 0,
          "Resumed actor inherited stale carrier motion");
}

// 同一舞台内换位时，两个镜头的头部局部姿势可以不同。以连续播放
// 的同拍末端为基准，检查离线定位、回跳和恢复后首步，速度单独验证。
void RelocatedHair(const Rom& rom, int id, int cut, float max_speed) {
  Scene scene(rom, id);
  Actors replay(rom, scene.song, scene.timeline, "");
  Actors live(rom, scene.song, scene.timeline, "");
  for (int i = cut - 7; i < cut; ++i)
    SampleHair(live, i, nullptr, 1.f);
  const auto left = SampleHair(replay, cut - 1.);
  const auto held = SampleHair(replay, cut - .5);
  const auto entry = SampleHair(replay, cut);
  Require(held.held && held.tick == cut - 1 && entry.tick == cut &&
              !entry.held && Length(Pos(held.head) - Pos(entry.head)) > 1.f,
          "Expected a discrete actor relocation");
  Require(Length(Pos(held.head) - Pos(left.head)) < .001f &&
              TipDelta(left, held) < .2f,
          "Relocation became visible before the cut");
  const float speed = PeakSpeed(replay, entry, true);
  Require(speed < max_speed, "Relocation affected snapshot velocity");
  Require(TipDelta(entry, SampleHair(replay, cut)) < .01f,
          "Pause advanced a restored snapshot");
  float peak = 0;
  // 碰撞会持续到恢复后的多拍。连续检查七拍，避免只在入口对齐父骨。
  for (int tick = cut; tick <= cut + 6; ++tick) {
    const auto frame = SampleHair(live, tick, nullptr, 1.f);
    const auto seek = SampleHair(replay, tick);
    peak = std::max(peak, TipDelta(frame, seek));
  }
  std::cout << "frame=" << cut << " live_seek_mm=" << peak
            << " peak_speed_mm_step=" << speed << '\n';
  Require(peak < 1.f, "Stale display direction after snapshot transfer");
  Require(TipDelta(held, SampleHair(replay, cut - .5)) < .01f &&
              TipDelta(entry, SampleHair(replay, cut)) < .01f,
          "Seek changed the snapshot or revealed the next pose early");
  SampleHair(replay, cut - 1.);
  Require(TipDelta(entry, SampleHair(replay, cut)) < .01f,
          "Skipping the held half-frame changed the restored pose");
}

// 无舞台地板资源时，演出允许经过负高度。不能把 y=0 当成碰撞面。
void BelowOrigin(const Rom& rom) {
  Scene scene(rom, 269);
  Actors actors(rom, scene.song, scene.timeline, "");
  auto a = SampleHair(actors, 3233), mid = SampleHair(actors, 3233.5),
       b = SampleHair(actors, 3234);
  Require(!mid.held && Pos(mid.head).y < 0,
          "Ordinary negative-height movement frozen");
  Require(TipDelta(a, b) < 20 && TipDelta(a, mid) < 12 && TipDelta(mid, b) < 12,
          "Phantom floor hit hair");
  Rebound(actors, 4878, 70);
  // 头发根参数只在对应的 SET_MOTION 区间生效，退出后恢复基础表，回跳后再次激活。
  auto check_profile = [&](double tick, int expected) {
    auto state = SampleHair(actors, tick);
    RigFrame report;
    Require(actors.Inspect(0, report, true), "Missing SKP diagnostics");
    Require(report.physics.skin_frame == expected,
            "Wrong starting-frame SKP selection");
    Require((report.physics.skin_overrides > 0) == (expected >= 0),
            "Stale SKP changes");
    return state;
  };
  const auto marked = check_profile(3302, 3301);
  check_profile(6652, 6649);
  check_profile(6880, -1);
  Require(TipDelta(marked, check_profile(3302, 3301)) < .01f,
          "SKP state leaked across seek");
  Transition(actors, 14626, 100);
}

// 单独核对六人舞台的第一槽。隐藏前一帧、场外等待、同片段无事件返回各走不同路径。
void Placements(const Rom& rom, std::string_view label) {
  Scene scene(rom, 268, label);
  MotionPlayer motion(rom, scene.song, scene.timeline, 0,
                      scene.song.cast.at(0));
  auto head = [&](double tick, bool held) {
    Require(motion.Sample(tick / 60.) && !motion.layers.empty(),
            "Missing pose");
    Require(motion.layers.front().held == held,
            "Unexpected hold at fractional frame");
    return Pos(Mul(motion.model, motion.world.at(motion.Find("j_kao_wj"))));
  };
  for (int tick : {2139, 9936, 10683}) {
    const auto left = head(tick - 1, false);
    Require(Length(head(tick - .5, true) - left) < .001f,
            "Off-stage placement leaked into earlier camera");
    if (tick != 2139)
      Require(Length(head(tick, false) - left) > 49,
              "Real placement was smoothed away");
  }
}

// 跨整圈的欧拉角、双步折返和持续移动必须分开识别。检查头部世界坐标，
// 避免只验证一个布尔标志而漏掉外层变换仍然插入新场景的情况。
void OuterTransfers(const Rom& rom) {
  auto verify = [&](int pv, int slot, int tick, bool expected) {
    Scene scene(rom, pv);
    MotionPlayer motion(rom, scene.song, scene.timeline, slot,
                        scene.song.cast.at(slot));
    auto head = [&](double at) {
      Require(motion.Sample(at / 60.) && !motion.layers.empty(),
              "Missing transfer motion");
      return Mul(motion.model, motion.world.at(motion.Find("j_kao_wj")));
    };
    const Mat left = head(tick - 1);
    const Mat half = head(tick - .5);
    std::cout << "PV" << pv << " slot=" << slot << " frame=" << tick
              << " half_head_m=" << Length(Pos(half) - Pos(left))
              << " held=" << motion.layers.front().held << '\n';
    Require(motion.layers.front().held == expected,
            "Wrong outer transfer classification");
    if (expected)
      Require(RotationTrace(left, half) > 2.999f &&
                  Length(Pos(left) - Pos(half)) < .001f,
              "Outer transform entered the next shot");
  };
  verify(104, 0, 2205, true);
  verify(724, 0, 2966, true);
  verify(104, 1, 3528, true);
  verify(104, 1, 3529, false);
  verify(104, 1, 5710, false);
  verify(724, 0, 5130, true);
  verify(253, 0, 12290, false);
  // 无 DSC 标记。两侧颈部稳定，中间一帧出现约 42 度的转身。
  verify(269, 0, 1640, true);
  // 外层偏航变化只有 0.22 弧度，但离舞台原点较远的第二位演员会移动 42 厘米。
  verify(641, 1, 4777, true);
}

// 相邻两步都在快速转头时不应因中间一步略过角度阈值而停顿。
void SmoothTurn(const Rom& rom) {
  Scene scene(rom, 409);
  MotionPlayer motion(rom, scene.song, scene.timeline, 0,
                      scene.song.cast.at(0));
  Require(motion.Sample(1039.5 / 60.) && !motion.layers.front().held,
          "Continuous fast rotation frozen");
}

// 在已采样的整帧核对默认造型、局部动作键、实时发链和当前舞台碰撞体。
// 曲目帧和动作局部帧可不同。存在 OPD 归档不等于该动作具有可播放的记录。
void CheckWindow(const Actors& actors, int slot, std::string_view outfit,
                 int motion, int local_frame, int roots, int nodes,
                 int solids) {
  RigFrame view;
  Require(actors.Inspect(slot, view, true) && view.layers.size() == 1 &&
              view.outfit == outfit,
          "Unexpected performer in FT window");
  const auto& layer = view.layers.front();
  Require(layer.motion_id == motion && layer.skin_frame == local_frame &&
              std::abs(layer.frame - local_frame) < .001,
          "Confused song time with motion-local entry");
  int hair = 0, links = 0;
  for (const auto& strand : view.physics.strands) {
    if (!strand.hair)
      continue;
    Require(!strand.recorded, "Unrelated OPD replaced live hair");
    ++hair;
    links += strand.count;
  }
  Require(hair == roots && links == nodes, "Wrong hair equipment");
  Require(std::count_if(view.physics.bodies.begin(), view.physics.bodies.end(),
                        [](const auto& body) { return body.stage; }) == solids,
          "Stale stage collision set");
}

// 这组动作有周期外力、倒转和小幅调位。4724 同一舞台内换位后仍受原舞台盒约束，
// 因而重点限制下一步的反冲。其它区间同时检查真实位移和换位前半帧的连续性。
void UnderwaterCuts(const Rom& rom) {
  Scene scene(rom, 219);
  Actors actors(rom, scene.song, scene.timeline, "");
  // 旧舞台与新舞台的换位超过两米。使用 GPU 抓帧时刻验证子帧取样和命中缓存后
  // 的结果一致。这里只测重演一致性，关节位置与原版的差值由 gpu_hair.py 另算。
  constexpr double kCapturedFrame = 15.889295 * 60.;
  const auto before = SampleHair(actors, 949.5);
  const auto entered = SampleHair(actors, 950);
  const auto captured = SampleHair(actors, kCapturedFrame);
  Require(Length(Pos(entered.head) - Pos(before.head)) > 2.f,
          "Expected a stage transfer before the captured pose");
  Require(TipDelta(captured, SampleHair(actors, kCapturedFrame)) < .01f,
          "Repeated capture advanced the underwater pose");
  SampleHair(actors, 949);
  Require(TipDelta(captured, SampleHair(actors, kCapturedFrame)) < .01f,
          "Prepared pose changed after crossing the stage again");
  Transition(actors, 4724, 550);
  Rebound(actors, 4724, 45);
  SampleHair(actors, 4724);
  CheckWindow(actors, 0, "MIK:095", 3022, 4724, 20, 75, 6);
  Transition(actors, 5570, 110);
  Rebound(actors, 5570, 80);
  // 6738 仅有脚本准备键。前一子帧不得提前消费快照，跨过入口后再回跳也一样。
  const auto left = SampleHair(actors, 6737);
  const auto quarter = SampleHair(actors, 6737.25);
  HairReport report;
  Require(quarter.tick == 6737 && actors.InspectHair(0, report) &&
              !report.snapshot && TipDelta(left, quarter) < 10.f,
          "Unlisted script entry leaked into the previous subframe");
  const auto next = SampleHair(actors, 6738);
  CheckWindow(actors, 0, "MIK:095", 3022, 6738, 20, 75, 0);
  Require(actors.InspectHair(0, report) && report.snapshot &&
              TipDelta(quarter, next) < 45.f,
          "Script-only snapshot broke the continuous shot");
  Require(TipDelta(quarter, SampleHair(actors, 6737.25)) < .01f,
          "Script-only entry changed on rewind");
  std::cout << "frame=6738 pre_quarter_mm=" << TipDelta(left, quarter)
            << " entry_mm=" << TipDelta(quarter, next) << '\n';
  // 同一舞台的连续动作重申有独立的 osage_init 记录。重复静止预演会让
  // 发梢跨越近半米。对每次重申沿用本组既有的 45 mm 单步防抖上限。
  for (int tick : {6762, 6808, 6830}) {
    const auto left = SampleHair(actors, tick - 1);
    const auto right = SampleHair(actors, tick);
    const float jump = TipDelta(left, right);
    std::cout << "frame=" << tick << " continued_tip_mm=" << jump << '\n';
    Require(jump < 45, "Sequential motion restarted a static hair pose");
    SampleHair(actors, tick - 1);
    Require(TipDelta(right, SampleHair(actors, tick)) < .01f,
            "Continuing motion changed after seek");
  }
  Transition(actors, 7770, 200);
  Rebound(actors, 7770, 120);
  Transition(actors, 9800, 150);
  Rebound(actors, 9800, 40);
  Transition(actors, 11356, 30);
  Transition(actors, 11730, 40);
  Rebound(actors, 11730, 25);
}

// 黑幕切到独立动作。第 658 帧角色自身平移约 4.69 m，不能限制整个人的世界坐标。
// 单独测黑幕淡出中、完全可见后和暂停回跳，以免只压住切点却把冲量推迟到下一镜。
void CoveredMotionEntry(const Rom& rom) {
  Scene scene(rom, 44, "EXTREME");
  for (int branch : {1, 2}) {
    auto timeline = ChartTimeline::Load(scene.song.Choose()->path, branch);
    Actors actors(rom, scene.song, timeline, "");
    Require((timeline.Fade(658. / 60.) >> 24) == 255,
            "Expected a covered motion entry");
    auto left = SampleHair(actors, 657);
    auto half = SampleHair(actors, 657.5);
    auto entry = SampleHair(actors, 658);
    CheckWindow(actors, 0, "MIK:059", 1638, 0, 23, 129, 0);
    Require(half.tick == 657 && Length(Pos(half.head) - Pos(left.head)) < .01f,
            "Future pose leaked into the old clip");
    Require(Length(Pos(entry.head) - Pos(left.head)) > 4.f,
            "Scripted move was suppressed");
    auto prior = entry;
    float fade_peak = 0, visible_peak = 0;
    for (int tick = 659; tick <= 700; ++tick) {
      auto next = SampleHair(actors, tick);
      auto& peak = tick < 678 ? fade_peak : visible_peak;
      peak = std::max(peak, TipDelta(prior, next));
      prior = std::move(next);
    }
    std::cout << "frame=658 branch=" << branch << " fade_peak_mm=" << fade_peak
              << " visible_peak_mm=" << visible_peak << '\n';
    Require(fade_peak < 3.f && visible_peak < 3.f,
            "Stationary hair rebounded after the fade");
    Require(TipDelta(prior, SampleHair(actors, 700)) < .01f,
            "Pause advanced the prepared pose");
    Require(TipDelta(half, SampleHair(actors, 657.5)) < .01f,
            "Seeking back leaked the prepared state");
    Require(TipDelta(prior, SampleHair(actors, 700)) < .01f,
            "Motion entry changed on replay");
    actors.Sample(806. / 60.);
    CheckWindow(actors, 1, "LUK:006", 1639, 0, 34, 79, 0);
  }
}

// 从真实装备检查当前步的世界坐标。名称及链节仅借用到下一次更新 view。
std::span<const PhysicsReport::Link> LiveStrand(const RigFrame& view,
                                                std::string_view name) {
  for (const auto& strand : view.physics.strands) {
    if (strand.name != name || !strand.hair || strand.recorded)
      continue;
    const auto links = std::span(view.physics.links);
    Require(strand.start >= 0 && strand.count > 0 &&
                static_cast<std::size_t>(strand.start) <= links.size() &&
                static_cast<std::size_t>(strand.count) <=
                    links.size() - strand.start,
            "Invalid OSG strand range");
    return links.subspan(strand.start, strand.count);
  }
  throw std::runtime_error("Missing live strand " + std::string(name));
}

// 以重力反方向的累计折返高度检查手肘附近的回钩。只看单节夹角会漏掉
// 连续几段组成的大弧。首段根的位置由上游主链决定，从首个自由端点起算。
float UpwardFold(std::span<const PhysicsReport::Link> links) {
  float low = links.front().b.y;
  float height = 0;
  for (const auto& link : links) {
    Require(std::isfinite(link.b.y), "Nonfinite hair position");
    low = std::min(low, link.b.y);
    height = std::max(height, link.b.y - low);
  }
  return height;
}

// PV272 默认造型在 5101 和 6141 两次换位之后快速转身、抬手。验证接触后
// 主发束和附属发束都能离开手臂，且恢复检查点不会带入后一镜头的碰撞状态。
void ArmRelease(const Rom& rom) {
  Scene scene(rom, 272);
  Actors actors(rom, scene.song, scene.timeline, "");
  RigFrame view;
  auto inspect = [&](double frame) {
    auto sample = SampleHair(actors, frame, &view);
    Require(!sample.held, "Motion unexpectedly held during arm swing");
    return sample;
  };
  const auto turn = inspect(5158);
  // 转身中途没有新的动作入口。允许束尖从身前掠过，但不能在上臂处回折
  // 超过一节，也不能靠静止快照压住发尾。
  const auto right = LiveStrand(view, "c_tail_r_osg");
  const auto left = LiveStrand(view, "c_tail_l_osg");
  const auto turn_speed = PeakSpeed(actors, turn, false);
  std::cout << "frame=5158 left_fold_mm=" << 1000 * UpwardFold(left)
            << " right_fold_mm=" << 1000 * UpwardFold(right)
            << " peak_mm_step=" << turn_speed << '\n';
  Require(right.size() == 20 && UpwardFold(right) < .06f && turn_speed > 0,
          "Turn restored or folded the right tail");
  Require(left.size() == 20 && left[8].b.y < left[8].a.y,
          "Left tail folded onto the raised arm");

  // 本机 2026-12-25 抓帧 14493、15084 的 VS 蒙皮矩阵还原出第 16 号关节原点。
  // 误差按世界米计，保留动作相位和实时积分差异，避免依赖像素或相机焦距。
  auto compare_joint = [&](double seconds, std::string_view name, Vec reference,
                           float tolerance) {
    inspect(seconds * 60.);
    auto chain = LiveStrand(view, name);
    Require(chain.size() == 20, "Unexpected main tail length");
    float error = Length(chain[16].a - reference);
    std::cout << "PV272 " << name << " joint16_error_mm=" << error * 1000
              << '\n';
    Require(error < tolerance, "Tail moved to the wrong side of the arm");
  };
  compare_joint(86.60666667, "c_tail_l_osg", {-.0430f, .6399f, -.3432f}, .2f);
  compare_joint(103.3733333, "c_tail_r_osg", {-.3693f, .7127f, .1193f}, .3f);
  const auto raised = inspect(6204);
  for (auto name : {"c_tail_r_osg", "c_tail_r_f2_osg"})
    Require(UpwardFold(LiveStrand(view, name)) < .06f,
            "A tail remained caught around the elbow");
  Require(TipDelta(turn, SampleHair(actors, 5158)) < .01f &&
              TipDelta(raised, SampleHair(actors, 6204)) < .01f,
          "Checkpoint recovery changed tail contacts");

  // 四处 SET_MOTION 指向同一动作的不同帧。原版按动作号和帧查预演快照，
  // 其中 6241 头部转过约 49 度，左主束不能跟头刚性甩过整个转角。
  SnapshotTransfer(actors, 5741, 95, 80);
  SnapshotTransfer(actors, 5891, 110, 78);
  SnapshotTransfer(actors, 6241, 55, 85, "c_tail_l_osg");
  SnapshotTransfer(actors, 10501, 120, 100);

  // 非换位镜头中，前臂的连续接触曾使相邻发节反折，带动附属发束单步跨越
  // 40 厘米。检查最终几何位置，避免下一步的速度截断掩盖当帧位移。
  auto previous = SampleHair(actors, 11965);
  float peak = 0;
  for (int frame = 11966; frame <= 11971; ++frame) {
    auto next = SampleHair(actors, frame);
    Require(next.tick == frame && !next.held,
            "Missing continuous contact step");
    peak = std::max(peak, TipDelta(previous, next));
    previous = std::move(next);
  }
  std::cout << "frames=11966-11971 contact_peak_mm=" << peak << '\n';
  Require(peak < 150.f, "Forearm contact folded a tail across the body");
}

// PV625 的三个零步长换位与两个后续停留帧。按每条链真正使用的碰撞体检查
// 显示端点，避免用合并后的调试形状或积分前的粒子替代蒙皮所见的位置。
void FrozenPlacements(const Rom& rom) {
  Scene scene(rom, 625);
  const auto outfit =
      ResolveCast(scene.song, LoadWardrobe({}, rom.root), "").at(0);
  WindTrack wind(rom, scene.song, scene.timeline);
  // 构造后即可释放几何资源，演员借用的时间轴和风场保留至本测试结束。
  auto actor = [&] {
    StageScene stage;
    ModelLoader loader(rom, stage);
    std::vector<Part> parts;
    return ActorRig(0, outfit, loader, parts, rom, scene.song, scene.timeline,
                    wind);
  }();

  struct Target {
    int tick;
    bool remapped;
  };

  constexpr std::array targets{Target{9040, true}, Target{9409, false},
                               Target{10450, true}, Target{10700, true},
                               Target{10730, false}};
  using Endpoints = std::array<Vec, 2>;
  HairReport report;
  auto inspect = [&](Target target, bool raw) {
    Require(actor.Sample(target.tick / 60.), "Missing frozen PV625 pose");
    actor.Physics().InspectHair(report);
    Require(report.tick == target.tick && report.remapped == target.remapped,
            "Unexpected frozen transfer state");
    Endpoints result{};
    std::array<bool, 2> seen{};
    for (const auto& link : report.links) {
      if (link.strand != "c_tail_r_osg" || link.index < 2 || link.index > 3)
        continue;
      const auto i = link.index - 2;
      Require(!seen[i] && link.count == 20, "Unexpected right tail layout");
      seen[i] = true;
      result[i] = link.end;
      std::cout << "PV625 tick=" << target.tick << " raw=" << raw
                << " node=" << link.index << " body_mm=" << 1000 * link.body
                << " speed_mm_step=" << 1000 * link.speed << '\n';
      Require(std::isfinite(Length(link.end) + link.body + link.stage) &&
                  link.speed == 0.f,
              "Frozen right tail retained velocity or invalid contact");
      if (!raw)
        Require(link.body < .001f && link.stage < .001f,
                "Frozen right tail penetrated a collider by at least 1 mm");
    }
    Require(seen[0] && seen[1], "Missing frozen right tail joints");
    return result;
  };

  // 首次顺序采样后回跳到第一个换位，再对照早于目标步的检查点重放。
  std::array<Endpoints, targets.size()> baseline{};
  for (std::size_t i = 0; i < targets.size(); ++i)
    baseline[i] = inspect(targets[i], false);
  auto replay = [&] {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      const auto ends = inspect(targets[i], false);
      for (std::size_t j = 0; j < ends.size(); ++j)
        Require(Length(ends[j] - baseline[i][j]) < .00001f,
                "Frozen right tail changed after recovery");
    }
  };
  replay();

  // 切换任一方向都要丢弃上一种解算方式的检查点。原始模式只作对照，
  // 不把已知穿入深度固化为预期值。恢复默认模式后再验证冷启动位置。
  auto switch_mode = [&](bool raw) {
    actor.SetRawOsage(raw);
    actor.Physics().InspectHair(report);
    Require(report.tick == -1 && report.links.empty(),
            "Raw osage switch retained stale hair state");
  };
  switch_mode(true);
  inspect(targets.front(), true);
  switch_mode(false);
  replay();
}

// 分别覆盖连续转头、隐藏、场景换位和高速载体。同一位演员复用检查点和装备缓存。
void Run(const Rom& rom) {
  CarrierMotion();
  FrozenPlacements(rom);
  ArmRelease(rom);
  CoveredMotionEntry(rom);
  for (auto label : {"NORMAL", "EXTREME"})
    Placements(rom, label);
  SmoothTurn(rom);
  OuterTransfers(rom);
  UnderwaterCuts(rom);
  BelowOrigin(rom);
  RelocatedHair(rom, 269, 3108, 20);
  {
    Scene scene(rom, 208);
    Actors actors(rom, scene.song, scene.timeline, "");
    Rebound(actors, 3348, 110);
    Rebound(actors, 7920, 45);
    // 同一 SET_MOTION 在半帧重申，不能从这条指令开始把 2.69 米的换位提前插入。
    Transition(actors, 11192, 360);
  }
  {
    Scene scene(rom, 266);
    Actors actors(rom, scene.song, scene.timeline, "");
    Transition(actors, 10, 175);
    Transition(actors, 20, 145);
    Transition(actors, 40, 85);
    // 整人横移 34 米。入口允许切换姿态，但速度仍按原来的每步上限验收。
    RelocatedHair(rom, 266, 1935, 5);
    // 同场仅重申脚本动作。既不能把刚恢复的静止方向直接显示出来，
    // 也不能把前一个动作的马尾方向一直带进随后的舞步。
    auto last = SampleHair(actors, 3081);
    auto restored = SampleHair(actors, 3082);
    const float jump = TipDelta(last, restored);
    Require(jump < 5.f, "Implicit snapshot jumped at entry");
    float peak = 0.f;
    for (int frame = 3083; frame <= 3096; ++frame) {
      auto now = SampleHair(actors, frame);
      peak = std::max(peak, TipDelta(restored, now));
      restored = std::move(now);
    }
    Require(peak < 80.f, "Implicit snapshot rebounded after entry");
    // 下述头部局部坐标来自关闭显示衔接的独立求解。原版 6145 的画面单独比对。
    const auto at_capture = SampleHair(actors, 51.612896 * 60.);
    const auto tail = std::find_if(
        at_capture.tips.begin(), at_capture.tips.end(),
        [](const auto& tip) { return tip.name == "c_tail_l_osg"; });
    Require(
        tail != at_capture.tips.end() &&
            Length(tail->local - Vec{-.518117f, .268715f, -.901765f}) < .01f,
        "Old tail pose survived the implicit transition");
    std::cout << "frame=3082 jump_mm=" << jump << " post14_mm=" << peak << '\n';
  }
  {
    Scene scene(rom, 604);
    Actors actors(rom, scene.song, scene.timeline, "");
    Transition(actors, 1260, 55, Transfer::kMoving);
    // 离开高速平台时角色整体换位超过 400 米。此时发梢应匹配新镜的
    // 实播姿态，不能以保留旧镜方向作为稳定判据。首拍与后续回弹分别测量。
    RelocatedHair(rom, 604, 3500, 1);
    Rebound(actors, 3500, 40);
  }
  {
    Scene scene(rom, 625);
    Actors actors(rom, scene.song, scene.timeline, "");
    Rebound(actors, 4910, 175);
    // 角色换位约 13 米，同样核对恢复速度和实播端点。
    RelocatedHair(rom, 625, 7016, 6);
    Rebound(actors, 7016, 115);
    const auto left = SampleHair(actors, 8919),
               half = SampleHair(actors, 8919.5);
    Require(half.held && half.tick == 8919 &&
                Length(Pos(left.head) - Pos(half.head)) < .001f &&
                TipDelta(left, half) < .1f,
            "Hair jumped before slot became hidden");
  }
}
}  // namespace

// 命令行只接受 ROM 根目录，便于 CTest 与独立调试使用同一条路径。
int main(int argc, char** argv) {
  if (argc != 2)
    return 2;
  try {
    Run(anydiva::Rom::Open(argv[1]));
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
