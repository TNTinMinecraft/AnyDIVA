#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/render_params.h"

namespace {
using namespace anydiva;
using RGB = RenderParams::RGB;

// 保留失败用例的名称，便于从 CTest 输出直接定位场次或对应的 GPU 抓帧。
void Require(bool condition, const std::string& label) {
  if (!condition)
    throw std::runtime_error(label);
}

// 光向按归一化后的世界空间向量比较，拒绝 NaN 和无穷值。
void Direction(const RGB& actual, const RGB& expected,
               const std::string& label) {
  for (int k = 0; k < 3; ++k) {
    if (!(std::abs(actual[k] - expected[k]) < 0.00001f))
      throw std::runtime_error(label + " component " + std::to_string(k) +
                               " actual " + std::to_string(actual[k]));
  }
}

// 不依赖 ROM。用重复场号、未绑定的场次、同帧前后写灯和两条分支检验舞台边界的顺序。
void ScriptOrder() {
  const std::int32_t words[]{
      0x16030121, 1,      0,     25,     14, 1,      103, 7,      0,    0,
      88,         1000,   0,     0,      0,  88,     0,   1000,   0,    1,
      54,         700,    1,     100000, 14, 2,      1,   200000, 14,   88,
      1,          300000, 88,    0,      0,  1000,   0,   14,     3,    88,
      0,          0,      -1000, 1,      1,  400000, 65,  1,      14,   1,
      88,         -1000,  0,     0,      0,  65,     2,   88,     0,    -1000,
      0,          0,      65,    0,      1,  500000, 14,  1,      1,    600000,
      14,         3,      14,    1,      88, 0,      0,   1000,   0,    88,
      0,          1000,   0,     0,      1,  700000, 103, 9,      0,    0,
      104,        4,      0,     0,      14, 3,      88,  0,      1000, 0,
      0,          0};
  const auto bytes =
      std::span(reinterpret_cast<const std::uint8_t*>(words), sizeof words);
  Rom rom;
  rom.root = "__missing_light_state_rom__";
  Song song;
  song.fields = {{1, "STGUNIT_A"}, {2, "stgunit_a"}, {3, "STGUNIT_B"}};
  const auto script = DscScript::Decode(bytes);
  const RenderParams base;
  for (int branch : {1, 2}) {
    auto timeline = ChartTimeline::Project(script, branch);
    RenderParamTrack track(rom, song, timeline);
    for (bool toon : {false, true}) {
      auto at = [&](double t) { return track.Sample("", t, toon); };
      Direction(at(1).character.direction, {1, 0, 0}, "same stage");
      Direction(at(2).stage.direction, {0, 1, 0},
                "unmapped field retains stage");
      Direction(at(3).character.direction, base.character.direction,
                "position before stage change");
      Direction(at(3).stage.direction, {0, 0, -1},
                "position after stage change");
      Direction(at(4).character.direction,
                branch == 1 ? RGB{-1, 0, 0} : RGB{0, -1, 0}, "branch light");
      Direction(at(5).character.direction,
                branch == 1 ? RGB{-1, 0, 0} : base.character.direction,
                "return to previous stage");
      Direction(at(6).shadow_direction, {0, 1, 0},
                "last write after two same-frame changes");
      Direction(at(7).character.direction, {0, 1, 0},
                "new position independent of stale preset");
      Direction(at(7).stage.direction, base.stage.direction,
                "stage preset expired");
      Require(std::abs(at(7).saturation - .7f) < .00001f,
              "stage change reset unrelated visual");
      Direction(at(2.999).character.direction, {1, 0, 0}, "backward seek");
      Direction(at(3).shadow_direction, base.character.direction,
                "seek to boundary");
    }
    auto scoped = timeline.VisualAt(7, timeline.fields.size());
    Require(!scoped.chara && !scoped.stage && scoped.chara_position &&
                !scoped.stage_position,
            "per-channel preset and position ownership");
    Require(timeline.VisualAt(7).chara == 9, "unscoped visual history");
  }
}

// GPU Scene 常量的第 26、55 行分别为角色光和阴影光。原始抓帧来自 gpu_capture_20261224_154132。
void VerifyLight(const RenderParams& p, RGB expected, int capture) {
  auto label = "GPU " + std::to_string(capture);
  Direction(p.character.direction, expected, label + " character");
  Direction(p.shadow_direction, expected, label + " shadow");
}

// FT 先验证跨舞台重置，再倒退回同舞台内的 DSC 覆盖。开场初始光与场次探针并不相同。
void StageChanges(const Rom& rom, const Song& song,
                  const ChartTimeline& timeline) {
  RenderParamTrack track(rom, song, timeline);
  // 同一舞台可横跨多个灯光场。倒序采样，核验两套灯光表都保留原始舞台行号。
  int previous = -1;
  bool reused = false, changed = false;
  for (auto it = timeline.fields.rbegin(); it != timeline.fields.rend(); ++it) {
    const auto sample = track.Sample("", it->time);
    auto field = song.fields.find(sample.script.field);
    if (field == song.fields.end() || sample.script.stage_hidden)
      continue;
    const auto* stage = rom.FindStage(field->second);
    Require(stage && sample.stage_row == stage->row_index &&
                track.Sample("", it->time, true, false, true).stage_row ==
                    stage->row_index,
            "lost stage identity across lighting presets");
    reused |= previous == sample.stage_row;
    changed |= previous >= 0 && previous != sample.stage_row;
    previous = sample.stage_row;
  }
  Require(reused && changed, "missing repeated and changed stage coverage");
  const RGB stairs{-.68234444f, .42490023f, -.59486634f};
  const RGB scripted{-.23974839f, .62933958f, .73922420f};
  auto shot = track.Sample("", 74.407983);
  VerifyLight(shot, stairs, 16353);
  Direction(shot.stage.direction, {-.53699213f, .65685111f, -.52932614f},
            "GPU 16353 stage");
  for (int i = 0; i < 3; ++i) {
    const auto& row = shot.probe_rotation[i];
    RGB expected{};
    expected[i] = 1.f;
    Direction({row[0], row[1], row[2]}, expected, "GPU 16353 probe rotation");
  }
  VerifyLight(track.Sample("", 62.257936), scripted, 15715);
  VerifyLight(track.Sample("", 52.693803), {-.232391f, .236046f, .943545f},
              15222);
  VerifyLight(track.Sample("", 43.686167), scripted, 14761);
  VerifyLight(track.Sample("", 1.055657), {.368832f, .487810f, -.791204f},
              35316);
  VerifyLight(track.Sample("", 82.397652), stairs, 16777);
}

// 同一灯光片段的两种原版 NPR1 程序使用不同的颜色来源。切换 SSS 时只变颜色和 NPR 表。
void ScatterGroups(const RenderParamTrack& track) {
  const auto plain = track.Sample("", 18.554120, true, false);
  const auto scatter = track.Sample("", 19.611243, true, true);
  Require(plain.additional_light && !scatter.additional_light,
          "GPU 33738 / 29270 NPR flags");
  Direction(plain.character.diffuse, {1.15f, .97f, 1}, "GPU 33738 ADP diffuse");
  Direction(scatter.character.diffuse, {1, 1, 1}, "GPU 29270 SSS diffuse");
  Direction(scatter.shadow_direction, plain.shadow_direction,
            "SSS changed shadow direction");
  Require(scatter.probe_rotation == plain.probe_rotation,
          "SSS changed IBL rotation");
  Require(plain.npr[0] == RenderParams::RGBA{1.1f, 1, 1, .98f} &&
              plain.npr[1] == RenderParams::RGBA{0, .1f, .88f, .95f},
          "GPU 33738 nonsss constants");
  Require(scatter.npr[0] == RenderParams::RGBA{1, 1, 1, 1} &&
              scatter.npr[1] == RenderParams::RGBA{0, .18f, .3f, .3f} &&
              scatter.npr[4] == RenderParams::RGBA{0, .35f, 0, .2f},
          "GPU 29270 SSS constants");
  Require(track.Sample("", 25.267507, true, true).npr == scatter.npr,
          "GPU 29529 inherited SSS");
  Require(track.Sample("", 18.554120, true, false).npr == plain.npr,
          "ADP rewind after SSS");
  Require(track.Sample("", 18.554120, false, true).npr ==
              track.Sample("", 18.554120).npr,
          "MM scatter parameters reached FT");
}

// MM 场 6、10、26 没有 LIGHT 文件，须各自继承最近的 5、7、25。切换风格不应污染另一套参数。
void MissingLight(const Rom& rom, const Song& song,
                  const ChartTimeline& timeline) {
  RenderParamTrack track(rom, song, timeline);
  const RGB stage{-.42880705f, .47939107f, .76570815f};
  const RGB cut7{-.01378317f, .22220170f, .97490329f};
  auto later = track.Sample("", 43.917287, true);
  VerifyLight(later, {.21072145f, .41474888f, .88520056f}, 30484);
  Direction(later.stage.direction, stage, "GPU 30484 stage");
  VerifyLight(track.Sample("", 18.554120, true), cut7, 33738);
  auto inherited = track.Sample("", 22.684430, true);
  VerifyLight(inherited, cut7, 33943);
  Direction(inherited.stage.direction, stage, "GPU 33943 stage");
  const auto& row = inherited.probe_rotation[0];
  Direction({row[0], row[1], row[2]}, {.808388f, -.053999f, -.586168f},
            "GPU 33943 probe rotation");
  VerifyLight(track.Sample("", 16.478060, true),
              {-.37720019f, .41474724f, .82807291f}, 29132);
  VerifyLight(track.Sample("", 66.268997, true),
              {-.48044059f, .41474858f, .77276158f}, 31641);
  (void)track.Sample("", 12, false);
  VerifyLight(track.Sample("", 25.267507, true), cut7, 29529);
  ScatterGroups(track);
}

// 对照原版角色着色器 Scene 常量第 30 行。先跨舞台再回退，确保补光不依赖上次采样。
void FaceFill(const Rom& rom) {
  const auto* source = rom.Find(44);
  Require(source && source->Choose(), "ROM chart 44");
  auto chart = source->Choose();
  const auto song = source->ForChart(*chart);
  const auto timeline = ChartTimeline::Load(chart->path);
  const RenderParamTrack track(rom, song, timeline);
  using Fill = std::array<float, 2>;
  auto check = [](const Fill& actual, Fill expected, const std::string& label) {
    Require(std::abs(actual[0] - expected[0]) < 1.e-6f &&
                std::abs(actual[1] - expected[1]) < 1.e-6f,
            label + " face fill");
  };
  constexpr Fill first{.072474375f, .06f}, second{.14815195f, .18f};
  check(track.Sample("", 3.956936, true).face_fill, second, "GPU 38097");
  check(track.Sample("", 12.823663, true).face_fill, first, "GPU 38535");
  check(track.Sample("", 36.633872, true).face_fill, first, "GPU 39746");
  check(track.Sample("", 29.800670, true).face_fill, first, "GPU 39395");
  check(track.Sample("", 21.395948, true).face_fill, first, "GPU 38959");
  check(track.Sample("", 5.714657, true).face_fill, second, "GPU 38173");

  // 四个原始 FACE 文件覆盖同 offset 不同 scale、指数饱和及零值。无脚本时直接按舞台索引采样。
  Song stages;
  stages.fields = {{1, "STGPV024S07"},
                   {2, "STGPV025S12"},
                   {3, "STGPV085S01"},
                   {4, "STGPV616S01"}};
  const ChartTimeline empty;
  const RenderParamTrack table(rom, stages, empty);
  for (bool toon : {false, true}) {
    check(table.Sample("STGPV024S07", 0, toon).face_fill, first, "scale 0");
    check(table.Sample("STGPV025S12", 0, toon).face_fill, first, "scale 1");
    check(table.Sample("STGPV085S01", 0, toon).face_fill, {.1977782f, .6f},
          "offset 10");
    check(table.Sample("STGPV616S01", 0, toon).face_fill, {0, 0}, "offset 0");
  }
}

// 从实际谱面投影各自的场次序列，不通过修改分支编号复用另一条已经生成的时间轴。
void Integration(const Rom& rom) {
  FaceFill(rom);
  for (int id : {219, 268}) {
    auto source = rom.Find(id);
    Require(source && source->Choose(), "ROM chart " + std::to_string(id));
    auto chart = source->Choose();
    auto song = source->ForChart(*chart);
    auto timeline = ChartTimeline::Load(chart->path);
    if (id == 219)
      StageChanges(rom, song, timeline);
    else
      MissingLight(rom, song, timeline);
  }
}
}  // namespace

// 不传参数执行合成脚本。传入解包 ROM 根目录后额外核验原始谱面和灯光归档。
int main(int argc, char** argv) {
  try {
    ScriptOrder();
    if (argc > 1)
      Integration(Rom::Open(argv[1]));
    std::cout << "Light state checks passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
