#ifndef ANYDIVA_SRC_SCENE_IBL_H_
#define ANYDIVA_SRC_SCENE_IBL_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace anydiva {

struct IblCube {
  std::uint16_t size{};
  // BGFX RGBA16F, one layer. Each +X,-X,+Y,-Y,+Z,-Z face contains its
  // complete mip chain down to 1x1. Authored LOD limits are 1 and 2.
  std::vector<std::uint8_t> rgba16f;
};

struct IblProbe {
  using RGB = std::array<float, 3>;
  using RGBA = std::array<float, 4>;
  std::filesystem::path file;
  std::array<IblCube, 5> cubes;  // diffuse, followed by four specular maps
  std::array<RGBA, 12>
      irradiance{};  // RGB matrices for v^T M v, v=(stage normal,1)
  std::array<RGB, 3> colors{}, directions{};  // character, stage, back

  static std::shared_ptr<const IblProbe> Read(const std::filesystem::path&);
  static std::shared_ptr<const IblProbe> Neutral();
  // Dot each row with a world-space character normal or reflection.
  std::array<RGBA, 3> Rotation(RGB current) const;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_IBL_H_
