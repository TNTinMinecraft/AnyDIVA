#include "scene/lights.h"

#include <cmath>
#include <locale>
#include <sstream>
#include <stdexcept>

#include "resources/asset_io.h"
#include "resources/rom.h"

namespace anydiva {
namespace {

std::string Stem(std::string_view name) {
  if (name.size() <= 3 || name.size() > 128)
    return {};
  std::string key(name);
  for (char& c : key) {
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
    if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_')
      return {};
  }
  return key.starts_with("stg") ? key.substr(3) : std::string{};
}

ActorLight ReadLight(const Rom& rom, const std::string& file) {
  AssetInput in;
  try {
    auto path = rom.Local(file);
    std::error_code ec;
    if (!AssetIsFile(path, ec) || AssetSize(path, ec) > (1u << 20))
      return {};
    in.open(path);
  } catch (const std::runtime_error&) {
    return {};
  }

  ActorLight light;
  bool group = false, actor = false, direct = false, positioned = false;
  std::string line;
  while (std::getline(in, line)) {
    if (line.starts_with("\xef\xbb\xbf"))
      line.erase(0, 3);
    std::istringstream row(line);
    row.imbue(std::locale::classic());
    std::string key, value;
    if (!(row >> key))
      continue;
    if (key == "group_start") {
      group = (row >> value) && value == "0";
      actor = false;
    } else if (!group)
      continue;
    else if (key == "group_end")
      break;
    else if (key == "id_start") {
      if (actor)
        return {};
      actor = (row >> value) && value == "0";
    } else if (!actor)
      continue;
    else if (key == "type")
      direct = (row >> value) && value == "1";
    else if (key == "id_end") {
      if (!(row >> value) || value != "0" || !direct || !positioned)
        return {};
      auto& d = light.direction;
      double len = std::hypot(double(d[0]), double(d[1]), double(d[2]));
      if (len < 1.e-6)
        return {};
      for (float& v : d)
        v = float(v / len);
      light.loaded = true;
      return light;
    } else if (key == "position" || key == "ambient" || key == "diffuse" ||
               key == "specular") {
      auto& dst = key == "position"  ? light.direction
                  : key == "ambient" ? light.ambient
                  : key == "diffuse" ? light.diffuse
                                     : light.specular;
      for (float& v : dst)
        if (!(row >> v) || !std::isfinite(v))
          return {};
      if (key == "position")
        positioned = true;
    }
  }
  return {};
}

}  // namespace

StageLights::StageLights(const Rom& rom, const Song& song) {
  for (const auto& [field, stage] : song.fields) {
    auto key = Stem(stage);
    if (key.empty() || cache_.contains(key))
      continue;
    auto& pair = cache_[key];
    pair[0] = ReadLight(rom, "light_param/light_" + key + ".txt");
    pair[1] = ReadLight(rom, "light_param_npr/light_" + key + ".txt");
    if (!pair[1].loaded)
      pair[1] = pair[0];
  }
}

ActorLight StageLights::Sample(std::string_view stage, bool toon) const {
  auto it = cache_.find(Stem(stage));
  return it == cache_.end() ? ActorLight{} : it->second[toon];
}

}  // namespace anydiva
