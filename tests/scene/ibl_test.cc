#include "scene/ibl.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/render_params.h"

namespace {
using namespace anydiva;
using RGB = IblProbe::RGB;

void Require(bool value, const char* message) {
  if (!value)
    throw std::runtime_error(message);
}

bool Near(float x, float y) {
  return std::abs(x - y) < .00008f;
}

bool Near(RGB a, RGB b) {
  return Near(a[0], b[0]) && Near(a[1], b[1]) && Near(a[2], b[2]);
}

void Shape(const IblProbe& p) {
  for (auto& cube : p.cubes) {
    std::size_t bytes = 0;
    for (int n = cube.size; n; n /= 2)
      bytes += n * n * 8 * 6;
    Require(bytes && cube.rgba16f.size() == bytes,
            "invalid RGBA16F cube chain");
  }
}

void Rotation(const IblProbe& p, RGB input) {
  auto rows = p.Rotation(input);
  RGB output{};
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      float dot = 0;
      for (int k = 0; k < 3; ++k)
        dot += rows[i][k] * rows[j][k];
      Require(Near(dot, float(i == j)), "probe rotation must preserve lengths");
      output[i] += rows[i][j] * input[j];
    }
  }
  Require(Near(output, p.directions[0]), "world to probe direction");
}

void UnitTests() {
  auto fallback = IblProbe::Neutral();
  Require(fallback && fallback->file.empty() && fallback == IblProbe::Neutral(),
          "missing neutral probe");
  Shape(*fallback);
  Require(!IblProbe::Read("__missing_probe__.ibl"), "invalid path");
  IblProbe p;
  p.directions[0] = {0, 1, 0};
  for (RGB input :
       {RGB{0, 1, 0}, RGB{0, -1, 0}, RGB{1, 0, 0}, RGB{0, .6f, .8f}})
    Rotation(p, input);
  p.directions[0] = {0, 0, -1};
  Rotation(p, {0, 0, 1});
}

