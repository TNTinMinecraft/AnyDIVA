#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "actors/item_animation.h"
#include "actors/props.h"
#include "animation/motion.h"
#include "animation/motion_internal.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
namespace fs = std::filesystem;
using namespace anydiva;

void Require(bool valid, const char* message) {
  if (!valid)
    throw std::runtime_error(message);
}

// 从指令字生成一段 DSC，经同一解析器确定演员、分支及音乐起点。
ChartTimeline Project(std::initializer_list<int> words, int branch = 1) {
  std::vector<std::uint8_t> bytes;
  for (int word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint32_t>(word) >> shift);
  return ChartTimeline::Project(DscScript::Decode(bytes), branch);
}

// 真实曲库的难度覆盖为空。仅在单独的临时 ROM 内验证稀疏键、变体和整表替换。
void DifficultyMap() {
  const auto dir =
      fs::temp_directory_path() /
      ("AnyDIVA-hand-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  Require(fs::create_directory(dir), "cannot create test ROM");

  struct Cleanup {
    fs::path dir;

    ~Cleanup() {
      std::error_code error;
      fs::remove_all(dir, error);
    }
  } cleanup{dir};

  std::ofstream(dir / "pv_db.txt")
      << "pv_001.song_name=Hand\n"
         "pv_001.hand_item.00=MIC_L\n"
         "pv_001.hand_item.19=MIC_R\n"
         "pv_001.hand_item.20=INVALID\n"
         "pv_001.difficulty.hard.0.script_file_name=sample.dsc\n"
         "pv_001.difficulty.hard.0.hand_item.20=INVALID\n"
         "pv_001.difficulty.extreme.0.script_file_name=sample.dsc\n"
         "pv_001.difficulty.extreme.0.hand_item.19=FAN_BOTH\n"
         "pv_001.difficulty.extreme.1.script_file_name=sample.dsc\n"
         "pv_001.difficulty.extreme.1.hand_item.00=PV_PICK_RED_R\n";
  std::ofstream(dir / "sample.dsc") << "sample";
  const auto rom = Rom::Open(dir);
  const auto& song = rom.songs.at(0);
  Require(song.charts.size() == 3, "chart count");
  for (const auto& chart : song.charts) {
    SlotNames expected{{0, "MIC_L"}, {19, "MIC_R"}};
    if (chart.label == "EXTREME")
      expected = {{19, "FAN_BOTH"}};
    if (chart.label == "EX EXTREME")
      expected = {{0, "PV_PICK_RED_R"}};
    Require(song.ForChart(chart).hand_items == expected, "hand item override");
  }
  Require(song.Choose()->hand_items == song.hand_items, "default hand map");
}

// 47 在被 42 遮住时仍会更新，42 清空时两侧分别恢复。零号键不能被当成空手。
void Equipment(const Rom& rom) {
  const auto table = LoadHandItemTable(rom);
  Song song;
  song.hand_items = {{0, "PV_PONPON_BOTH"},
                     {1, "FAN_BOTH"},
                     {2, "PV_PICK_RED_R"},
                     {3, "MIC_BLK_L"}};
  const auto generic = ResolveHandItem(rom, *table, song, 0, "MIK");
  const auto specific = ResolveHandItem(rom, *table, song, 0, "LEN:001");
  Require(generic.uid == 310 && generic.mesh[0].ends_with("_L__DIVSKN") &&
              specific.uid == generic.uid &&
              specific.mesh[0].ends_with("_L_LEN__DIVSKN") &&
              specific.mesh[1].ends_with("_R_LEN__DIVSKN") &&
              ResolveHandItem(rom, *table, song, 0, "KAI")
                  .mesh[1]
                  .ends_with("_R_KAI__DIVSKN"),
          "character-specific hand lookup");
  ChartTimeline tl;
  tl.hand_items = {{0, 0, 0, 0},  {0, 0, 1, 0},   {1, 0, -1, 1}, {2, 0, 1, 2},
                   {3, 0, -1, 3}, {4, 0, -1, -1}, {5, 0, 0, -1}, {5, 0, 1, -1}};
  auto props = PropTracks(rom, song, tl, {{0, "LEN"}});
  auto visible = [&](double time) {
    std::array<std::string, 2> meshes;
    SceneMatrix main{};
    PropTrack::Nodes nodes;
    for (const auto& prop : props)
      if (prop.Sample(time, nodes, main)) {
        Require(meshes.at(prop.hand).empty(), "two models on one hand");
        meshes.at(prop.hand) = prop.uid;
      }
    return meshes;
  };
  Require(
      visible(0) == specific.mesh && visible(2) == table->at("FAN_BOTH").mesh &&
          visible(3)[0] == table->at("MIC_BLK_L").mesh[0] &&
          visible(3)[1] == table->at("PV_PICK_RED_R").mesh[1] &&
          visible(4)[0] == specific.mesh[0] && visible(4)[1] == visible(3)[1] &&
          visible(5)[0].empty() && visible(5)[1].empty(),
      "42/47 independent hand layers");
}

// 直接比较右手 15 段 CMN 局部矩阵。47 不改握姿，42 覆盖，再清除后恢复普通手势。
void GripPriority(const Rom& rom) {
  using namespace anydiva::mot;
  auto song = *rom.Find(238);
  song.hand_items = {{1, "PV_PICK_RED_R"}};
  ChartTimeline tl;
  tl.hands = {{0, 0, 1, 5, 0, 1000}};
  tl.hand_items = {{0, 0, 1, 1}, {1, 0, -1, 1}, {2, 0, -1, -1}};
  Skeleton bank(rom, "CMN");
  Library library(rom, bank);
  const auto base = library.Get("PV238_SS_1P");
  const auto mic = library.Common("MIK", 198, "CMN_HAND_MIC");
  const auto pick = library.Get("CMN_HAND_PICK");
  Require(base && mic && pick, "hand motion fixture");
  PartialTracks track(library, rom, song, tl, 0, "MIK", bank);
  for (int second : {2, 1, 0}) {
    const auto& expected = second == 1 ? pick : mic;
    Values body{}, fingers{};
    base->Sample(second * 60, body);
    expected->Sample(expected->frames - 1, fingers);
    Pose pose;
    pose.Primary(bank, body);
    track.Apply(pose, bank, body, second, *base, second * 60);
    for (int i = 0; i < 15; ++i) {
      const auto& control = bank.controls[138 + i + i / 3];
      const auto matrix = Rotation(Read(fingers, control.offset));
      for (int j = 0; j < 16; ++j)
        Require(std::abs(pose.local[control.node][j] - matrix[j]) < 1e-5,
                "42/47 grip priority");
    }
  }
}

// 追帧首拍取请求，不叠加本拍倍率。切换显隐不应改变时基，迟到的请求可以解除上限。
void Dispatch() {
  const auto tl =
      Project({0x16030121, 1,      0,  25, 61,     1,  -1,     1,      1,
               42,         7,      61, 0,  1,      2,  1,      1,      100000,
               61,         0,      1,  1,  0,      1,  110000, 61,     0,
               1,          -1,     1,  1,  120000, 61, 1,      1,      2,
               1,          61,     0,  2,  2,      1,  1,      150000, 61,
               0,          1,      2,  -1, 61,     0,  1,      -1,     0,
               1,          151666, 61, 0,  1,      2,  -1,     1,      180000,
               61,         0,      1,  1,  -1,     1,  200000, 61,     0,
               1,          0,      -1, 1,  210000, 61, 0,      1,      2,
               1,          0});
  Require(tl.hand_items.at(0).performer == 1 &&
              ItemAnimationClock(tl.item_animations, 1, -1).Empty(),
          "61 negative key must only select actor");
  ItemAnimationClock clock(tl.item_animations, 0, 1);
  Require(!clock.At(.9).enabled && !clock.At(1).visible &&
              clock.At(1).limit == 29 && clock.At(1.499).frame == 29,
          "61 next sync or start");
  clock.Advance(.99, 0);
  clock.Advance(1.01, 1.2f);
  Require(clock.At(1.01).frame == 0, "61 restart not zero");
  clock.Advance(1.11, 4);
  clock.Advance(1.11, 4);
  Require(clock.At(1.11).visible && clock.At(1.11).frame == 4,
          "61 visibility or duplicate sampling advanced clock");
  clock.Advance(1.49, 30);
  Require(clock.At(1.49).frame == 29, "61 pre-sync frame exceeded");
  clock.Advance(1.51, 1.2f);
  const auto delayed = clock.At(1.51);
  Require(std::abs(delayed.frame - 30.6f) < 1e-4f && !delayed.visible &&
              delayed.limit == -1 && delayed.origin == 1,
          "61 delayed catch-up or same-time visibility");
  clock.Advance(1.81, 18.f);
  Require(clock.At(1.81).frame == 0 && !clock.At(1.81).visible,
          "61 reselect lost hidden bit");
  clock.Advance(2.12, 18.6f);
  Require(!clock.At(2.12).enabled && clock.At(2.12).visible,
          "61 sync resurrected stopped item");
  clock.Advance(1.11, 5);
  Require(std::abs(clock.At(1.11).frame - 6.6f) < 1e-4f,
          "61 reverse seek leaked live state");
  clock.Reset();
  Require(clock.At(1.51666).frame == 31.f, "61 script frame must round up");
}

// 公共段受两门最早的追帧限制，专有段只认相同门，不能提前派发未选分支。
void Branches() {
  const auto words = {
      0x16030121, 1,      0,  61, 0, 0, 1,      -1, 1, 50000, 25,     65, 1,
      1,          100000, 61, 0,  0, 2, 1,      65, 2, 1,     200000, 61, 0,
      0,          2,      1,  65, 0, 1, 300000, 61, 0, 0,     2,      1,  0};
  for (int branch : {1, 2}) {
    auto tl = Project(words, branch);
    ItemAnimationClock clock(tl.item_animations, 0, 0);
    Require(clock.At(0).origin == -.5 && clock.At(0).limit == 59 &&
                clock.At(.75).frame == (branch == 1 ? 75 : 59) &&
                clock.At(1.5).limit == -1,
            "61 branch pre-scan or negative audio origin");
  }
}

// 不同的演员来源、当前角色和装配预设。检查 59 的覆盖及回退，60 的 Y 补偿独立保留。
void SizeCache(const Rom& rom) {
  const auto tl = Project(
      {0x16030121, 1, 0,      25, 46, 2, 0, 0,      27, 1, 0,  0, 0,      60, 2,
       1,          1, 100000, 59, 2,  0, 1, 200000, 59, 2, 1,  1, 300000, 59, 2,
       2,          1, 400000, 59, 2,  3, 1, 500000, 59, 2, 75, 1, 600000, 59, 2,
       4075,       0});
  Song song;
  song.cast = {{0, "MIK"}, {1, "KAI"}, {2, "MEI"}};
  song.parts[2][1] = "PV272_HBN";
  song.performer_types = {{0, "VOCAL"}, {1, "VOCAL"}, {2, "PSEUDO_SAME"}};
  song.pseudo_same_ids[2] = 0;
  song.performer_sizes = {{0, "TALL"}, {1, "NORMAL"}, {2, "SHORT"}};
  MotionPlayer actor(rom, song, tl, 2, "LEN");
  auto check = [&](double t, float scale, float height) {
    Require(actor.Sample(t) && actor.MotionModel()[0] == scale,
            "59 wrong size or cache");
    const auto root = rig::Pos(actor.world[0]);
    const auto adjusted = rig::TransformPoint(actor.model, root);
    Require(std::abs(adjusted.y - root.y - height) < 5.e-6f,
            "59 explicit scale changed preset compensation");
  };
  check(0, 1.07f, .071732f);
  check(1, .96f, -.03859f);
  check(2, 1.f, 0.f);
  check(3, 1.f, 0.f);
  check(4, 1.07f, .071732f);
  check(5, .075f, .071732f);
  check(6, 4.075f, .071732f);
  check(1, .96f, -.03859f);
  // 原版 441 三个演员实测 1.07、1.07、1。中间的 PSEUDO_DEFAULT 未声明 size。
  const auto& source = *rom.Find(441);
  Song real;
  real.cast = source.cast;
  real.performer_types = source.performer_types;
  real.performer_sizes = source.performer_sizes;
  real.parts[1][1] = "PV272_HBN";
  const auto linked =
      Project({0x16030121, 1, 0,      25, 46, 1, 0, 0,      27, 1, 0, 0,
               0,          1, 100000, 59, 1,  0, 1, 200000, 59, 1, 3, 0});
  MotionPlayer pseudo(rom, real, linked, 1, "MIK");
  Require(pseudo.Sample(0) && pseudo.MotionModel()[0] == 1.07f &&
              pseudo.Sample(1) && pseudo.MotionModel()[0] == 1.f &&
              pseudo.Sample(2) && pseudo.MotionModel()[0] == 1.07f,
          "59 pseudo performer did not inherit mounted TALL");

  // 238 的两名 GUEST 同拍切到标准体型，然后经模式 3 各自恢复 PLAY_CHARA。
  const auto& ensemble = *rom.Find(238);
  const auto show = ChartTimeline::Load(ensemble.Choose()->path);
  for (int slot : {1, 2}) {
    MotionPlayer guest(rom, ensemble, show, slot, ensemble.cast.at(slot));
    const float mounted = slot == 1 ? .96f : 1.07f;
    for (double t : {4.13, 4.14, 5.55, 5.57, 1.}) {
      const bool standard = t >= 4.13333 && t < 5.56666;
      Require(guest.Sample(t) &&
                  guest.MotionModel()[5] == (standard ? 1.f : mounted),
              "59 GUEST failed to restore PLAY_CHARA");
    }
  }
}

// 原版连续播放实测的纳秒时钟、演员倍率和 H+B8、H+C4。追帧当拍不能再加倍率。
void MeasuredClock(ItemAnimationClock& clock) {
  struct Sample {
    std::int64_t ns;
    float ratio, frame, limit;
  };

  constexpr Sample kSamples[] = {
      {1996910000, 0.f, 119.f, 119.f},
      {2013216000, .97992002964f, 120.792953491f, 215.f},
      {2030546000, 1.040040016f, 121.832992554f, 215.f},
      {3599272000, 0.f, 215.f, 215.f},
      {3616540000, 1.035840034f, 216.992385864f, 483.f},
      {3633178000, .998340011f, 217.990722656f, 483.f}};
  clock.Reset();
  for (const auto& sample : kSamples) {
    const double seconds = sample.ns / 1e9;
    clock.Advance(seconds, sample.ratio);
    const auto state = clock.At(seconds);
    Require(state.enabled && !state.visible && state.frame == sample.frame &&
                state.limit == sample.limit,
            "61 original dispatch timing, frame or upper limit");
  }
  Require(!clock.At(10.26).visible && clock.At(10.268441).visible &&
              !clock.At(10.369292).visible,
          "4 must update the item visibility bit without restarting playback");
  clock.Advance(184.29, 0);
  const float frozen = clock.At(184.29).frame;
  clock.Advance(184.311189, 1);
  Require(!clock.At(184.311189).enabled && clock.At(184.311189).frame == frozen,
          "61 stop must retain the last completed frame");
  clock.Reset();
}

// 按原版每次派发的实际时刻与演员倍率连续回放。复制已装配的时钟，保留常规测试的初态。
void ReplayClock(ItemAnimationClock clock, const fs::path& path) {
  std::ifstream input(path);
  Require(input.is_open(), "Cannot open ITEM_ANIM capture");
  int count = 0, frames = 0, limits = 0, visibility = 0, enabled = 0,
      origins = 0;
  float max_delta = 0;
  std::int64_t last = -1;
  for (std::string line; std::getline(input, line);) {
    std::istringstream row(line);
    std::int64_t ns, origin;
    float ratio, frame, limit;
    bool active, visible;
    if (!(row >> ns >> ratio >> active >> visible >> frame >> limit >>
          origin) ||
        !(row >> std::ws).eof() || ns <= last || (!count && ns != 0) ||
        !std::isfinite(ratio) || ratio < 0 || !std::isfinite(frame) ||
        !std::isfinite(limit)) {
      throw std::runtime_error("Invalid ITEM_ANIM capture row " +
                               std::to_string(count + 1));
    }
    ++count;
    last = ns;
    const double seconds = ns / 1e9;
    clock.Advance(seconds, ratio);
    const auto state = clock.At(seconds);
    frames += state.frame != frame;
    max_delta = std::max(max_delta, std::abs(state.frame - frame));
    limits += state.limit != limit;
    visibility += state.visible != visible;
    enabled += state.enabled != active;
    origins +=
        (state.enabled ? std::llround(state.origin * 1e9) : -1) != origin;
  }
  Require(input.eof() && count > 0, "Empty or unreadable ITEM_ANIM capture");
  std::cout << "PV441 " << count << " maxFrameDelta " << max_delta << ", frame "
            << frames << " limit " << limits << " visible " << visibility
            << " enabled " << enabled << " origin " << origins << '\n';
  Require(!frames && !limits && !visibility && !enabled && !origins,
          "ITEM_ANIM replay diverged from the original");
}

// 使用原始 ITMPV 归档验证时钟确实驱动道具挂点，避免只验证未接入播放器的数据结构。
void ActualProps(const Rom& rom, const char* capture) {
  for (const int id : {103, 441}) {
    const auto& source = *rom.Find(id);
    auto song = source.ForChart(*source.Choose());
    for (int branch : {1, 2}) {
      const auto tl = ChartTimeline::Load(song.Choose()->path, branch);
      ItemAnimationClocks clocks;
      auto props = PropTracks(rom, song, tl, song.cast, nullptr, &clocks);
      auto found =
          std::find_if(props.begin(), props.end(), [&](const auto& prop) {
            return prop.uid == song.pv_items.at(1) && prop.performer == 0;
          });
      Require(found != props.end() && clocks.size() == 1,
              "61 has no bound animation");
      auto& clock = *clocks.front();
      PropTrack::Nodes nodes;
      SceneMatrix main{};
      if (id == 441) {
        if (branch == 1 && capture)
          ReplayClock(clock, capture);
        MeasuredClock(clock);
        clock.Advance(1.99, 0);
        Require(
            clock.At(1.99).frame == 119 && !found->Sample(1.99, nodes, main),
            "61 hidden pre-sync");
        clock.Advance(2.01, .5f);
        Require(std::abs(clock.At(2.01).frame - 120.6f) < 1e-4f &&
                    clock.At(2.01).limit == 215,
                "61 delayed dispatch");
        // 44 秒 61 已打开句柄，但 objhrc 根节点还不可见，两个条件必须同时满足。
        Require(clock.At(44.).visible && !found->Sample(44., nodes, main) &&
                    found->Sample(44.1, nodes, main) &&
                    !found->Sample(45., nodes, main),
                "61 live microphone visibility");
        SceneMatrix expected{};
        Require(found->Sample(44.1 + .5 / 60., nodes, expected),
                "61 reference microphone pose");
        clock.Advance(44.1, 1);
        clock.Advance(44.4, .5f);
        Require(found->Sample(44.4, nodes, main) && main == expected,
                "61 clock not consumed by hierarchy");
      } else {
        Require(clock.At(17.76665).frame == 1065 &&
                    clock.At(17.76666).frame == 1066 &&
                    !found->Sample(42.13333, nodes, main) &&
                    found->Sample(48.26666, nodes, main),
                "61 stand microphone");
      }
    }
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Require(argc == 2 || argc == 3, "Expected ROM path [PV441 capture]");
    DifficultyMap();
    Dispatch();
    Branches();
    const auto rom = Rom::Open(argv[1]);
    Equipment(rom);
    GripPriority(rom);
    SizeCache(rom);
    ActualProps(rom, argc == 3 ? argv[2] : nullptr);
    std::cout
        << "42/47 hand layers, 59 mounted sizes, 61 live clocks and real 103/238/441 clips passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
