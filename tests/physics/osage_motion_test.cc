#include "physics/osage_motion.h"

#include <bit>
#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

#include "animation/motion_internal.h"
#include "physics/osage_transition.h"
#include "physics/solver_common.h"
#include "physics/step_units.h"
#include "resources/dsc.h"
#include "resources/rom.h"

using namespace anydiva;
using namespace anydiva::rig;

namespace {
// 失败消息同时用于无资源的构造样本和真实 ROM 集成检查。
void Require(bool ok, const char* why) {
  if (!ok)
    throw std::runtime_error(why);
}

// 只容许单精度采样和三角函数的舍入误差。
bool Near(float a, float b) {
  return std::abs(a - b) < 1.e-6f;
}

// 同一动作由多个演员和多个分支复用。只选择本槽实际触发的参数，起点不能随播放游标变化。
void ProfileKeys() {
  Song song;
  song.id = 4;
  song.parts[0][1] = "clip_a";
  song.parts[1][2] = "clip_b";
  ChartTimeline tl;
  tl.motions = {{0, 0, 1, 1, 0},
                {1, 0, 1, 1, 9.9996f},
                {2, 0, 1, 1, 10.0002f},
                {3, 0, 1, 1, 0, 500},
                {4, 1, 2, 1, 8}};
  const auto plan = OsageProfiles::Collect(song, tl, 0);
  Require(plan.performance == "PV004" && plan.starts.size() == 1 &&
              plan.starts.at("CLIP_A") == std::set<int>{0, 10},
          "Profile frame selection");
  Require(tl.motions[3].SkinFrame() == -1 &&
              OsageProfiles::MotionKey("TEST", -1) == "TEST" &&
              OsageProfiles::MotionKey("TEST", 0) == "TEST_0",
          "Missing frame and zero frame conflated");
  // 同名不同舞台共用整数帧，分支未引用的其他槽不能混入准备列表。
  song.osage_init[0] = {"CLIP_A", "STAGE_A", 13};
  song.osage_init[1] = {"clip_a", "STAGE_B", 13};
  song.osage_init[2] = {"clip_A", "", -1};
  song.osage_init[3] = {"CLIP_B", "", 4};
  const auto prepared = OsageProfiles::Collect(song, tl, 0);
  Require(prepared.starts.size() == 1 &&
              prepared.starts.at("CLIP_A") == std::set<int>{0, 10, 13},
          "Raw initialization keys lost, rounded or shared across actors");
  const Rom missing;
  Require(OsageProfiles::Collect(song, tl, 0, &missing).starts == plan.starts,
          "Unresolved initialization motion was queued");
}

// 第二版 MOTHEAD 的静态表位于动作记录 +0x14，所有偏移都相对内嵌表。
// 两条候选的权重独立于模式；最后一条恰好读到文件末尾。
void PreparationModes() {
  constexpr int kBase = 32;
  std::array<std::uint8_t, kBase + 192> data{};
  auto word = [&](int p, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      data.at(kBase + p + i) = std::uint8_t(value >> (i * 8));
  };
  word(-kBase, 2);
  word(-kBase + 4, kBase);
  word(12, 16);
  word(16, 32);
  word(52, 64);
  word(64, 7);  // 其他类型不能写入 +1A20。
  word(68, 128);
  word(76, 128);
  word(84, 164);
  word(88, 0xffffffff);
  word(128, 2);
  word(164, 1);
  auto decode = [&] { return OsageMotion::Decode(data, 0); };
  Require(decode().PreparationMode() == -1, "Zero weight selected a mode");
  word(164 + 0x16, 0x8000);
  Require(decode().Sequential() && decode().Preparations().empty(),
          "Static mode depended on a timed event list");
  word(128 + 0x16, 1);
  Require(decode().PreparationMode() == -1,
          "Ambiguous weighted modes guessed a selector");
  word(128, 1);
  Require(decode().Sequential(), "Identical weighted modes lost");
  word(164 + 0x16, 0);
  word(128, 0xfffe);
  Require(decode().PreparationMode() == -2 && !decode().Sequential(),
          "Mode was not a signed 16-bit field");
  word(128, 2);
  Require(decode().PreparationMode() == 2 && !decode().Sequential(),
          "Mode 2 treated as a sequential motion");
  word(128, 1);
  word(56, 100);
  word(100, 0x40);
  word(112, 0xffffffff);
  Require(decode().Sequential() && decode().SuppressDefaultZero(),
          "Static and timed records overwrote each other");
  // 损坏静态表只能让该分支回到默认值，不得丢失另一张表的有效指令。
  for (int bad : {-1, 0, 165, std::numeric_limits<int>::max()}) {
    word(76, bad);
    Require(decode().PreparationMode() == -1 && decode().SuppressDefaultZero(),
            "Invalid selector payload affected timed records");
  }
  for (int bad : {-1, 0, 185, std::numeric_limits<int>::max()}) {
    word(52, bad);
    Require(decode().PreparationMode() == -1 && decode().SuppressDefaultZero(),
            "Invalid static table affected timed records");
  }
  word(52, 184);
  word(184, 0);
  word(188, 128);
  Require(decode().PreparationMode() == -1,
          "Unterminated static record accepted");
}

// 只改变模式和动作总长。两路波形共用一个周期，时钟仍按输入 delta 前进。
void LoopFrequency() {
  std::array<std::uint8_t, 304> data{};
  auto word = [&](int p, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      data.at(p + i) = std::uint8_t(value >> (i * 8));
  };
  auto scalar = [&](int p, float value) {
    word(p, std::bit_cast<std::uint32_t>(value));
  };
  word(12, 16);
  word(16, 32);
  word(52, 64);
  word(56, 80);
  word(68, 120);
  word(72, 0xffffffff);
  word(120, 1);
  word(120 + 0x16, 1);
  word(80, 0x3e);
  word(88, 160);
  word(92, 0x4b);
  word(100, 240);
  word(104, 0xffffffff);
  data[160 + 7] = 1;  // 组外力用余弦。
  data[240 + 5] = 2;  // 统一重力用正弦。
  for (int p : {160, 240}) {
    scalar(p + 8, .01f);
    scalar(p + 20, 1);
    scalar(p + 44, 1);
  }
  const auto loop = OsageMotion::Decode(data, 0);
  OsageMotion::Playback state;
  loop.Advance(state, 30, {}, .25f, false, 121);
  Require(Near(state.Get(0).force.x, .01f) &&
              Near(state.gravity_override.current.force.x, .02f) &&
              state.channels[0].phase_age == 30.25f &&
              state.gravity_override.phase_age == 30.25f,
          "Frequency scale leaked into phase clocks");
  // 同一零帧信号回绕时沿用时钟，不能把上一次计算的频率乘回原始键。
  loop.Advance(state, 0, {}, .75f, true, 121);
  Require(state.channels[0].phase_age == 31.f &&
              state.gravity_override.phase_age == 31.f &&
              Near(state.Get(0).force.x, .009869104f),
          "Wrapped frequency or retained phase changed");
  for (int frames : {-1, 0, 1, 61, 65536}) {
    state = {};
    loop.Advance(state, 30, {}, 1, false, frames);
    Require(Near(state.Get(0).force.x, 0) &&
                Near(state.gravity_override.current.force.x, .01f),
            "Invalid or one-second cycle changed the base frequency");
  }
  word(120, 2);
  const auto fixed = OsageMotion::Decode(data, 0);
  state = {};
  fixed.Advance(state, 30, {}, 1, false, 121);
  Require(Near(state.Get(0).force.x, 0), "Non-looping frequency was scaled");
  // 508440 是本次编辑动作的运行时覆盖，不能改写静态表或下一次普通播放。
  state = {};
  fixed.Advance(state, 30, {}, .25f, false, 121, true);
  Require(!fixed.Sequential() && Near(state.Get(0).force.x, .01f) &&
              Near(state.gravity_override.current.force.x, .02f) &&
              state.channels[0].phase_age == 30.25f,
          "EDIT_MOTION_F frequency did not follow frames minus one");
  fixed.Advance(state, 0, {}, .75f, true, 121, true);
  Require(state.channels[0].phase_age == 31.f &&
              state.gravity_override.phase_age == 31.f &&
              Near(state.Get(0).force.x, .009869104f),
          "Edit loop reset the oscillator on natural wrap");
  state = {};
  fixed.Advance(state, 30, {}, 1, false, 121);
  Require(Near(state.Get(0).force.x, 0) && fixed.PreparationMode() == 2,
          "Edit loop leaked to the next instance or load-time selection");

  // 两个通道都没有零帧事件。准备帧为末帧时，首个零帧仍需沿用上一段的末键。
  // 过渡时钟初值为准备帧减键帧，只能由真正的首步增加。
  word(120, 1);
  word(84, 117);
  word(96, 118);
  word(160, 5);
  const auto late = OsageMotion::Decode(data, 0);
  late.PrimeSequence(state, 119);
  const auto& group = state.channels[0];
  const auto& gravity = state.gravity_override;
  Require(state.motion_id == 0 && state.frame == -1 && group.next == 1 &&
              group.installed == 1 && group.phase_age == 2 &&
              group.blend_age == 2 && gravity.next == 1 &&
              gravity.installed == 1 && gravity.phase_age == 1 &&
              gravity.blend_age == 1 && group.current.active &&
              gravity.current.active && Length2(group.current.force) == 0 &&
              Length2(gravity.current.force) == 0 && !group.previous.active &&
              !gravity.previous.active,
          "Sequence priming evaluated a key or inherited old outputs");
  late.Advance(state, 0, {}, 1.f, false, 121);
  Require(state.frame == 0 && group.next == 1 && gravity.next == 1 &&
              group.phase_age == 3 && group.blend_age == 3 &&
              gravity.phase_age == 2 &&
              Near(group.current.force.x, .009972609f) &&
              Near(gravity.current.force.x, .01052336f),
          "First step discarded or evaluated primed keys twice");
  late.Advance(state, 0, {}, 1.f, true, 121);
  Require(group.next == 0 && gravity.next == 0 && group.phase_age == 4 &&
              gravity.phase_age == 3,
          "Natural wrap failed to rebuild event cursors");
  late.PrimeSequence(state, 117);
  Require(group.installed == 1 && group.phase_age == 0 && !gravity.installed &&
              !gravity.current.active,
          "Priming applied a future gravity event");
  late.PrimeSequence(state, -1);
  Require(state.motion_id == -1 && !group.installed,
          "Invalid preparation frame retained a key");
}

// 静态 0x44 与类型 0 可共存。逐帧 0x41 的缺省、负值和零值分别具有不同优先级。
void PreparationOverrides() {
  std::array<std::uint8_t, 200> data{};
  auto word = [&](int p, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      data.at(p + i) = std::uint8_t(value >> (i * 8));
  };
  word(12, 16);
  word(16, 32);
  word(52, 64);
  word(68, 160);
  word(72, 0x44);
  word(76, 152);
  word(80, 0x44);
  word(84, 196);
  word(88, 0xffffffff);
  word(160, 1);
  word(160 + 0x16, 1);
  auto decode = [&] { return OsageMotion::Decode(data, 0); };
  Require(decode().Sequential() && decode().PreparationIterations() == -1,
          "Zero static count replaced the actor default");
  word(152, 120);
  for (int count : {0, -1, 65536, std::numeric_limits<int>::max()}) {
    word(196, count);
    Require(decode().PreparationIterations() == 120,
            "Invalid count displaced an earlier override");
  }
  word(196, 180);
  Require(decode().PreparationIterations() == 180 && decode().Sequential(),
          "Last positive static count was lost");
  word(84, 197);
  Require(decode().PreparationIterations() == -1,
          "Truncated iteration override read past EOF");
  word(84, 196);
  word(56, 96);
  word(96, 0x41);
  word(108, 0x41);
  word(116, 188);
  word(120, 0x41);
  word(128, 192);
  word(132, 0xffffffff);
  word(188, 0xffffffff);
  const auto head = decode();
  const auto events = head.Preparations();
  Require(events.size() == 3, "Missing preparation override events");
  auto iterations = [&](int i) {
    return physics_detail::WarmupIterations(head.PreparationIterations(),
                                            events[i].iterations);
  };
  Require(iterations(0) == 60 && iterations(1) == 180 && iterations(2) == 0,
          "Incorrect timed and static preparation priority");
}

// 0x40@0 与显式 0x41@0 可以同时存在。迟到时保留帧内顺序，空载荷默认
// 预演 60 轮，显式零则保留零，不读取截断记录末尾。
void PreparationEvents() {
  std::array<std::uint8_t, 144> data{};
  auto word = [&](int p, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      data.at(p + i) = std::uint8_t(value >> (i * 8));
  };
  word(12, 16);
  word(16, 32);
  word(56, 64);
  word(64, 0x40);
  word(76, 0x41);
  word(80, 5);
  word(84, 140);
  word(88, 0x41);
  word(100, 0x41);
  word(104, 5);
  word(108, 136);
  word(112, 0x41);
  word(116, 9);
  word(120, 141);
  word(124, 0xffffffff);
  word(136, 35);
  const auto motion = OsageMotion::Decode(data, 0);
  const auto events = motion.DuePreparations({}, 10);
  Require(motion.SuppressDefaultZero() && events.size() == 3 &&
              events[0].frame == 0 && events[0].iterations == 60 &&
              events[1].frame == 5 && events[1].iterations == 0 &&
              events[2].frame == 5 && events[2].iterations == 35,
          "Preparation order or zero suppression");
  OsageMotion::Playback state;
  motion.Advance(state, 0, {});
  Require(motion.DuePreparations(state, 4.99).empty() &&
              motion.DuePreparations(state, 5.25).size() == 2,
          "Preparation callback arrived at the wrong time");
  motion.Advance(state, 6, {});
  Require(motion.DuePreparations(state, 0).size() == 1 &&
              motion.DuePreparations(state, 6).empty(),
          "Preparation callback rewind or pause");
}

// 组号有符号，开关按非零判真。用乱序记录和表尾两字节区分读越界、撤销及同帧覆盖。
void BoundEvents() {
  std::array<std::uint8_t, 256> data{};
  auto word = [&](int p, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      data.at(p + i) = std::uint8_t(value >> (i * 8));
  };
  word(12, 16);
  word(16, 32);
  word(56, 64);
  int cursor = 64;
  auto key = [&](int frame, int payload) {
    word(cursor, 0x4a);
    word(cursor + 4, frame);
    word(cursor + 8, payload);
    cursor += 12;
  };
  word(240, 0x00008000);  // 组 0 开、组 0 关。
  word(244, 0x010d01ff);  // 组 -1 和 13 均无效。
  word(248, 0x01080008);  // 组 8 关、组 8 开。
  word(252, 0x020c000c);  // 组 12 关、组 12 开，末键恰好两字节。
  key(11, 242);
  key(5, 240);
  key(5, 250);
  key(5, 248);
  key(5, 252);
  key(5, 254);
  key(-1, 240);
  key(0, 244);
  key(0, 246);
  key(7, 0);
  key(7, 255);
  key(7, -1);
  word(cursor, 0xffffffff);
  const auto head = OsageMotion::Decode(data, 0);
  Require(head.Count() == 0 && !head.SkipBoundAt(0, 0) &&
              !head.SkipBoundAt(4.99, 0) && head.SkipBoundAt(5, 0) &&
              head.SkipBoundAt(10.99, 0) && !head.SkipBoundAt(11, 0) &&
              head.SkipBoundAt(5, 0),
          "Bound key order, invalid payload or rewind");
  Require(head.SkipBoundAt(0, 0, true) && !head.SkipBoundAt(11, 0, true) &&
              !head.SkipBoundAt(0, 0),
          "Loop must retain the last bound flag only until the next write");
  Require(!head.SkipBoundAt(5, 1) && !head.SkipBoundAt(5, 8) &&
              head.SkipBoundAt(5, 12) && head.SkipBoundAt(11, 12) &&
              !head.SkipBoundAt(9, -1) && !head.SkipBoundAt(9, 13),
          "Bound key did not respect group or in-frame order");
  Require(head.SkipBoundAt(4.99999999, 0) && !head.SkipBoundAt(-1, 0) &&
              !head.SkipBoundAt(std::numeric_limits<double>::quiet_NaN(), 12) &&
              !head.SkipBoundAt(std::numeric_limits<double>::infinity(), 12) &&
              !head.SkipBoundAt(std::numeric_limits<double>::max(), 12) &&
              !OsageMotion{}.SkipBoundAt(5, 0),
          "Invalid bound query or motion clock mismatch");
}

// 截断、逆序和同刻记录均使用内存样本，避免错误读越过 MOTHEAD 表尾。
void Fixture() {
  std::vector<std::uint8_t> data(16 + 256);
  auto word = [&](int p, std::uint32_t x) {
    for (int i = 0; i < 4; ++i)
      data.at(16 + p + i) = std::uint8_t(x >> (i * 8));
  };
  auto scalar = [&](int p, float v) {
    word(p, std::bit_cast<std::uint32_t>(v));
  };
  word(-16, 2);
  word(-12, 16);
  word(4, 726);
  word(8, 726);
  word(12, 16);
  word(16, 32);
  word(56, 64);
  word(64, 0x3e);
  word(68, 10);
  word(72, 128);
  word(76, 0x3e);
  word(80, 30);
  word(84, 192);
  word(88, 0x4f);
  word(92, 10);
  word(96, 120);
  word(100, 0x4f);
  word(104, 10);
  word(108, 121);
  word(112, 0xffffffff);
  word(120, 0x00ff0605);
  word(128, 10);
  word(132, 0x0301);
  scalar(136, .1f);
  scalar(140, -1.f);
  scalar(144, 0.f);
  scalar(128 + 52, 3);
  scalar(128 + 56, .5f);
  word(192, 2);
  word(196, 0xff01);
  scalar(200, 1.f);
  scalar(192 + 52, 999);
  scalar(192 + 56, 2);
  auto motion = OsageMotion::Decode(data, 726);
  Require(motion.Count() == 2 && !motion.Sample(1, 9).active &&
              !motion.Sample(-1, 100).active,
          "Invalid MOTHEAD group");
  Require(!OsageMotion::Decode(data, 0).Count(), "Motion ID resolved as index");
  auto first = motion.Sample(1, 15);
  Require(first.active && first.space == 3 && first.gain == .5f &&
              Near(first.strength, 1.f + 12.f / 11.f) &&
              Near(first.force.x, .6f / 11.f) &&
              Near(first.force.y, -1.2f / 11.f),
          "Missing eased effector");
  auto second = motion.Sample(1, 31);
  // 18D1AE2C 空间超界会安装禁用记录，即使载荷的倍率和时长不为零。
  Require(!motion.Sample(1, 30).active && !second.active && second.space == 6 &&
              second.force.x == 0 && second.strength == 1 && second.gain == 1,
          "Invalid space did not disable the entire force record");
  Require(motion.CollisionAt(10) == 6 && motion.CollisionAt(9.5) == -1,
          "Same-tick collision order");

  // 第一键在空间 3 中旋转到世界 Y，重力补偿在旋转之后施加。第二键转到空间 5，
  // 其 q 独立混合。改变上一键的关节方向不应再次旋转被冻结的世界向量。
  word(128, 0);
  word(132, 0x01800301);  // 18D1AE69 非零即可，不要求 +6 恰好等于 1。
  scalar(140, 0.f);
  scalar(148, 1.f);
  scalar(160, .5f);
  scalar(172, 1.f);
  word(196, 0x0501);
  scalar(200, .01f);
  scalar(208, .03f);
  scalar(192 + 56, 1.f);
  word(192 + 60, 4);
  auto oriented = OsageMotion::Decode(data, 726);
  OsageMotion::Playback state{};
  OsageMotion::Spaces spaces;
  spaces.fill(Identity());
  spaces[3] = RotZ(1.57079632679f);
  oriented.Advance(state, 10, spaces, 19.f);
  Require(Near(state.Get(1).force.y, .25f + solver::kGravity),
          "Wrong wave or gravity axis");
  oriented.Advance(state, 29, spaces);
  const auto checkpoint = state;
  const float old_y = state.Get(1).force.y;
  spaces[3] = Identity();
  oriented.Advance(state, 30, spaces);
  const auto blended = state.Get(1);
  Require(Near(blended.force.x, -.01f) &&
              Near(blended.force.y, old_y * 2 / 3) &&
              Near(blended.force.z, .01f / 3) && Near(blended.gain, .6f),
          "Previous world force changed");
  oriented.Advance(state, 34, spaces);
  state = checkpoint;
  oriented.Advance(state, 30, spaces);
  Require(
      Length2(state.Get(1).force - blended.force) == 0 && !state.Get(13).active,
      "Effector checkpoint changed");
  word(92, 32);
  word(72, 0);
  auto reordered = OsageMotion::Decode(data, 726);
  Require(reordered.Count() == 1 && reordered.CollisionAt(31.9) == 6 &&
              reordered.CollisionAt(32) == 5,
          "Null payload or unordered collision table");
  // 最后一条 0x4B 刚好到文件末尾。零向量必须生效，FF 则撤销替代且不影响 13 个外力分组。
  word(64, 0x4b);
  word(72, 204);
  word(76, 0x4b);
  word(84, 128);
  word(128, 60);
  word(132, 255);
  word(204, 0);
  word(208, 0);
  for (int offset = 212; offset < 256; offset += 4)
    word(offset, 0);
  auto global = OsageMotion::Decode(data, 726);
  global.Advance(state, 10, spaces);
  Require(state.gravity_override.current.active &&
              Length2(state.gravity_override.current.force) == 0 &&
              !state.Get(0).active && !state.Get(13).active,
          "Zero gravity override ignored");
  global.Advance(state, 30, spaces);
  Require(!state.gravity_override.current.active,
          "Gravity override did not stop immediately");
  word(72, 205);
  Require(OsageMotion::Decode(data, 726).Count() == 1,
          "Truncated gravity cue accepted");
  word(56, 0x7fffffff);
  Require(!OsageMotion::Decode(data, 726).Count(),
          "Invalid command offset accepted");
}

// 只放步长指令，保证无外力的动作也能调整物理。最后一个有效负载恰好占满文件末四字节。
void StepFixture() {
  std::vector<std::uint8_t> data(192);
  auto word = [&](int offset, std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
      data.at(offset + i) = std::uint8_t(v >> (8 * i));
  };
  word(4, 3);
  word(8, 3);
  word(12, 16);
  word(16, 32);
  word(56, 64);
  auto key = [&](int index, int frame, int offset, float scale) {
    int at = 64 + 12 * index;
    word(at, 0x42);
    word(at + 4, frame);
    word(at + 8, offset);
    word(offset, std::bit_cast<std::uint32_t>(scale));
  };
  key(0, 45, 160, -1.f);
  key(1, 20, 164, -1.f);
  key(2, 20, 168, .3f);
  key(3, 30, 172, 0.f);
  key(4, 40, 176, std::numeric_limits<float>::quiet_NaN());
  key(5, 50, 188, 2.f);
  word(136, 0xffffffff);
  const auto motion = OsageMotion::Decode(data, 3);
  Require(!motion.Count() && Near(motion.StepAt(19.9, .7f), .7f) &&
              Near(motion.StepAt(19.9999999), .3f) &&
              Near(motion.StepAt(50), 2.f),
          "Step order, float frame boundary or last payload");
  Require(Near(motion.StepAt(40), 0.f) &&
              Near(motion.StepAt(45, .1f, 42, .8f), .8f) &&
              Near(motion.StepAt(48, .1f, 42, .5f), .5f),
          "Zero step, invalid key or dynamic reset");
  Require(Near(motion.StepAt(25, .7f, 20), .7f) &&
              Near(motion.StepAt(25, .7f, 19), .3f) &&
              Near(motion.StepAt(50, .7f, 49), 2.f) &&
              Near(motion.StepAt(1, -1.f, 0, .75f), .75f),
          "Script and motion step arbitration");
  word(132, 189);
  Require(Near(OsageMotion::Decode(data, 3).StepAt(50), 1.f),
          "Truncated step payload accepted");
}

// 真实 PV082 的这组初始化发生在动作内部。只看 SET_MOTION 起始帧会漏掉该组 80 个成员。
void CheckInitialization(const Rom& rom) {
  const auto* song = rom.Find(82);
  Require(song && song->Choose(), "Missing initialization fixture");
  const auto timeline = ChartTimeline::Load(song->Choose()->path);
  const auto first = OsageProfiles::Collect(*song, timeline, 0, &rom);
  const auto second = OsageProfiles::Collect(*song, timeline, 1, &rom);
  constexpr auto kFirst = "PV082_UOL_00_C01_00A_P1";
  constexpr auto kSecond = "PV082_UOL_00_C01_00A_P2";
  Require(first.starts.at(kFirst) == std::set<int>{0, 380} &&
              second.starts.at(kSecond) == std::set<int>{0, 380} &&
              !first.starts.contains(kSecond) &&
              !second.starts.contains(kFirst),
          "Same-frame initialization keys were not isolated by motion");
  const auto member = ReadSettings(rom, OsageProfiles::MotionKey(kFirst, 380),
                                   "LUKITM703_ATAM_ZUJO_03__DIVSKN");
  Require(member.find("c_headdress_osg.root.force=0.010000") != member.npos,
          "Missing initialization member");
}

// 以同一动作的不同整数帧复查真实根表，参数解析与解算器共用，角度单位为弧度。
void CheckRootOverrides(const Rom& rom) {
  const auto read = [&](int frame, const char* object, const char* root) {
    std::istringstream input(ReadSettings(
        rom, OsageProfiles::MotionKey("PV219_GIRL", frame), object));
    solver::Parameters parameters;
    parameters.Parse(input);
    Require(parameters.data.contains(std::string(root) + ".root.force"),
            "Missing root profile");
    solver::Settings settings{};
    settings.Read(parameters, root, 8);
    return settings;
  };
  constexpr auto kHair = "MIKITM655_ATAM_ATAMA_155__DIVSKN";
  constexpr auto kRoot = "c_fhair_l_osg";
  const auto before = read(5528, kHair, kRoot);
  const auto middle = read(5570, kHair, kRoot);
  const auto after = read(5622, kHair, kRoot);
  Require(Near(before.angles.y, 0) && Near(middle.angles.y, solver::kPi / 6) &&
              Near(after.angles.y, solver::kPi / 12) &&
              Near(middle.air, .75f) && Near(middle.force, .055f) &&
              Near(middle.gain, .35f) && Near(middle.wind, .5f) &&
              Near(after.air, .7f) && Near(after.force, 0) &&
              Near(after.gain, 0) && Near(after.wind, 1.f),
          "Exact motion-frame parameters were merged");
  constexpr auto kLong = "LUKITM540_ATAM_ATAMA_40__DIVSKN";
  const auto zero =
      read(800, "MIKITM677_ATAM_ATAMA_177__DIVSKN", "c_himo_b_l_osg");
  Require(before.cancel < 0 && zero.cancel == 0 &&
              Near(read(1482, kLong, kRoot).cancel, .5f) &&
              Near(read(1930, kLong, kRoot).cancel, .71f),
          "Missing, zero and per-frame follow coefficients conflated");
}

// 同名根必须同时匹配装备。跟随槽的例外与 MOTHEAD 的实际收件槽互不影响。
void CheckEquipment(const OsageGroups& groups) {
  using Follow = OsageMotion::Follow;
  constexpr auto kHead = "KAIITM3025_ATAM_ATAMA_25__DIVSKN";
  Require(groups.Bind(kHead, "C_HATI_L_OSG", 1).follow == Follow::kOuter &&
              groups.Bind(kHead, "c_hati2_r_osg", 1).follow == Follow::kOuter &&
              groups.Bind(kHead, "c_fhair_l_osg", 1).follow == Follow::kHair &&
              groups.Bind("other", "c_hati_l_osg", 1).follow == Follow::kHair &&
              groups.Bind(kHead, "c_hati_l_osg", 2).follow == Follow::kOther,
          "Outer-follow exception leaked across roots or equipment");
  constexpr auto kMuffler = "KAIITM001_JOHA_OUTER_01__DIVSKN";
  const auto scarf = groups.Bind(kMuffler, "c_muffler_osg", 10);
  constexpr auto kTail = "HAKITM500_ATAM_ATAMA_00__DIVSKN";
  Require(scarf.force.part == 8 && scarf.follow == Follow::kOuter &&
              groups.Bind(kMuffler, "c_muffler_osg", 1).force.part == -1 &&
              groups.Bind(kTail, "c_tail_c_f_osg", 1).force.part == 2 &&
              groups.Bind(kTail, "c_tail_c_f_osg", 10).force.part == -1,
          "MOTHEAD force dispatched to the wrong equipment slot");
}

// 同一动作集可混合两种预演模式。按数据库解析实际演出动作，不以曲号判断。
void CheckPreparationModes(const Rom& rom) {
  Require(OsageMotion::Load(rom, "PV003", 338).Sequential() &&
              OsageMotion::Load(rom, "PV003", 336).PreparationMode() == -1 &&
              OsageMotion::Load(rom, "PV047", 1557).Sequential() &&
              !OsageMotion::Load(rom, "PV047", 1559).Sequential() &&
              OsageMotion::Load(rom, "EDT", 128).Sequential(),
          "Sequential selector incorrectly shared across a motion set");
  const auto looping = OsageMotion::Load(rom, "EDTF1", 2697);
  const auto fixed = OsageMotion::Load(rom, "PV051", 1698);
  Require(
      looping.Sequential() && looping.PreparationIterations() == 180 &&
          !fixed.Sequential() && fixed.PreparationIterations() == 180 &&
          fixed.Preparations().size() == 3 &&
          fixed.Preparations().front().iterations == 60 &&
          OsageMotion::Load(rom, "PV047", 1575).PreparationIterations() == 90 &&
          OsageMotion::Load(rom, "PV044", 1655).PreparationIterations() ==
              120 &&
          OsageMotion::Load(rom, "PV044", 1660).PreparationIterations() ==
              120 &&
          OsageMotion::Load(rom, "PV044", 1653).PreparationIterations() == -1,
      "Incorrect static iteration overrides");
  const auto* song = rom.Find(272);
  Require(song && song->Choose(), "Missing performance for mode check");
  const auto* entry = rom.Motion(song->Motion(0, 1, song->Choose()));
  Require(
      entry && entry->id == 5302 &&
          OsageMotion::Load(rom, entry->set, entry->id).PreparationMode() == -1,
      "Performance without a static selector acquired a loop");
}

// PV009 的首个片段含首尾重复的 253 帧。两组余弦的相位分别为 0 和半个 π，
// 单位关节矩阵下可在 63 帧与 126 帧直接复核事件的 Z 分量。
void CheckLoopFrequency(const Rom& rom) {
  const auto* song = rom.Find(9);
  Require(song && song->Choose(), "Missing looping performance");
  const mot::Skeleton source(rom, "CMN");
  mot::Library library(rom, source);
  const auto clip = library.Get(song->Motion(0, 1, song->Choose()));
  Require(clip && clip->motion_id == 362 && clip->frames == 253,
          "Loop frequency fixture changed");
  const auto head = OsageMotion::Load(rom, clip->set, clip->motion_id);
  OsageMotion::Spaces axes;
  axes.fill(Identity());
  for (int frame : {63, 126}) {
    OsageMotion::Playback state;
    head.Advance(state, frame, axes, 1, false, clip->frames);
    Require(Near(state.Get(0).force.z, frame == 63 ? -.002f : -.0016f) &&
                Near(state.Get(1).force.z, frame == 63 ? -.0016f : -.002f),
            "MOTHEAD frequency did not follow the real MOT period");
  }
}

// 原包里既有单帧禁用，也有同帧先禁用又撤销的事件。采样单位为动作局部帧。
void CheckBoundEvents(const Rom& rom) {
  const auto pulse = OsageMotion::Load(rom, "PV625", 4701);
  for (auto [frame, part] : {std::pair{3700, 9}, {4610, 0}, {7688, 0}}) {
    Require(!pulse.SkipBoundAt(frame - .5, part) &&
                pulse.SkipBoundAt(frame, part) &&
                !pulse.SkipBoundAt(frame + 1, part) &&
                pulse.SkipBoundAt(frame + .5, part),
            "One-frame bound switch missed on seek");
  }
  const auto multi = OsageMotion::Load(rom, "PV044", 1661);
  for (int part : {1, 5, 7}) {
    Require(multi.SkipBoundAt(370, part) && !multi.SkipBoundAt(400, part) &&
                multi.SkipBoundAt(440, part) && !multi.SkipBoundAt(560, part) &&
                multi.SkipBoundAt(399.5, part),
            "Separated bound intervals merged");
  }
  const auto same_frame = OsageMotion::Load(rom, "PV612", 4702);
  Require(same_frame.SkipBoundAt(4892, 0) && same_frame.SkipBoundAt(4892, 6) &&
              same_frame.SkipBoundAt(4892, 9) &&
              !same_frame.SkipBoundAt(4892, 11),
          "Same-frame bound cancellation lost");
}

// 使用真实动作的局部帧验证外力、碰撞索引以及按动作起点选择的装备覆盖。
void Integration(const Rom& rom) {
  CheckInitialization(rom);
  CheckRootOverrides(rom);
  CheckPreparationModes(rom);
  CheckLoopFrequency(rom);
  CheckBoundEvents(rom);
  int tested = 0;
  auto check = [&](const char* set, int id,
                   std::initializer_list<std::pair<double, int>> tests) {
    auto head = OsageMotion::Load(rom, set, id);
    for (auto [frame, expected] : tests) {
      Require(head.CollisionAt(frame) == expected,
              "Wrong MOTHEAD collision ID");
      ++tested;
    }
  };
  check("PV241", 5133, {{480.5, -1}, {481, 0}, {686, -1}});
  check("PV434", 4833, {{3070, 0}, {3373, -1}, {6677, 1}, {7055, -1}});
  check("PV614", 4686, {{0, 0}, {688, -1}, {7334, 1}, {7556, -1}});
  check("PV620", 3983,
        {{0, 0},
         {856, -1},
         {3666, 1},
         {6720, 2},
         {7038, 3},
         {11992, 4},
         {3847, -1}});
  check("PV620", 3984,
        {{0, 5},
         {1568, 6},
         {3325.5, 6},
         {3326, 9},
         {3402, -1},
         {7336, 7},
         {11992, 8},
         {10612, 5},
         {0, 5}});
  check("PV625", 4701, {{3860, 0}, {4450, -1}});
  // SET_PLAYDATA 的量化令局部时间略早于 1790，但骨架单精度取样已到达该键。
  // 同一动作还包含渐进和立即生效的两种增益大于 1 的外力。
  auto fins = OsageMotion::Load(rom, "PV219", 3022);
  // 片头先复位再写慢速，之后有恢复、重新减速和撤销。回跳后不能残留后半段的倍率。
  Require(Near(fins.StepAt(0), .3f) && Near(fins.StepAt(5880.31), .3f) &&
              Near(fins.StepAt(6633.9), .3f) && Near(fins.StepAt(6634), 1.f) &&
              Near(fins.StepAt(7180), .3f) &&
              Near(fins.StepAt(12624, .5f, 7304, .8f), .8f) &&
              Near(fins.StepAt(1331.79), .3f),
          "MOTHEAD step changed after seeking");
  const auto fast = OsageMotion::Load(rom, "PV206", 944);
  Require(Near(fast.StepAt(8442), 2.f) && Near(fast.StepAt(10882), 3.f) &&
              Near(fast.StepAt(11081), 1.f),
          "MOTHEAD fast step clipped");
  // 原版 4F1560 单列的波形作用于全部实时发链。核对正负峰值、关闭、回跳与分组外力并存。
  OsageMotion::Spaces axes;
  axes.fill(Identity());
  OsageMotion::Playback playback;
  auto gravity_at = [&](float frame) {
    // 离散查询使用新游标，首次到期时的相位直接取当前帧与事件起点之差。
    playback = {};
    fins.Advance(playback, frame, axes);
    return playback.gravity_override.current;
  };
  Require(Near(gravity_at(618).force.y, -.005f) &&
              Near(gravity_at(668).force.y, -.010f) &&
              Near(gravity_at(768).force.y, 0) &&
              playback.gravity_override.current.active,
          "Wrong gravity phase or frequency");
  Require(Near(gravity_at(4182).force.y, -.0025f) &&
              Near(gravity_at(5672).force.y, .004f) && playback.Get(0).active &&
              !gravity_at(6634).active && Near(gravity_at(5672).force.y, .004f),
          "Gravity stop or seek changed other tracks");
  for (int group : {0, 1}) {
    const auto at_key = fins.Sample(group, 1789.99995586);
    Require(fins.Sample(group, 1789.9).space == 2 && at_key.space == 4 &&
                at_key.strength == .75f,
            "MOT and force clock disagree");
    Require(Near(fins.Sample(group, 3030).gain, 1.05f) &&
                fins.Sample(group, 3070).gain == 1.05f &&
                fins.Sample(group, 8480).gain == 1.1f,
            "Amplified force was flattened");
  }
  // 0x3E 的两个时长分别位于 +0 和 +60。8590 在上一次 120 帧过渡尚未结束时打断。
  for (auto [frame, m, q] : {std::array{3000.f, .49508197f, 1.05f},
                             {3030.f, .34754098f, 1.05f},
                             {3080.f, .20491803f, 1.047541f},
                             {8500.f, 1.00826446f, 1.0983471f},
                             {8590.f, 1.756002f, .942700f}}) {
    auto value = fins.Sample(0, frame);
    Require(Near(value.strength, m) && Near(value.gain, q),
            "Incorrect interrupted MOTHEAD transition");
  }
  // 同一帧可以先广播后改发束。重复显示该帧不得覆盖之后写入的 DSC 系数。
  using Follow = OsageMotion::Follow;
  Follow follow;
  playback = {};
  auto follow_at = [&](float frame) {
    fins.UpdateFollow(follow, playback, frame, {});
    fins.Advance(playback, frame, axes);
  };
  follow_at(1608);
  Require(Near(follow.Resolve(Follow::kHair, -1), .8f) &&
              Near(follow.Resolve(Follow::kOuter, -1), .95f) &&
              Near(follow.Resolve(Follow::kHair, .09f), .09f),
          "Follow broadcast or fixed priority");
  follow.values[Follow::kHair] = 1;
  follow_at(1608);
  Require(follow.Resolve(Follow::kHair, .09f) == 1,
          "Duplicate follow event overwrote newer cue");
  follow_at(5622);
  Require(Near(follow.Resolve(Follow::kHair, -1), .6f) &&
              Near(follow.Resolve(Follow::kOuter, -1), .9f),
          "Follow groups merged");
  follow_at(4182);
  Require(follow.Resolve(Follow::kHair, -1) == 0 &&
              Near(follow.Resolve(Follow::kOuter, -1), .5f),
          "Follow rewind used future cue");
  Follow script_base;
  script_base.values[Follow::kHair] = .3f;
  fins.UpdateFollow(follow, playback, 100, script_base);
  Require(follow.Resolve(Follow::kHair, -1) == .3f &&
              follow.Resolve(Follow::kOuter, -1) == 0,
          "Rewind before first event retained future group");
  follow.values.fill(1.f);
  OsageMotion{}.UpdateFollow(follow, playback, 0, script_base);
  Require(follow.values == script_base.values,
          "Empty motion inherited previous broadcast");
  // 从片段中间载入。较新的 DSC 两组覆盖旧广播，但未指定分组的装备仍使用广播值。
  fins.UpdateFollow(follow, {}, 1650, script_base, 1610);
  Require(follow.Resolve(Follow::kHair, -1) == .3f &&
              follow.Resolve(Follow::kOuter, -1) == 0 &&
              Near(follow.Resolve(Follow::kOther, -1), .95f),
          "Earlier broadcast overwrote newer DSC input");
  auto turn = fins.Sample(0, 7770);
  Require(Near(turn.force.x, .001f) && Near(turn.force.y, .0005f) &&
              Near(turn.force.z, 0),
          "Incorrect MOTHEAD amplitude or bias");
  OsageGroups groups(rom);
  CheckEquipment(groups);
  auto g = groups.Resolve("hakitm500_atam_atama_00__divskn", "C_TAIL_C_F_OSG");
  Require(g.part == 2 && g.start == 8 &&
              groups.Resolve("missing", "missing").part == -1,
          "Incorrect osage category");
  auto base =
      ReadSettings(rom, "CMN_EDT_01_000A", "KAIITM031_JOHA_OUTER_31__DIVSKN");
  auto patch =
      ReadSettings(rom, "cmn_edt_01_011a", "meiitm036_joha_outer_36__divskn");
  auto patch2 =
      ReadSettings(rom, "pv272_hbn_8071", "mikitm001_joha_outer_01__divskn");
  auto performance =
      ReadSettings(rom, "PV002", "MIKITM072_JOHA_OUTER_72__DIVSKN");
  auto keyed = ReadSettings(rom, OsageProfiles::MotionKey("PV269_39M", 3301),
                            "MIKITM500_ATAM_ATAMA_00__DIVSKN");
  Require(!performance.empty() &&
              keyed.find("c_hair_br01_osg.root.rot_z=-53.") != keyed.npos,
          "Missing PV or start-frame SKP profile");
  Require(base.find("c_acce_osg.node.0.coli_r=") != base.npos &&
              patch.find("c_himo_b_l_osg.node.0.coli_r=") != patch.npos &&
              patch2.find("c_belt_osg.node.0.coli_r=0.040000") != patch2.npos,
          "Missing SKP motion override");
  Require(ReadSettings(rom, "missing", "object").empty(),
          "Unexpected motion override");
  std::cout << tested
            << " MOTHEAD checks, osage groups and all three SKP archives OK\n";
}
}  // namespace

int main(int argc, char** argv) try {
  ProfileKeys();
  PreparationModes();
  LoopFrequency();
  PreparationOverrides();
  PreparationEvents();
  BoundEvents();
  Fixture();
  StepFixture();
  if (argc > 1) {
    Integration(Rom::Open(argv[1]));
  }
  return 0;
} catch (const std::exception& e) {
  std::cerr << "osage_motion_test " << e.what() << '\n';
  return 1;
}
