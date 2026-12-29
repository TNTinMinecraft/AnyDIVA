#ifndef ANYDIVA_SRC_PIPELINE_SKIN_DIFFUSION_H_
#define ANYDIVA_SRC_PIPELINE_SKIN_DIFFUSION_H_

#include <array>
#include <cmath>

namespace anydiva {

// Each profile is normalized on the positive half-axis before its outer
// product is added to the quadrant. The shader accounts for the mirrored
// samples and the actual coverage of each channel at the destination.
inline std::array<std::array<float, 4>, 36> SkinWeights(float skin_scale) {
  constexpr double widths[3][3] = {{1., 2., 5.}, {.2, .4, 1.2}, {.3, .7, 2.}};
  constexpr double mix[3] = {.4, .3, .3};
  std::array<std::array<float, 4>, 36> weights{};
  if (!(skin_scale > 0.f) || !std::isfinite(skin_scale)) {
    weights[0] = {1.f, 1.f, 1.f, 0.f};
    return weights;
  }
  for (int c = 0; c < 3; ++c) {
    double quadrant[36]{};
    for (int p = 0; p < 3; ++p) {
      const double inv = 1. / (widths[c][p] * skin_scale);
      double taps[6], sum = 0.;
      for (int x = 0; x < 6; ++x) {
        const double q = x * inv;
        taps[x] = std::exp(-.5 * q * q);
        sum += taps[x];
      }
      const double gain = mix[p] / (sum * sum);
      for (int y = 0; y < 6; ++y)
        for (int x = 0; x < 6; ++x)
          quadrant[y * 6 + x] += gain * taps[x] * taps[y];
    }
    for (int i = 0; i < 36; ++i)
      weights[i][c] = float(quadrant[i]);
  }
  return weights;
}
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_SKIN_DIFFUSION_H_
