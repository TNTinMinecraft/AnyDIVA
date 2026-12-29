#ifndef ANYDIVA_SRC_SCENE_LIGHTS_H_
#define ANYDIVA_SRC_SCENE_LIGHTS_H_

#include <array>
#include <map>
#include <string>
#include <string_view>

namespace anydiva {

struct Rom;
struct Song;

struct ActorLight {
  std::array<float, 3> direction{.249576f, .648898f, .718779f};
  std::array<float, 3> diffuse{1, 1, 1};
  std::array<float, 3> ambient{};
  bool loaded = false;
  std::array<float, 3> specular{}, tone_curve{};
  bool animated = false;
};

class StageLights {
 public:
  StageLights(const Rom& rom, const Song& song);
  ActorLight Sample(std::string_view stage_name, bool toon) const;

 private:
  std::map<std::string, std::array<ActorLight, 2>> cache_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_LIGHTS_H_