void Integration(const Rom& rom) {
  int count = 0;
  for (auto dir : {"ibl", "ibl_npr"}) {
    auto root = rom.Local(dir);
    if (!std::filesystem::is_directory(root))
      continue;
    for (auto& file : std::filesystem::directory_iterator(root)) {
      if (file.path().extension() != ".ibl")
        continue;
      auto p = IblProbe::Read(file.path());
      if (!p)
        throw std::runtime_error("invalid probe " +
                                 file.path().filename().string());
      Shape(*p);
      if (p->directions[0] != RGB{})
        Rotation(*p, {0, .6f, .8f});
      ++count;
    }
  }
  std::cout << count << " VF5_IBL probes validated\n";
  auto spring = IblProbe::Read(rom.Local("ibl/pv637s01.ibl"));
  Require(spring && Near(spring->irradiance[3][3], .876067f) &&
              Near(spring->colors[2], {.805882f, .655344f, .700961f}),
          "PV637 coefficients");
  auto red = [&](int map, std::size_t pixel) {
    auto& bytes = spring->cubes.at(map).rgba16f;
    return int(bytes.at(pixel * 8)) | (int(bytes.at(pixel * 8 + 1)) << 8);
  };
  // Authored +X and -Y diffuse levels, then edge and interior specular
  // taps. The second specular mip depends on the unrounded first level.
  Require(red(0, 0) == 15694 && red(0, 3 * 1365 + 1024) == 14888,
          "authored diffuse mip order");
  Require(red(1, 0) == 10669 && red(1, 4096) == 10914 &&
              red(1, 4096 + 264) == 16520 && red(1, 4096 + 1024 + 136) == 13403,
          "filtered specular mips");

  // 对照原版 PV413 p03/p05 的 t10 和 t11 正 X 面一级 mip。边缘的
  // 核权重和小于 1，以下半精度值能分辨逐通道除法和先求倒数的差异。
  auto component = [](const IblProbe& probe, int map, int x, int y, int c) {
    const auto& cube = probe.cubes.at(map);
    const int size = cube.size;
    const int offset = (size * size + y * (size / 2) + x) * 8 + c * 2;
    return int(cube.rgba16f.at(offset)) |
           (int(cube.rgba16f.at(offset + 1)) << 8);
  };
  auto plaza = IblProbe::Read(rom.Local("ibl/d2ns068.ibl"));
  auto backdrop = IblProbe::Read(rom.Local("ibl/aetback.ibl"));
  Require(plaza && component(*plaza, 1, 5, 0, 0) == 13193 &&
              component(*plaza, 1, 5, 0, 3) == 15360 &&
              component(*plaza, 1, 31, 1, 0) == 14227 &&
              component(*plaza, 1, 31, 16, 2) == 9901 &&
              component(*plaza, 1, 9, 31, 1) == 10330 &&
              component(*plaza, 2, 15, 8, 2) == 14339,
          "D2NS068 specular mip edges");
  Require(backdrop && component(*backdrop, 1, 9, 31, 1) == 13537 &&
              component(*backdrop, 2, 5, 0, 0) == 12848,
          "AETBACK specular mip edges");

  auto check = [&](int id, auto validate) {
    auto song = rom.Find(id);
    Require(song && song->Choose(), "missing chart");
    auto chart = song->Choose();
    auto selected = song->ForChart(*chart);
    auto timeline = ChartTimeline::Load(chart->path, 1);
    RenderParamTrack track(rom, selected, timeline);
    validate(track);
  };
  check(625, [](const RenderParamTrack& track) {
    auto a = track.Sample("", 13.9), b = track.Sample("", 20.5),
         toon = track.Sample("", 13.9, true);
    Require(a.probe && a.probe == b.probe && a.stage_probe, "probe cache");
    Require(
        Near(a.character.direction, {.8479983f, 0, -.52999896f}) &&
            Near(a.stage.direction, {-.018873805f, .33029157f, -.94369024f}) &&
            Near(a.character.ambient, {0, .03f, .4f}) &&
            Near(a.character.diffuse, {1.8f, 1.8f, 1.5f}) &&
            Near(a.char_color1[3], .6f) &&
            Near(a.probe_rotation[2][0], -.5270426f),
        "PV625 initial A3DA shot");
    Require(
        Near(b.character.direction, {.82956135f, .20739034f, -.51847583f}) &&
            Near(b.probe_rotation[1][0], -.15212904f),
        "PV625 A3DA cut");
    Require(!a.additional_light && toon.additional_light &&
                Near(toon.npr[0][1], 1.5f) && Near(toon.npr[6][2], 1.71f) &&
                Near(toon.character.diffuse, {.98f, 1.05f, 1}) &&
                Near(toon.character.ambient, {}),
            "PV625 toon ADP override");
    Require(a.probe_rotation == track.Sample("", 13.9).probe_rotation &&
                toon.npr == track.Sample("", 13.9, true).npr,
            "rewind");
  });
  check(832, [](const RenderParamTrack& track) {
    auto a = track.Sample("", 9.7, true), b = track.Sample("", 14.8, true);
    Require(a.probe && a.probe == b.probe && !a.stage_probe &&
                a.probe->file.filename() == "tst.ibl",
            "PV832 TST fallback");
    Require(
        Near(a.character.direction, {-.16405295f, .34861255f, .92279786f}) &&
            Near(b.character.direction, {0, .49613893f, .8682431f}) &&
            Near(a.probe_rotation[0][2], -.44254172f) &&
            Near(b.probe_rotation[2][1], -.07732433f),
        "PV832 directional cut overrides");
  });
  check(268, [](const RenderParamTrack& track) {
    auto linear = track.Sample("", 9.7);
    Require(linear.probe && linear.probe->file.filename() == "pv243s01.ibl" &&
                !linear.stage_probe,
            "shared linear profile");
  });
}
}  // namespace

int main(int argc, char** argv) try {
  UnitTests();
  if (argc > 1)
    Integration(anydiva::Rom::Open(argv[1]));
  std::cout << "IBL tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "IBL tests failed: " << error.what() << '\n';
  return 1;
}
