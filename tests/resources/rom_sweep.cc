// Explicit long-running validation of original ROM assets, without a window.
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>

#include "actors/assets.h"
#include "resources/dsc.h"
#include "resources/rom.h"
using namespace anydiva;
namespace fs = std::filesystem;
int main(int argc, char** argv) try {
  if (argc < 3)
    throw std::invalid_argument(
        "Usage: rom_sweep ROM stages|cast|outfits [shard] [shards]");
  auto rom = Rom::Open(argv[1]);
  std::string mode = argv[2];
  int index = argc > 3 ? std::stoi(argv[3]) : 0,
      total = argc > 4 ? std::stoi(argv[4]) : 1;
  if (index < 0 || index >= total)
    throw std::invalid_argument("Invalid shard");
  size_t seen = 0, success = 0, errors = 0, batches = 0, images = 0, roles = 0,
         props = 0, chains = 0, sheets = 0;
  auto run = [&](std::string label, auto work) {
    if (int(seen++ % total) != index)
      return;
    try {
      work();
      ++success;
      if (success % 50 == 0)
        std::cout << "Checked " << success << std::endl;
    } catch (const std::exception& e) {
      std::cerr << label << " failed: " << e.what() << std::endl;
      ++errors;
    }
  };
  auto check = [&](const StageScene& scene) {
    batches += scene.batches.size();
    images += scene.images.size();
    for (auto& warning : scene.warnings)
      std::cerr << warning << '\n';
    for (auto& b : scene.batches) {
      if (b.indices.empty() || b.indices.size() % 3 ||
          b.image >= int(scene.images.size()))
        throw std::runtime_error("Invalid geometry");
      for (auto i : b.indices)
        if (i >= b.vertices.size())
          throw std::runtime_error("Index out of range");
      for (auto& v : b.vertices)
        if (!std::isfinite(v.x + v.y + v.z + v.nx + v.ny + v.nz + v.u + v.v))
          throw std::runtime_error("Non-finite vertex");
    }
  };
  if (mode == "stages") {
    std::set<fs::path> paths;
    for (auto& file : fs::directory_iterator(rom.root / "objset")) {
      auto name = file.path().filename().string();
      if (name.starts_with("stg") && name.ends_with(".farc"))
        paths.insert(file.path());
    }
    for (auto& path : paths)
      run(path.filename().string(), [&] { check(StageScene::Load(path)); });
  } else {
    auto verify = [&](const Song& song, const std::string& cast) {
      auto tl = ChartTimeline::Load(song.Choose()->path);
      Actors a(rom, song.ForChart(*song.Choose()), tl, cast);
      a.Sample(10, &tl);
      if (a.scene.batches.empty())
        throw std::runtime_error("No actor parts");
      check(a.scene);
      roles += a.size();
      props += a.Props();
      chains += a.Chains();
      sheets += a.Sheets();
    };
    if (mode == "cast") {
      for (auto& s : rom.songs)
        if (!s.MusicOnly() && s.Choose())
          run("PV " + std::to_string(s.id), [&] { verify(s, ""); });
    } else if (mode == "outfits") {
      for (auto& [key, label] : LoadWardrobe({}, rom.root))
        run(key, [&] { verify(*rom.Find(832), key); });
    } else
      throw std::invalid_argument("Invalid mode");
  }
  std::cout << mode << " checked " << success << " errors " << errors
            << " batches " << batches << " images " << images << " actors "
            << roles << " props " << props << " chains " << chains << " cloth "
            << sheets << std::endl;
  return errors || !success ? 1 : 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
