#ifndef ANYDIVA_SRC_MENU_CATALOG_COVERS_H_
#define ANYDIVA_SRC_MENU_CATALOG_COVERS_H_

#include <optional>
#include <span>
#include <unordered_map>

#include "actors/assets.h"
#include "pipeline/texture.h"

namespace anydiva {
// 每次挂载独立持有封面。由渲染线程在卸载 ROM 或关闭 bgfx 前销毁。
class CatalogCovers {
  Covers source_;
  std::unordered_map<int, Texture> textures_;

 public:
  explicit CatalogCovers(const Rom& rom) : source_(rom) {}

  // 每帧按优先级传入曲目编号，默认遇到尚未完成的解码就返回。
  void Load(std::span<const int> wanted, bool wait = false);

  // 未就绪返回 nullopt，已确认无封面返回 0。纹理句柄由缓存持有。
  std::optional<ImTextureID> Get(int id) const;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_CATALOG_COVERS_H_
