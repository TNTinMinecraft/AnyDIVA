#include "scene/lights.h"

#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include "resources/rom.h"

using namespace anydiva;
namespace fs = std::filesystem;

static void Require(bool ok, const char* why) {
  if (!ok)
    throw std::runtime_error(why);
}

static void Check(const ActorLight& light, std::array<float, 3> expected) {
  auto len = std::hypot(expected[0], expected[1], expected[2]);
  Require(light.loaded, "Missing actor light");
  for (int i = 0; i < 3; ++i)
    Require(std::abs(light.direction[i] - expected[i] / len) < 1.e-5f,
            "Incorrect direction");
}

static void Fixture() {
  Rom rom;
  auto id = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  rom.root = fs::temp_directory_path() / ("AnyDIVA-lights-" + id);
  Require(fs::create_directory(rom.root), "Fixture directory");
  auto normal = rom.root / "light_param", toon = rom.root / "light_param_npr";
  fs::create_directory(normal);
  fs::create_directory(toon);
  const std::string header = "group_start 0\nid_start 0\ntype 1\n";
  const std::string end = "\nid_end 0\ngroup_end 0\n";
  std::ofstream(normal / "light_demo.txt")
      << "group_start 1\nid_start 0\ntype 1\nposition 1 2 3" << end << header
      << "ambient 0.1 0.2 0.3 1\ndiffuse 1 0.6 0.8 1\nposition 0 3 -4 0" << end;
  std::ofstream(toon / "light_demo.txt") << header << "position 1 0 0" << end;
  std::ofstream(normal / "light_bad.txt") << header << "position 0 0 0" << end;
  std::ofstream(normal / "light_off.txt")
      << "group_start 0\nid_start 0\ntype 0\nposition 1 2 3" << end;
  Song song;
  song.fields = {
      {1, "STGDEMO"}, {2, "stgbad"}, {3, "STGOFF"}, {4, "STGMISSING"}};
  StageLights lights(rom, song);
  for (auto name : {"demo", "bad", "off"})
    fs::remove(normal / ("light_" + std::string(name) + ".txt"));
  fs::remove(toon / "light_demo.txt");
  fs::remove(toon);
  fs::remove(normal);
  fs::remove(rom.root);
  auto base = lights.Sample("stgDemo", false);
  Check(base, {0, 3, -4});
  Require(base.ambient[1] == .2f && base.diffuse[2] == .8f,
          "Incorrect light color");
  Check(lights.Sample("STGDEMO", true), {1, 0, 0});
  for (auto name : {"STGBAD", "STGOFF", "STGMISSING", "STG../DEMO"}) {
    auto light = lights.Sample(name, false);
    Require(!light.loaded && light.ambient[0] == 0 && light.diffuse[1] == 1,
            "Invalid fallback");
  }
}

int main(int argc, char** argv) try {
  Fixture();
  if (argc > 1) {
    auto rom = Rom::Open(argv[1]);
    auto a = rom.Find(832), b = rom.Find(637);
    Require(a && b, "PV832 or PV637 missing");
    StageLights gold(rom, *a), spring(rom, *b);
    auto light = gold.Sample("STGPV832S01", false);
    Check(light, {0, -9.6f, 6.7f});
    Require(light.diffuse[2] == .6f && light.ambient[1] == .28f,
            "PV832 light color");
    Check(spring.Sample("STGPV637S01", false), {15, 3, 16});
    Check(spring.Sample("STGPV637S01", true), {15, 3, 16});
  }
  return 0;
} catch (const std::exception& e) {
  std::cerr << "lights_test " << e.what() << '\n';
  return 1;
}
