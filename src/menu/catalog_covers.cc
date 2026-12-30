#include "menu/catalog_covers.h"

#include <algorithm>

namespace anydiva {
void CatalogCovers::Load(std::span<const int> wanted, bool wait) {
  // 短距离滚动时复用刚离开视口的纹理，超过容量再清理不可见项。
  if (textures_.size() > std::max<std::size_t>(24, wanted.size())) {
    std::erase_if(textures_, [&](const auto& item) {
      return std::ranges::find(wanted, item.first) == wanted.end();
    });
  }
  for (int id : wanted) {
    if (textures_.contains(id))
      continue;
    auto image = source_.Get(id, wait);
    if (!image)
      break;
    auto& texture = textures_[id];
    if (!image->rgba.empty())
      texture.UploadMaterial(*image);
  }
}

std::optional<ImTextureID> CatalogCovers::Get(int id) const {
  auto it = textures_.find(id);
  if (it == textures_.end())
    return std::nullopt;
  return it->second ? it->second.Id() : ImTextureID{};
}
}  // namespace anydiva
