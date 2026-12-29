#include "pipeline/captions.h"

#include <algorithm>
#include <iostream>

namespace anydiva {

Captions::Captions(const Rom& rom, const Song& song)
    : atlas_(LyricAtlas::Load(rom, song)) {
}

bool Captions::Title() {
  return Draw(atlas_.title, 0);
}

bool Captions::Line(int key, bool gameplay, float bottom_inset) {
  return Draw(atlas_.Line(key, gameplay), bottom_inset);
}

bool Captions::Draw(std::span<const LyricQuad> quads, float bottom_inset) {
  if (quads.empty())
    return false;
  if (!texture_) {
    if (atlas_.alpha.empty())
      return false;
    try {
      texture_.UpdatePlane(atlas_.width, atlas_.height, atlas_.alpha.data());
    } catch (const std::exception& ex) {
      // 分配失败仅影响文字样式。释放候选像素，后续帧直接使用原有后备字体。
      std::cerr << "ROM font upload: " << ex.what() << '\n';
    }
    std::vector<std::uint8_t>().swap(atlas_.alpha);
    if (!texture_)
      return false;
  }
  const auto screen = ImGui::GetIO().DisplaySize;
  const float scale = std::min(screen.x / 1920.f, screen.y / 1080.f);
  if (!(scale > 0))
    return false;
  const float x = (screen.x - 1920.f * scale) * .5f;
  float y = (screen.y - 1080.f * scale) * .5f;
  // 原版固定的字幕基线只在用户展开本机播放栏时上移，折叠后恢复原始设计位置。
  if (bottom_inset > 0)
    y = std::min(
        y, screen.y - bottom_inset - (quads.back().y + quads.back().h) * scale);

  auto* list = ImGui::GetBackgroundDrawList();
  const ImTextureID id = texture_.GlyphId();
  list->PushTextureID(id);
  for (const auto& q : quads) {
    const ImVec2 start{x + q.x * scale, y + q.y * scale};
    const ImVec2 end{x + (q.x + q.w) * scale, y + (q.y + q.h) * scale};
    list->AddImage(id, start, end, {q.u0, q.v0}, {q.u1, q.v1});
  }
  list->PopTextureID();
  return true;
}

}  // namespace anydiva
