#include "actors/assets.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "debug/rig_debug.h"
#include "effects/effects.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "sprites/titles.h"

namespace {
using namespace anydiva;
namespace fs = std::filesystem;

void Require(bool ok, const std::string& detail) {
  if (!ok)
    throw std::runtime_error(detail);
}

std::vector<float> Sample(Actors& actors, double time) {
  actors.Sample(time);
  std::vector<float> vertices;
  for (const auto& part : actors.scene.batches) {
    if (part.transforms.empty())
      continue;
    Require(!part.indices.empty() && part.indices.size() % 3 == 0,
            "Invalid triangle stream");
    for (const auto& v : part.vertices) {
      Require(std::isfinite(v.x + v.y + v.z + v.nx + v.ny + v.nz + v.u + v.v),
              "Invalid vertex");
      vertices.insert(vertices.end(), {v.x, v.y, v.z});
    }
  }
  return vertices;
}

void CheckActor(const Rom& rom, const fs::path& home, int pv,
                const std::string& difficulty, int branch,
                const std::string& cast, size_t count) {
  auto song = rom.Find(pv);
  Require(song != nullptr, "Missing PV " + std::to_string(pv));
  auto it = std::find_if(song->charts.begin(), song->charts.end(),
                         [&](const Chart& chart) {
                           return chart.exists && chart.label == difficulty;
                         });
  Require(it != song->charts.end(), "Missing difficulty " + difficulty);
  Actors actors(rom, song->ForChart(*it), ChartTimeline::Load(it->path, branch),
                cast);
  Require(actors.size() == count, "Unexpected actor count");
  // The two performers in PV047 are both hidden during its opening.
  if (pv == 47) {
    Require(Sample(actors, 10.0).empty(), "PV047 opening visibility");
    Require(actors.scene.shadow_centers.empty(),
            "Hidden actor expanded the shadow projector");
  }
  const double t = pv == 47 ? 14.0 : 10.0;
  auto initial = Sample(actors, t);
  Require(!initial.empty(), "No visible actor at sampled time");
  rig::RigFrame frame;
  Require(actors.VisibleSlots() != 0, "No visible rig for diagnostics");
  size_t visible = 0;
  for (int i = 0; i < 6; ++i)
    if (actors.VisibleSlots() & (1u << i)) {
      ++visible;
      Require(actors.Inspect(i, frame, true) && frame.slot == i &&
                  !frame.layers.empty(),
              "Missing actor diagnostics");
      for (int n = 0; n < 201; ++n)
        Require(!frame.names[n].empty() && frame.parents[n] < n &&
                    (frame.parents[n] < 0) == (n == 0),
                "Invalid skeleton hierarchy");
      Require(frame.goals.size() == 4, "Missing arm or leg target");
      for (const auto& goal : frame.goals)
        Require(goal.tip >= 0 && goal.tip < 201 &&
                    std::isfinite(
                        Length(goal.world - rig::Pos(frame.world[goal.tip]))),
                "Invalid IK goal");
    }
  const auto centers = actors.scene.shadow_centers;
  Require(centers.size() == visible,
          "Expected a shadow focus for every visible performer");
  for (auto center : centers)
    Require(std::isfinite(center[0] + center[1] + center[2]),
            "Invalid shadow focus");
  auto next = Sample(actors, t + 1.0);
  Require(!next.empty() && initial != next, "Pose did not change");
  Require(initial == Sample(actors, t), "Seek did not restore the pose");
  Require(centers == actors.scene.shadow_centers,
          "Seek did not restore shadow focus");
  std::cout << "PV " << pv << "  actors " << count << "  parts "
            << actors.scene.batches.size() << "  images "
            << actors.scene.images.size() << "  visible vertices "
            << initial.size() / 3 << '\n';
}

void CheckTights(const Rom& rom) {
  auto song = rom.Find(832);
  Require(song && song->Choose(), "Missing PV832");
  Actors actors(rom, *song, ChartTimeline::Load(song->Choose()->path), "");
  auto sample_bend = [&](double time) -> const SceneBatch& {
    actors.Sample(time);
    for (const auto& part : actors.scene.batches) {
      if (part.material.shader != "TIGHTS" ||
          !part.name.starts_with("mikitm173_"))
        continue;
      Require(!part.transforms.empty() && !part.vertices.empty(),
              "PV832 MIK:173 tights hidden");
      Require(part.weave_bend.size() == part.vertices.size(),
              "Tights bend stream size mismatch");
      for (float bend : part.weave_bend)
        Require(bend >= 0 && bend <= 1, "Tights bend outside [0,1]");
      return part;
    }
    throw std::runtime_error("PV832 MIK:173 tights missing");
  };

  const auto& tights = sample_bend(28.0);
  const auto first = tights.weave_bend;
  const auto& material = tights.material;
  Require(material.opacity_image >= 0, "Missing MIK:173 stretch mask");
  const auto& mask = actors.scene.images.at(material.opacity_image);
  Require(mask.width > 0 && mask.height > 0 &&
              mask.rgba.size() == size_t(mask.width) * mask.height * 4,
          "Invalid MIK:173 stretch mask");
  auto alpha = [&](int x, int y) {
    auto address = [](int p, int n, bool clamp) {
      return clamp ? std::clamp(p, 0, n - 1) : (p % n + n) % n;
    };
    x = address(x, mask.width, material.opacity_clamp_u);
    y = address(y, mask.height, material.opacity_clamp_v);
    return mask.rgba[4 * (size_t(y) * mask.width + x) + 3] / 255.f;
  };
  // The right knee bends at 28 s. Check UV2 against the original mask
  // at mip zero, independently of the order of the compacted vertices.
  float peak = 0;
  size_t affected = 0;
  for (size_t i = 0; i < first.size(); ++i) {
    const auto& v = tights.vertices[i];
    Require(v.color[0] == 1.f, "Bend overwrote the MIK:173 CPU vertex colour");
    Require(std::isfinite(v.u2) && std::isfinite(v.v2),
            "Invalid MIK:173 stretch UV");
    float u = v.u2 * mask.width - .5f, w = v.v2 * mask.height - .5f;
    int x = int(std::floor(u)), y = int(std::floor(w));
    float a = std::lerp(std::lerp(alpha(x, y), alpha(x + 1, y), u - x),
                        std::lerp(alpha(x, y + 1), alpha(x + 1, y + 1), u - x),
                        w - y);
    float strength = first[i] * (1 - a);
    peak = std::max(peak, strength);
    if (strength > .05f)
      ++affected;
  }
  Require(*std::max_element(first.begin(), first.end()) > .91f,
          "Missing unmasked knee bend");
  Require(peak > .74f && peak < .81f && affected > 100,
          "Unexpected MIK:173 masked knee bend");
  Require(first != sample_bend(27.9).weave_bend, "Static tights bend stream");
  Require(first == sample_bend(28.0).weave_bend,
          "Seek did not restore tights deformation");
  std::cout << "PV 832  MIK:173 tights  affected " << affected << "  peak "
            << peak << '\n';
}

void CheckDoll(const Rom& rom, const fs::path& home) {
  auto song = rom.Find(637);
  Require(song && song->Choose(), "Missing PV637");
  auto chart = song->Choose()->path;
  auto timeline = ChartTimeline::Load(chart);
  Actors actors(rom, *song, timeline, "");
  Require(actors.size() == 6, "Props changed the cast count");

  // DOLL_01 is the only visible hierarchy from 40 to 41 s in this chart.
  auto pose = [&](double t) {
    actors.Sample(t, &timeline);
    size_t batches = 0;
    bool texture = false;
    std::vector<float> coords;
    for (const auto& part : actors.scene.batches) {
      if (part.name != "HRC" || part.transforms.empty())
        continue;
      Require(part.is_prop, "Stage prop is classified as a character");
      ++batches;
      if (part.image >= 0) {
        const auto& image = actors.scene.images.at(part.image);
        texture |= image.width == 512 && image.height == 512 &&
                   image.rgba.size() == 512 * 512 * 4;
      }
      for (auto i : part.indices) {
        const auto& v = part.vertices.at(i);
        Require(std::isfinite(v.x + v.y + v.z) && std::abs(v.x + 12) < 1 &&
                    std::abs(v.y - 1.4f) < 1 && std::abs(v.z - 1) < 1,
                "Invalid doll placement");
        coords.insert(coords.end(), {v.x, v.y, v.z});
      }
    }
    if (batches)
      Require(batches == 35 && texture && coords.size() == 16023 * 3,
              "Invalid doll geometry");
    return coords;
  };
  auto first = pose(40);
  Require(!first.empty(), "Missing doll at 40 seconds");
  auto next = pose(41);
  Require(!next.empty() && first != next, "Doll is not animated");
  Require(pose(10).empty(), "Stale prop after seeking outside the field");
  Require(pose(40) == first, "Doll pose did not rewind");
  std::cout << "PV 637  doll geometry, animation and rewind verified\n";
}

void CheckHeldItems(const Rom& rom, const fs::path& home) {
  auto song = rom.Find(45);
  Require(song && song->Choose(), "Missing PV045");
  Actors actors(rom, *song, ChartTimeline::Load(song->Choose()->path), "");
  Require(actors.size() == 1, "Held items changed the cast count");
  // Apply independent CHARA_ALPHA and ITEM_ALPHA test cues to live geometry.
  constexpr std::uint32_t words[]{0x16030121, 1,   0, 96,  0, 250, 0,
                                  0,          101, 0, 500, 0, 0,   0};
  auto bytes =
      std::span(reinterpret_cast<const std::uint8_t*>(words), sizeof(words));
  auto timeline = ChartTimeline::Project(DscScript::Decode(bytes));
  actors.Sample(10, &timeline);
  auto centers = actors.scene.shadow_centers;
  Require(centers.size() == 1,
          "Fading actor dropped out of shadow projector bounds");
  size_t wrists = 0, items = 0;
  for (const auto& part : actors.scene.batches) {
    if (part.transforms.empty())
      continue;
    auto alpha = part.vertices.at(0).color[3];
    Require(part.is_prop == (part.name == "HNDITM" || part.name == "ITMPV"),
            "Incorrect character prop flag");
    Require(part.cast_shadow == part.is_prop,
            "Actor and prop shadow alpha thresholds are not independent");
    if (part.name == "HNDITM") {
      Require(alpha == 1.f, "Wrist prop inherited actor alpha");
      ++wrists;
    } else if (part.name == "ITMPV") {
      Require(alpha == .5f && part.transparent, "Instrument alpha mismatch");
      ++items;
    } else
      Require(alpha == .25f && part.transparent, "Actor alpha mismatch");
  }
  Require(wrists == 1 && items == 3, "Missing wrist prop or instrument");
  auto shadow = [&](int enabled, int actor_alpha, int item_alpha) {
    const std::uint32_t cues[]{0x16030121,
                               1,
                               0,
                               90,
                               0,
                               std::uint32_t(enabled),
                               96,
                               0,
                               std::uint32_t(actor_alpha),
                               0,
                               0,
                               101,
                               0,
                               std::uint32_t(item_alpha),
                               0,
                               0,
                               0};
    auto raw =
        std::span(reinterpret_cast<const std::uint8_t*>(cues), sizeof(cues));
    auto track = ChartTimeline::Project(DscScript::Decode(raw));
    actors.Sample(10, &track);
    if (actor_alpha > 0)
      Require(centers == actors.scene.shadow_centers,
              "DSC shadow switch moved the projector");
    else
      Require(actors.scene.shadow_centers.empty(),
              "Zero-opacity actor kept a shadow focus");
    for (const auto& part : actors.scene.batches) {
      int alpha = part.name == "HNDITM" ? 1000
                  : part.is_prop        ? item_alpha
                                        : actor_alpha;
      Require(part.cast_shadow ==
                  (enabled && !part.transforms.empty() && alpha >= 500),
              "DSC shadow switch or alpha mismatch for " + part.name);
    }
  };
  shadow(0, 1000, 1000);
  shadow(1, 500, 499);
  shadow(1, 0, 1000);
  shadow(1, 1000, 1000);
  std::cout
      << "PV 045  wrist, instrument and actor opacity and shadows verified\n";
}

void CheckTitles(const Rom& rom, const fs::path& home, int pv, int expected) {
  auto song = rom.Find(pv);
  Require(song && song->Choose(), "Missing chart for title test");
  Titles titles(home, rom.root, pv, 1, song->Choose()->path);
  Require(titles.Active() == (expected != 0), "Unexpected title presence");
  Require(titles.Sample(-30) == 0 && titles.Sample(1) == expected,
          "Incorrect title pass flags");
  if (!expected)
    return;
  const auto& rgba = titles.front.rgba;
  Require(rgba.size() == 1280 * 720 * 4 && titles.front.width == 1280 &&
              titles.front.height == 720,
          "Invalid AET foreground dimensions");
  if (expected & 1) {
    Require(titles.back.rgba.size() == rgba.size(),
            "Invalid AET backdrop dimensions");
    bool straight = false;
    for (size_t i = 0; i < rgba.size(); i += 4) {
      if (rgba[i + 3] &&
          std::max({rgba[i], rgba[i + 1], rgba[i + 2]}) > rgba[i + 3]) {
        straight = true;
        break;
      }
    }
    Require(straight, "AET foreground is still premultiplied");
  }
  auto first = rgba;
  auto stats = titles.Verify();
  Require(stats.layers > 0 && stats.sprites > 0 && !stats.missing_layers &&
              !stats.missing_sources && !stats.failed_tiles && first == rgba,
          "Title audit failed or changed the frame");
  Require(titles.Sample(1) == expected && first == rgba,
          "Paused title changed");
  titles.Sample(10);
  Require(first != rgba, "AET frame did not change");
  Require(titles.Sample(1) == expected && first == rgba, "AET seek failed");
  Require(titles.Sample(3600) == 0 && titles.front.rgba.empty() &&
              titles.back.rgba.empty(),
          "Stale layers after the title ended");
  std::cout << "PV " << pv << "  title flags " << expected << '\n';
}
}  // namespace

