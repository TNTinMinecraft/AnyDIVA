#include "actors/item_animation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "actors/assets.h"
#include "actors/props.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

// 测试既检查命令投影，也检查最终送给 bgfx 的道具顶点。
void Require(bool value, const char* message) {
  if (!value)
    throw std::runtime_error(message);
}

// 合成脚本保留同一 TIME 下的原始字序，所有事件走正式的解码和分支选择。
ChartTimeline Project(std::initializer_list<int> words, int branch = 1) {
  std::vector<std::uint8_t> data;
  for (int word : words)
    for (int i = 0; i < 32; i += 8)
      data.push_back(static_cast<std::uint32_t>(word) >> i);
  return ChartTimeline::Project(DscScript::Decode(data), branch);
}

// 同刻先换演员再检查键，负键也改变后续 42 的目标。附着只接受整数 1。
void AttachKeys() {
  const auto tl = Project(
      {0x16030121, 1,  0, 25, 85, 1,  -1, 1, 42, 8,      85, 0, 0, 1, 1,
       100000,     85, 0, 0,  0,  85, 0,  1, 1,  85,     1,  0, 1, 1, 200000,
       85,         0,  0, 1,  85, 0,  0,  2, 1,  300000, 85, 0, 0, 1, 0});
  Require(tl.hand_items.at(0).performer == 1 && tl.item_attachments.size() == 7,
          "85 negative key must still select an actor");
  ItemBinding binding(tl.item_attachments, 0, 0);
  Require(binding.FollowsActor(-1) && binding.FollowsActor(.99999) &&
              !binding.FollowsActor(1) && !binding.FollowsActor(2) &&
              binding.FollowsActor(3) && !binding.FollowsActor(1.5),
          "85 exact key, strict value, same-tick order or rewind");
  Require(ItemBinding(tl.item_attachments, 1, 0).FollowsActor(2) &&
              ItemBinding(tl.item_attachments, 0, 7).FollowsActor(2),
          "85 crossed an actor or animation boundary");
}

// 用正下标验证 Steam 实谱未经过的分支。合法重选、越界、句柄失效和负值有不同语义。
void InstrumentSelection() {
  const auto words = {
      0x16030121, 1,      0,  25,     37,   0,  91,     1,      1000, 0,
      0,          0,      0,  42,     7,    61, 0,      1,      1,    -1,
      1,          50000,  76, 0,      500,  91, 2,      1000,   0,    0,
      0,          0,      1,  100000, 44,   0,  1,      150000, 44,   1,
      1,          200000, 76, 0,      0,    1,  250000, 76,     5,    500,
      1,          300000, 76, 1,      1850, 1,  350000, 76,     -2,   500,
      1,          400000, 76, 0,      1000, 76, -1,     1250,   44,   1,
      1,          500000, 37, 4,      76,   0,  600,    37,     0,    65,
      2,          76,     0,  1000,   65,   0,  0};
  const auto tl = Project(words);
  const std::array clips{InstrumentClip{5, 51}, InstrumentClip{0, 91, false}};
  auto frames = [](int) { return 601; };
  InstrumentTrack track(tl, 0, true, clips, frames);
  const auto start = track.At(.5);
  Require(!track.At(.49999).enabled && start.enabled && start.visible &&
              start.frame == 30 && start.rate == .5f,
          "76 lost MOT phase or command order");
  Require(!track.At(1).visible && track.At(1.5).visible &&
              track.At(1.5).FrameAt(1.5, clips[0]) == 15,
          "44 restarted a hidden loop or discarded overshoot");
  Require(track.At(2).frame == 90 && track.At(2).FrameAt(2.2, clips[0]) == 45,
          "76 reselect and zero rate");
  Require(track.At(2.5).selected == 0 && !track.At(2.5).enabled &&
              track.At(3).selected == 1 && !track.At(3).enabled &&
              track.At(3.5).ActiveRequest() && track.At(3.5).selected == -2,
          "76 stale or out-of-range selection");
  auto clear = track.At(5);
  Require(!clear.ActiveRequest() && !clear.enabled && clear.selected == -1 &&
              clear.rate == 1.25f && tl.hand_items.at(0).index == 7 &&
              tl.item_animations.at(0).mode == 1,
          "76 cleared another channel");
  Require(InstrumentTrack(tl, 0, false, clips, frames).Events().empty(),
          "76 accepted a missing actor");
  const auto extra = InstrumentTrack(tl, 4, true, clips, frames).At(5);
  Require(extra.ActiveRequest() && !extra.enabled && extra.selected == -1,
          "76 used a fourth instrument group");
  Require(
      InstrumentTrack(Project(words, 2), 0, true, clips, frames).At(5).enabled,
      "76 success branch");
}

