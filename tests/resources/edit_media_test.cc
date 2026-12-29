#include <array>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

#include "gameplay/rhythm.h"
#include "resources/dsc.h"
#include "sprites/lyrics.h"

namespace {
using namespace anydiva;
constexpr int kHeader = 0x16030121;

// 合成数据也走正式的长度、分支和时间原点解析。
DscScript Script(std::initializer_list<int> words) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint32_t>(word) >> shift);
  return DscScript::Decode(bytes);
}

void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 主播放按派发时刻计毫秒，定位按脚本时间计帧。区分同拍覆盖、暂停、回退、清屏和运行模式。
void Lyrics() {
  auto script =
      Script({kHeader, 1,      100000, 25,
              24,      7,      -1,     1,
              200000,  34,     2,      60,
              65,      2,      34,     1,
              1,       65,     0,      1,
              350000,  34,     0,      450,
              1,       400000, 34,     std::numeric_limits<int>::min(),
              3,       1,      500000, 24,
              7,       1000,   0});
  auto normal = ChartTimeline::Project(script);
  auto success = ChartTimeline::Project(script, 2);
  auto& track = normal.lyrics;
  Require(track.size() == 5 && track[0].id == 7 && !track[0].duration &&
              track[1].id == 1 && track[1].duration == 60 && track[2].id < 0 &&
              track[3].id < 0,
          "24/34 lyric key origin or clear");
  LyricClock clock;
  clock.Advance(track, .5, 5);
  Require(clock.Key() == 7 && !clock.Deadline(), "ordinary LYRIC");
  clock.Advance(track, 1.025, 5);
  clock.Advance(track, 1.025, 5);
  clock.Advance(track, 1.084999999, 5);
  Require(clock.Key() == 1 && clock.Deadline() == 1085000000,
          "playback deadline moved or ignored delayed dispatch");
  clock.Advance(track, 1.085, 5);
  Require(clock.Key() == -1, "inclusive edit deadline");
  clock.Reset();
  clock.Advance(track, 1.5, 5);
  Require(clock.Key() == 1 && clock.Deadline() == 2000000000,
          "seek deadline ignored MUSIC_PLAY");
  clock.Advance(track, 2., 5);
  Require(clock.Key() == -1, "seek deadline");
  clock.Advance(track, 1.9, 5);
  Require(clock.Key() == 1, "backward seek");
  for (int mode : {1, 3, 4}) {
    clock.Reset();
    clock.Advance(track, .9, mode);
    clock.Advance(track, 2., mode);
    clock.Advance(track, 2.4, mode);
    Require(clock.Key() == 1, "regular playback auto-cleared");
    clock.Advance(track, 2.5, mode);
    Require(clock.Key() < 0, "explicit edit clear");
    clock.Advance(track, 4., mode);
    Require(clock.Key() == 7 && !clock.Deadline(),
            "ordinary lyric inherits expiry");
  }
  clock.Reset();
  clock.Advance(success.lyrics, 1., 5);
  Require(clock.Key() == 0 && clock.Deadline() == 1016666666,
          "same-time branch override or ns truncation");
  LyricAtlas atlas;
  atlas.mv[0].resize(1);
  atlas.game[1].resize(2);
  Require(atlas.Line(success, 1., false).size() == 1 &&
              atlas.Line(normal, 1., true).size() == 2 &&
              atlas.Line(normal, 2.5, true).empty(),
          "lyric atlas bypassed dispatch key");
}

// 两个相邻奖励段之间没有普通音符，第二段仍需从 10 分开始。鉴赏保留预扫位置而不启动计分。
void Chance() {
  auto script =
      Script({kHeader, 1, 0, 25, 58, 500,   82, 1,      82, 2,      6,  0, 0, 0,
              0,       0, 0, 0,  1,  50000, 82, 3,      1,  100000, 82, 1, 6, 0,
              0,       0, 0, 0,  0,  0,     1,  150000, 82, 3,      32, 0});
  for (int difficulty = 0; difficulty <= 4; ++difficulty) {
    for (int mode = 0; mode <= 8; ++mode) {
      auto chart = RhythmChart::Read(script, 1, difficulty, mode);
      const bool enabled = difficulty < 2 && ((1 << mode) & 0x15c) == 0;
      Require(chart.groups.size() == 2 &&
                  chart.groups[0].bonus_window == (difficulty < 2 ? 1 : 0) &&
                  chart.groups[1].bonus_window == (difficulty < 2 ? 2 : 0) &&
                  chart.groups[0].bonus == enabled &&
                  chart.groups[1].bonus == enabled,
              "interval scan or mode gate");
    }
  }
  auto game = RhythmGame::Replay(RhythmChart::Read(script, 1, 0), 0);
  Require(game.bonus_score == 20 && game.reference_score == 1020,
          "CHANCE leaked between sections");
  // 旧 26 只有一个事件字，不能读取紧随其后的操作码作为事件。
  auto old = Script({1, 0, 25, 26, 1, 28, 120,   0,  6, 0, 0,
                     0, 0, 0,  0,  0, 1,  50000, 26, 3, 0});
  Require(RhythmChart::Read(old, 1, 0).groups.at(0).bonus,
          "legacy MODE_SELECT");
}

