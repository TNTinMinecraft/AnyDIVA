#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "actors/props.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

// 失败消息带曲目和取样条件，便于单独检查对应的 AUTH3D 成员。
void Require(bool valid, const char* message) {
  if (!valid)
    throw std::runtime_error(message);
}

// 同一网格的演员与场次分别持有轨道。负槽是内部标识，不依赖装载顺序。
struct Instances {
  const PropTrack* personal{};
  std::vector<const PropTrack*> field;
};

// 仅借用本次装配的轨道。个人槽为 -1 时，该物件必须完全由场次驱动。
Instances Find(const std::vector<PropTrack>& tracks, std::string_view uid,
               int slot, std::size_t field_count) {
  Instances result;
  for (const auto& track : tracks) {
    if (track.uid != uid)
      continue;
    Require(track.hand == -1, "A3DA instance interpreted as a hand item");
    if (track.performer < 0) {
      result.field.push_back(&track);
    } else {
      Require(track.performer == slot && !result.personal,
              "wrong personal slot or duplicate personal instance");
      result.personal = &track;
    }
  }
  Require((result.personal != nullptr) == (slot >= 0),
          "personal instance missing or fabricated");
  Require(result.field.size() == field_count,
          "field HRC lost or duplicated for shared mesh");
  return result;
}

// 帧号来自资源的 60 Hz 脚本时间轴。采样器需要相对 MUSIC_PLAY 的秒数。
struct Sample {
  SceneMatrix root{};
  bool visible{}, shadow{};

  Sample(const PropTrack& track, const ChartTimeline& timeline, int frame) {
    PropTrack::Nodes nodes;
    auto state =
        track.evaluate(frame / 60. - timeline.music_start, nodes, root);
    visible = state.visible;
    shadow = state.casts_shadow;
  }
};

// RINMIC_01_01_ 是 1P 的麦克风，_03_ 到 _07_ 在同一个场次中各有一条位置曲线。
void Microphones(const std::vector<PropTrack>& tracks,
                 const ChartTimeline& timeline) {
  const auto microphones = Find(tracks, "ITMPV641_RINMIC_01__DIVSKN", 0, 5);
  Require(!Sample(*microphones.personal, timeline, 2730).visible &&
              Sample(*microphones.personal, timeline, 5410).visible,
          "641 personal microphone timing");
  std::vector<float> positions;
  for (const auto* microphone : microphones.field) {
    const Sample pose(*microphone, timeline, 2730);
    Require(pose.visible && !Sample(*microphone, timeline, 5410).visible,
            "641 field microphone timing");
    positions.push_back(pose.root[12]);
  }
  std::sort(positions.begin(), positions.end());
  constexpr std::array kExpectedX = {-.100978f, -.088773f, -.033906f, .074164f,
                                     .089826f};
  for (std::size_t i = 0; i < kExpectedX.size(); ++i)
    Require(std::abs(positions[i] - kExpectedX[i]) < .002f,
            "641 microphone instances share a transform");
}

// MAGCUP_01_02_ 和 2P 的 MAGCUP_01 有独立的可见区间，中间只有一段重叠。
void Cups(const std::vector<PropTrack>& tracks, const ChartTimeline& timeline) {
  const auto cups = Find(tracks, "ITMPV737_MAGCUP_01__DIVSKN", 1, 1);
  const auto& field = *cups.field.front();
  Require(Sample(field, timeline, 2000).visible &&
              !Sample(*cups.personal, timeline, 2000).visible &&
              !Sample(field, timeline, 5480).visible &&
              Sample(*cups.personal, timeline, 5480).visible,
          "737 cup visibility leaked between field and actor");
  const Sample table(field, timeline, 5410);
  const Sample actor(*cups.personal, timeline, 5410);
  Require(table.visible && actor.visible &&
              std::abs(table.root[12] + .711895f) < .002f &&
              std::abs(actor.root[12] - .215679f) < .002f,
          "737 simultaneous cups lost their own transforms");
}

// 两个 HOOS_01 的层级名也相同。演员隐藏广播只作用于个人句柄，场次 32 仍需投影。
void Hose(const std::vector<PropTrack>& tracks, const ChartTimeline& timeline) {
  const auto hose = Find(tracks, "ITMPV602_HOOS_01__DIVSKN", 1, 1);
  const auto& field = *hose.field.front();
  const Sample pose(field, timeline, 4200);
  Require(!Sample(*hose.personal, timeline, 4200).visible && pose.visible &&
              pose.shadow && std::abs(pose.root[12] + 1.5f) < .001f,
          "602 field hose lost to hidden personal handle");
  Require(!Sample(field, timeline, 4189).visible &&
              Sample(field, timeline, 4190).visible &&
              Sample(field, timeline, 4249).visible &&
              !Sample(field, timeline, 4250).visible,
          "602 field hose escaped field 32");
}

// ITMPV 前缀不能代替 xP 槽。两个场次片段中的三件道具不应创建任何 61 时钟。
void Luggage(const std::vector<PropTrack>& tracks,
             const ChartTimeline& timeline, const ItemAnimationClocks& clocks) {
  Require(!timeline.item_animations.empty() && clocks.empty(),
          "268 field-only clips consumed personal animation cues");
  const auto bag = Find(tracks, "ITMPV268_CARRYBAG_01__DIVSKN", -1, 1);
  const auto stick = Find(tracks, "ITMPV268_JIDORIBOU_01__DIVSKN", -1, 1);
  const auto phone = Find(tracks, "ITMPV268_SPHONE_01__DIVSKN", -1, 1);
  Require(!Sample(*bag.field.front(), timeline, 301).visible &&
              Sample(*bag.field.front(), timeline, 302).visible &&
              Sample(*phone.field.front(), timeline, 301).visible &&
              !Sample(*phone.field.front(), timeline, 302).visible &&
              Sample(*stick.field.front(), timeline, 1700).visible &&
              !Sample(*stick.field.front(), timeline, 1800).visible,
          "268 object visibility does not follow field clips");
}

// 使用实际谱面重建两个分支，不合成任何演员、场次或剪辑绑定。
void Check(const Rom& rom, int id, int branch) {
  const auto* source = rom.Find(id);
  Require(source && source->Choose(), "missing test song or chart");
  const auto song = source->ForChart(*source->Choose());
  const auto timeline = ChartTimeline::Load(song.Choose()->path, branch);
  ItemAnimationClocks clocks;
  const auto tracks =
      PropTracks(rom, song, timeline, song.cast, nullptr, &clocks);
  switch (id) {
    case 641:
      Microphones(tracks, timeline);
      break;
    case 737:
      Cups(tracks, timeline);
      break;
    case 602:
      Hose(tracks, timeline);
      break;
    case 268:
      Luggage(tracks, timeline, clocks);
      break;
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Require(argc == 2, "Expected ROM path");
    const auto rom = Rom::Open(argv[1]);
    for (int id : {641, 737, 602, 268})
      for (int branch : {1, 2})
        Check(rom, id, branch);
    std::cout << "641/737/602 shared meshes and 268 field-only props passed "
                 "on both branches\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