// 在原始 103 谱面反复进出四个边界。85 不改 61 的开关、节点和动画起点。
void StandMic(const Rom& rom) {
  const auto& song = *rom.Find(103);
  const std::array<std::pair<double, double>, 4> windows{{{63.85, 65.36666},
                                                          {67.16666, 69.53333},
                                                          {90.93333, 94.86666},
                                                          {144.86666, 148.0}}};
  int scripts = 0;
  for (const auto& chart : song.charts) {
    if (!chart.exists)
      continue;
    ++scripts;
    for (int branch : {1, 2}) {
      auto tl = ChartTimeline::Load(chart.path, branch);
      Require(tl.item_attachments.size() == 9, "missing PV103 attachment cue");
      auto tracks = PropTracks(rom, song.ForChart(chart), tl, {{0, "MEI"}});
      tl.item_attachments.clear();
      auto original = PropTracks(rom, song.ForChart(chart), tl, {{0, "MEI"}});
      auto locate = [&](auto& all) -> PropTrack& {
        for (auto& item : all)
          if (item.uid == song.pv_items.at(1) && item.performer == 0)
            return item;
        throw std::runtime_error("ITMPV103_1P animation not bound");
      };
      auto& mic = locate(tracks);
      auto& unchanged = locate(original);
      PropTrack::Nodes nodes, expected;
      SceneMatrix main, reference;
      for (const auto& [a, b] : windows)
        for (double time : {b, a, b - .00001, a - .00001, a + .125, b + .125}) {
          const auto view = mic.evaluate(time, nodes, main);
          const auto prior = unchanged.evaluate(time, expected, reference);
          Require(
              view.visible && prior.visible && nodes.size() == 7 &&
                  view.follows_actor == (time >= a && time < b) &&
                  prior.follows_actor &&
                  view.casts_shadow == prior.casts_shadow &&
                  nodes == expected && main == reference,
              "85 restarted local time, changed visibility or missed a boundary");
        }
      Require(!mic.evaluate(42.13333, nodes, main).visible &&
                  mic.evaluate(48.26666, nodes, main).visible &&
                  !mic.evaluate(48.26666, nodes, main).follows_actor,
              "61 visibility leaked into attachment");
    }
  }
  Require(scripts == 3, "PV103 chart inventory");
  std::cout << "85: " << scripts
            << " charts x 2 branches x 4 windows, 7 nodes\n";
}

// 原版麦克风的演员根几乎没有位移。额外在内存脚本中插入 62，
// 强制暴露漏乘或双乘演员矩阵。原始文件和真实的 61、85 保持不变。
void MeshDisplacement(const Rom& rom) {
  const auto* source = rom.Find(103);
  const auto& chart = *source->Choose();
  auto song = source->ForChart(chart);
  std::ifstream input(chart.path, std::ios::binary);
  std::vector<std::uint8_t> data{std::istreambuf_iterator<char>(input), {}};
  const auto tl = ChartTimeline::Load(chart.path);
  Actors original(rom, song, tl, "");
  const auto op =
      std::find_if(tl.script.commands.begin(), tl.script.commands.end(),
                   [](const auto& c) { return c.op == 61; });
  Require(op != tl.script.commands.end(), "missing ITEM_ANIM");
  const std::array<std::uint8_t, 20> offset{62, 0, 0,   0, 0, 0,
                                            0,  0, 238, 2, 0, 0};
  data.insert(data.begin() + op->offset, offset.begin(), offset.end());
  auto shifted_tl = ChartTimeline::Project(DscScript::Decode(data));
  Actors shifted(rom, song, shifted_tl, "");
  int samples = 0;
  float peak = 0;
  for (double time : {64., 66., 68., 91., 145., 148.2, 64.}) {
    original.Sample(time);
    shifted.Sample(time);
    const bool attached = time == 64 || time == 68 || time == 91 || time == 145;
    const auto& a = original.scene;
    const auto& b = shifted.scene;
    int before = samples;
    for (std::size_t i = 0; i < a.batches.size(); ++i) {
      auto& item = a.batches[i];
      if (!item.is_prop || item.transforms.empty())
        continue;
      Require(!b.batches[i].transforms.empty() &&
                  item.cast_shadow == b.batches[i].cast_shadow,
              "85 changed a shadow or visibility");
      for (std::size_t j = 0; j < item.vertices.size(); ++j) {
        const auto& x = item.vertices[j];
        const auto& y = b.batches[i].vertices.at(j);
        const float error = std::abs((y.x - x.x) - (attached ? .75f : 0.f)) +
                            std::abs(y.y - x.y) + std::abs(y.z - x.z);
        Require(error < .00001f, "85 actor transform missing or applied twice");
        peak = std::max(peak, error);
        ++samples;
      }
    }
    Require(samples > before, "no microphone mesh submitted");
  }
  std::cout << "85 + 62: " << samples << " vertex samples, peak L1 "
            << peak * 1000 << " mm\n";
}