// 102 清除两个槽的显示模式后再尝试选择。缺失槽、-1 和访问器回退是三个不同的结果。
void Movies() {
  auto timeline = ChartTimeline::Project(
      Script({kHeader, 1,      0,   25, 67, 1,      68,     1,  1,
              100000,  102,    1,   2,  1,  200000, 102,    -1, 1,
              1,       300000, 68,  1,  1,  400000, 102,    0,  2,
              1,       500000, 68,  2,  1,  600000, 102,    1,  1,
              1,       700000, 102, 8,  1,  1,      800000, 68, 1,
              1,       900000, 102, 1,  1,  102,    0,      7,  1,
              1000000, 102,    1,   1,  67, 1,      68,     1,  0}));
  constexpr std::array<bool, 2> both{true, true};
  auto cut = timeline.MovieSlotsAt(1.5, both);
  Require(cut.selected == 1 && cut.slots[0].display == 0 &&
              cut.slots[1].display == 2 && cut.slots[1].update_only &&
              cut.slots[1].seconds == .5,
          "second movie update");
  auto clear = timeline.MovieSlotsAt(2., both);
  Require(clear.selected == 1 && clear.slots[0].display == 0 &&
              clear.slots[1].display == 0 && clear.slots[1].running,
          "cut -1 lost selection or stopped decoder");
  auto resume = timeline.MovieSlotsAt(3., both);
  Require(resume.slots[1].display == 1 && resume.slots[1].seconds == 2.,
          "MOVIE_DISP current slot");
  Require(timeline.MovieAt(1.5) == std::pair{1.5, 0} &&
              timeline.MovieAt(3.) == std::pair{3., 1} &&
              timeline.MovieAt(4.5) == std::pair{4.5, 2} &&
              !timeline.MovieSlotsAt(5., both).slots[0].update_only,
          "single-source playback or mode-2 route");
  auto second = timeline.MovieSlotsAt(6., both);
  Require(second.slots[1].seconds == 5. && second.slots[1].display == 1 &&
              second.slots[0].display == 0,
          "switch restarted movie");
  auto fallback = timeline.MovieSlotsAt(7., both);
  Require(fallback.selected == 8 && fallback.slots[0].display == 1 &&
              timeline.MovieSlotsAt(8., both).slots[0].display == 0,
          "raw slot and fallback accessor conflated");
  auto invalid = timeline.MovieSlotsAt(9., both);
  Require(invalid.selected == 0 && invalid.slots[0].display == 0 &&
              invalid.slots[1].display == 0,
          "invalid mode retained visible slot");
  auto restart = timeline.MovieSlotsAt(10., both);
  Require(restart.selected == 0 && restart.slots[0].display == 1 &&
              restart.slots[0].seconds == 10. && restart.slots[1].display == 0,
          "same-time PLAY/SHOW ordering");
  auto gated = timeline.MovieSlotsAt(1.5, both, false);
  Require(gated.slots[1].display == 0 && gated.slots[1].seconds == .5,
          "closed display gate stopped clock");
}

// 在忽略指令的参数里放入合法操作码，验证四类消费者均依照描述符长度跳过。
void Skipped() {
  auto script =
      Script({kHeader, 1,  0,  25,  10, 1,  2,   12, 6,  7, 8,  9, 10, 11, 15,
              14,      16, 24, 1,   2,  17, 0,   0,  35, 6, 1,  2, 3,  1,  45,
              20,      1,  92, 102, 1,  1,  100, 1,  2,  3, 24, 7, -1, 0});
  auto timeline = ChartTimeline::Project(script);
  Require(script.commands.size() == 13 && timeline.lyrics.size() == 1 &&
              timeline.lyrics[0].id == 7 && timeline.movies.empty() &&
              timeline.hands.empty() && timeline.cameras.empty() &&
              timeline.fields.empty() &&
              RhythmChart::Read(script).groups.empty(),
          "ignored instructions changed cursor or created state");
}
}  // namespace

int main() {
  try {
    Lyrics();
    Chance();
    Movies();
    Skipped();
    std::cout << "DSC edit media and 9 cursor-only commands passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
