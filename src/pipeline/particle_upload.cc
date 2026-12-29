#include "pipeline/particle_upload.h"

#include <algorithm>
#include <cmath>

#include "pipeline/mip_chain.h"
#include "scene/scene.h"

namespace anydiva {
ParticleUpload::ParticleUpload(const Particles& particles,
                               const std::atomic_bool* cancelled,
                               std::size_t budget)
    : uses_(particles.TextureSchedule()) {
  for (const auto& use : uses_) {
    if (!budget || (cancelled && cancelled->load(std::memory_order_relaxed)))
      break;
    if (mips_.contains(use.image.get()))
      continue;
    const auto bytes = material::MipBytes(*use.image);
    if (bytes > budget)
      continue;
    auto& buffer = mips_[use.image.get()];
    buffer.resize(bytes);
    material::WriteMips(*use.image, buffer);
    budget -= bytes;
  }
}

std::span<const Particles::TextureCue> ParticleUpload::Upcoming(
    double now, double lookahead) const {
  if (!std::isfinite(now) || !std::isfinite(lookahead) || lookahead <= 0)
    return {};
  const auto after = [](double t, const Particles::TextureCue& cue) {
    return t < cue.time;
  };
  const auto first = std::upper_bound(uses_.begin(), uses_.end(), now, after);
  return {first, std::upper_bound(first, uses_.end(), now + lookahead, after)};
}

std::vector<std::uint8_t>* ParticleUpload::Buffer(const SceneImage& image) {
  const auto it = mips_.find(&image);
  return it == mips_.end() || it->second.empty() ? nullptr : &it->second;
}
}  // namespace anydiva