// 现有 Steam 曲库所有 76 均为清除。逐条与脚本参数、前序演员和下一条 61 交叉检查。
void InstrumentCorpus(const Rom& rom) {
  int scripts = 0, entries = 0, hands = 0, next_item = 0;
  std::array<int, 3> counts{};
  std::set<int> rates;
  for (int pv = 436; pv <= 443; ++pv) {
    const auto* song = rom.Find(pv);
    Require(song, "missing instrument song");
    for (const auto& chart : song->charts) {
      if (!chart.exists)
        continue;
      ++scripts;
      for (int path : {1, 2}) {
        auto timeline = ChartTimeline::Load(chart.path, path);
        const auto& script = timeline.script;
        std::size_t cursor = 0;
        for (std::size_t i = 0; i < script.commands.size(); ++i) {
          const auto& c = script.commands[i];
          if (!c.Enabled(path) || c.op != 76)
            continue;
          const auto args = script.Args(c);
          const auto& previous = script.commands.at(i - 1);
          auto actor = script.Args(previous)[0];
          const auto& event = timeline.instruments.at(cursor++);
          Require(previous.op == 37 && event.performer == actor &&
                      args[0] == -1 && event.index == -1 &&
                      event.rate == args[1] * .001f && !event.display_only &&
                      timeline.routed[i],
                  "76 wrong actor/rate");
          if (path == 2)
            continue;
          ++entries;
          ++counts.at(actor);
          rates.insert(args[1]);
          const auto& prior = script.commands.at(i - 2);
          if (prior.op == 42 && script.Args(prior)[0] > 0) {
            ++hands;
            const auto key = script.Args(prior)[0];
            Require(std::any_of(timeline.hand_items.begin(),
                                timeline.hand_items.end(),
                                [&](auto h) {
                                  return h.time == event.time &&
                                         h.performer == actor && h.index == key;
                                }),
                    "76 removed the current hand item");
          }
          const auto& after = script.commands.at(i + 1);
          if (after.op == 61 && after.tick == c.tick &&
              script.Args(after)[0] == actor) {
            ++next_item;
            Require(std::any_of(timeline.item_animations.begin(),
                                timeline.item_animations.end(),
                                [&](auto a) {
                                  return a.time == event.time &&
                                         a.performer == actor &&
                                         a.animation == script.Args(after)[1];
                                }),
                    "76 consumed the next 61");
          }
        }
        Require(cursor == timeline.instruments.size(), "unexpected 76 event");
      }
    }
  }
  std::cout << "76: " << scripts << " charts, " << entries << " commands, "
            << hands << " positive hand keys, " << next_item << " adjacent 61, "
            << rates.size() << " rates\n";
  Require(scripts == 30 && entries == 478 &&
              counts == std::array<int, 3>{166, 162, 150} && hands == 196 &&
              next_item == 24 && rates.size() == 39,
          "76 corpus changed");
}

// 独立乐器使用实际 Auth3D，前插无效 UID，验证下标在校验后按入池顺序计算。
void LoadedInstrument(const Rom& rom) {
  const auto* source = rom.Find(103);
  auto song = source->ForChart(*source->Choose());
  auto* mic = rom.Auth("ITMPV103_1P");
  Require(mic != nullptr, "missing instrument fixture");
  song.charts.at(0).instrument_auth[0] = {-1, mic->uid};
  auto tl = Project({0x16030121, 1,  0,   25,     61,     0,   2, 1,
                     -1,         37, 0,   76,     0,      500, 1, 100000,
                     44,         0,  1,   200000, 44,     1,   1, 300000,
                     76,         -1, 500, 1,      400000, 44,  1, 0});
  InstrumentTracks instruments;
  auto tracks = PropTracks(rom, song, tl, {{0, "MEI"}}, &instruments);
  Require(instruments.at(0) && instruments.at(0)->At(2.5).enabled &&
              !instruments.at(0)->At(4).ActiveRequest() && !instruments.at(1),
          "76 active and cleared script state not exposed after loading");
  Require(tracks.size() == 1, "invalid instrument UID took a slot");
  auto real = ChartTimeline::Load(song.charts.front().path);
  auto regular = PropTracks(rom, *source, real, {{0, "MEI"}});
  PropTrack::Nodes nodes, expected;
  SceneMatrix a, b;
  auto& item = tracks.front();
  Require(!item.Sample(1.5, nodes, a) && !item.Sample(4, nodes, a) &&
              item.Sample(2.5, nodes, a) &&
              regular.at(0).Sample(1.25, expected, b) && a == b &&
              nodes == expected,
          "76 half rate, visibility, clear or rewind");
  std::cout
      << "76 synthetic activation: original 7-node A3DA at half speed passed\n";
}
}  // namespace

// 不传参数运行独立测试，指定 ROM 时同时核对原始资源。
int main(int argc, char** argv) {
  try {
    AttachKeys();
    InstrumentSelection();
    if (argc > 1) {
      const auto rom = Rom::Open(argv[1]);
      InstrumentCorpus(rom);
      StandMic(rom);
      LoadedInstrument(rom);
      MeshDisplacement(rom);
    }
    std::cout << "Independent instruments and actor binding passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
