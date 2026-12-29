#include <bit>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "animation/motion.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

// 合成流也经完整的旧版改码和分支投影，避免向动画层手填规范化后的表情。
ChartTimeline Timeline(std::initializer_list<std::int32_t> words,
                       int branch = 1) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint32_t>(word) >> shift);
  return ChartTimeline::Project(DscScript::Decode(bytes), branch);
}

// 失败时保留具体的分发或姿态边界。
void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 旧 30 的第二个字独立选口型。现代 30 只有一个字，之后的指令必须保持对齐。
void Commands() {
  const auto legacy = Timeline({1, 0, 25, 30, 3, 4, 0});
  Require(legacy.faces.size() == 2 && legacy.faces[0].index == 53 &&
              legacy.faces[0].command == 30 && legacy.faces[1].index == 4 &&
              legacy.faces[1].command == 36 &&
              legacy.faces[1].milliseconds == 100,
          "legacy EDIT_FACE conversion and mouth");
  const auto words = {
      0x16030121, 1,  0,   25, 46, 2,  99, 7,  30, 77, 36, 42,   78,     0, 100,
      80,         0,  100, 80, 1,  -1, 19, 2,  0,  1,  -1, 1000, 40,     0, 40,
      1,          65, 1,   40, 2,  65, 2,  40, -1, 65, 0,  1,    100000, 0};
  for (int branch : {1, 2}) {
    const auto tl = Timeline(words, branch);
    const auto& cues = tl.faces;
    Require(cues.size() == 12 && cues[0].index == 77 &&
                cues[0].BlendSeconds() == 0. && cues[1].index == 42 &&
                cues[1].BlendSeconds() == .1,
            "modern EDIT_FACE or EDIT_MOUTH word count");
    for (const auto& cue : cues)
      Require(cue.performer == 2 && cue.weight == 1000, "AIM selection");
    Require(cues[2].BlendSeconds() ==
                    100.f * std::bit_cast<float>(0x3d75c290u) / 60. &&
                cues[3].BlendSeconds() == 100.f * .001f * 60.f / 60. &&
                cues[4].BlendSeconds() < 0. && cues[5].BlendSeconds() == .1,
            "edit blend precision or negative duration");
    for (int i = 0; i < 3; ++i) {
      const auto& automatic = cues[6 + 2 * i];
      const auto& lid = cues[7 + 2 * i];
      Require(automatic.command == 56 && automatic.index == (i == 0) &&
                  lid.command == 18 && lid.index == (i == 2 ? 1 : 2) &&
                  lid.BlendSeconds() == 0.,
              "EDIT_EYELID blink, branch or pose order");
    }
  }
}

// 实际装配 MIK，比较 201 个节点。负时长应即时切换，不应误用普通 19 的默认过渡。
// 失误仅屏蔽下一条口型，144 例外。预读、回跳、重试不能污染常规口型。
void Actor(const Rom& rom) {
  Song song;
  song.cast[0] = "MIK";
  song.parts[0][1] = "CMN_HAND_RESET";
  auto tl = Timeline(
      {0x16030121, 1,      0,  25,     30,     0,  40,     1,   1,      100000,
       80,         0,      -1, 1,      200000, 36, 1,      1,   205000, 80,
       4,          100,    1,  300000, 19,     0,  0,      2,   0,      1000,
       1,          400000, 80, 0,      100,    1,  500000, 40,  2,      1,
       600000,     40,     1,  1,      700000, 78, 22,     100, 1,      800000,
       30,         -1,     80, 43,     0,      1,  900000, 0});
  tl.motions.push_back({0, 0, 1, 0});
  MotionPlayer normal(rom, song, tl, 0, "MIK");
  MotionPlayer live(rom, song, tl, 0, "MIK");
  // 手动提交两次权重 0 作为独立对照，不改 HE (p0=4)。
  auto muted = tl;
  for (auto& cue : muted.faces)
    if (cue.command == 36 || cue.command == 19)
      cue.weight = 0;
  MotionPlayer control(rom, song, muted, 0, "MIK");
  auto pose = [](MotionPlayer& actor, double t) {
    Require(actor.Sample(t), "missing CMN_HAND_RESET");
    return actor.world;
  };
  const auto neutral = pose(normal, 0.);
  const auto singing = pose(normal, 1.);
  Require(neutral != singing && singing == pose(normal, 1.2),
          "negative EDIT_MOUTH_ANIM did not switch immediately");
  live.SetSinging(1., false);
  for (double t : {.5, 1., 1.9, 2.04, 2.075, 2.16, 3.})
    Require(pose(live, t) == pose(control, t),
            "mute envelope or 144 exception");
  Require(pose(normal, 2.04) != pose(live, 2.04) &&
              pose(normal, 3.) != pose(live, 3.) &&
              pose(normal, 2.16) == pose(live, 2.16),
          "mouth gate did not reach real clips");
  Require(pose(live, 4.2) != pose(control, 4.2), "prefetch ignored miss");
  live.SetSinging(3.25, true);
  for (double t : {3.5, 4.05, 4.2, 2.04, 4.2})
    Require(pose(live, t) == pose(control, t),
            "release or rewind after prefetch");
  live.ResetPhase();
  Require(pose(live, 2.04) == pose(normal, 2.04), "retry kept previous miss");
  const auto open = pose(normal, 4.2);
  Require(pose(normal, 5.) != open && pose(normal, 6.) == open &&
              pose(normal, 7.2) != open,
          "eyelid and expression clips not applied");
  tl.faces.back().index = 9;
  tl.faces[tl.faces.size() - 2].index = 23;
  MotionPlayer reset(rom, song, tl, 0, "MIK");
  Require(pose(normal, 8.) == pose(reset, 8.), "fallback to slots 131 and 6");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Commands();
    if (argc > 1)
      Actor(Rom::Open(argv[1]));
    std::cout << "Edit expression, mouth, blink and vocal feedback passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
