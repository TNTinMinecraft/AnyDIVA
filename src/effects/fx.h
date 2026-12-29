#ifndef ANYDIVA_SRC_EFFECTS_FX_H_
#define ANYDIVA_SRC_EFFECTS_FX_H_

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "animation/rig_math.h"
#include "scene/scene.h"

namespace anydiva {
struct FxCamera {
  rig::Vec eye{}, right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, -1};
  float fov = .67f;
  const StageScene* stage{};
  const StageScene* actors{};
  bool show_actors = true;
  float emission_scale =
      1.f;  ///< GLITTER 自发光相对 1 的增量倍率。FT 使用 1，MM 读取 NPR 参数。
};

using FxColor = std::array<float, 4>;
enum class FxBlend { kAlpha, kAdd, kMultiply, kSubtract, kScreen, kOpaque };

struct FxVertex {
  rig::Vec pos;
  float u{}, v{};
  FxColor color{1, 1, 1, 1};
  float u2{}, v2{};
};

struct FxBatch {
  std::shared_ptr<const SceneImage> image, second;
  FxBlend blend = FxBlend::kAlpha;
  bool depth_test = true, depth_write = false,
       screen = false;  // screen uses 1280 x 720 top-left pixels
  bool leaf =
      false;  // leaf_particle packs the world normal into the unused second UV
  float cutoff = 0;
  int combine =
      0;  // secondary map: 0 alpha mix, 1 multiply, 2 add, 3 modulate by alpha
  int fog = 0;  // 1 depth, 2 height
  std::vector<FxVertex> vertices;
  std::vector<uint32_t>
      indices;  // if empty: groups of four vertices in TL TR BL BR order

  void Quad(rig::Vec center, rig::Vec half_right, rig::Vec half_up, FxColor c,
            float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1) {
    vertices.insert(vertices.end(),
                    {{center - half_right + half_up, u0, v0, c, u0, v0},
                     {center + half_right + half_up, u1, v0, c, u1, v0},
                     {center - half_right - half_up, u0, v1, c, u0, v1},
                     {center + half_right - half_up, u1, v1, c, u1, v1}});
  }
};

struct FxFrame {
  std::vector<FxBatch> batches;
  std::string label;
  int active{}, emitted{}, skipped{};

  void Clear() {
    batches.clear();
    label.clear();
    active = emitted = skipped = 0;
  }
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_EFFECTS_FX_H_