// Native asset integration check for the supplied Steam_DLC edition, no bgfx or
// audio device. Arguments are the bin directory and an extracted ROM root.
int main(int argc, char** argv) try {
  Require(argc == 3, "Usage: assets_test <bin directory> <rom>");
  auto home = fs::absolute(argv[1]);
  auto rom = Rom::Open(argv[2]);
  auto outfits = LoadWardrobe(home, rom.root);
  Require(!outfits.empty() && std::any_of(outfits.begin(), outfits.end(),
                                          [](const auto& item) {
                                            return item.first == "MIK:001" &&
                                                   !item.second.empty();
                                          }),
          "Wardrobe unavailable");

  Covers covers(rom);
  Require(covers.Get(-1, true)->rgba.empty(), "Missing cover returned pixels");
  for (const auto& song : rom.songs) {
    auto image = covers.Get(song.id, true);
    Require(image && image->width > 0 && image->height > 0 &&
                image->rgba.size() == size_t(image->width) * image->height * 4,
            "Bad cover for PV " + std::to_string(song.id));
  }
  std::cout << "Wardrobe " << outfits.size() << "  covers " << rom.songs.size()
            << '\n';
  CheckActor(rom, home, 600, "EXTREME", 1, "", 1);
  CheckActor(rom, home, 413, "HARD", 2, "MIK:001,LUK:001", 2);
  CheckActor(rom, home, 832, "EXTREME", 1, "RIN:001", 1);
  CheckTights(rom);
  CheckActor(rom, home, 47, "EXTREME", 1, "", 2);
  auto fx_song = rom.Find(734);
  Require(fx_song != nullptr, "Missing PV734");
  auto effects = ShowEffects::Load(rom, *fx_song);
  Require(effects.particle_banks == 10 && effects.sound_banks == 1 &&
              effects.members == 32 && effects.sounds == 1 &&
              effects.play == 154 && effects.stop == 154 &&
              !effects.unresolved_play && !effects.unresolved_stop &&
              !effects.missing,
          "Particle or sound bank mismatch");
  CheckDoll(rom, home);
  CheckHeldItems(rom, home);
  CheckTitles(rom, home, 700, 3);
  CheckTitles(rom, home, 701, 3);
  CheckTitles(rom, home, 600, 2);
  CheckTitles(rom, home, 203, 0);
  return 0;
} catch (const std::exception& ex) {
  std::cerr << ex.what() << '\n';
  return 1;
}
