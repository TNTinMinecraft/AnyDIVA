#ifndef ANYDIVA_SRC_MENU_ROM_MENU_ART_H_
#define ANYDIVA_SRC_MENU_ROM_MENU_ART_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>

#include "gameplay/progression.h"
#include "menu/menu_font.h"
#include "pipeline/render.h"
#include "sprites/sprites_canvas.h"

namespace anydiva::rom_menu_internal {

// 原始布局以 1920 × 1080 排版，AET 目标和 CPU 后备画布均为 1280 × 720。
inline constexpr float kCanvasScale = 2.f / 3;
inline constexpr ImU32 kLabelInk = IM_COL32(25, 33, 58, 255);

std::string LayerSuffix(int index);

// AET 的起止标记均为闭区间，图层本身的 end 仍是开区间。
struct ClipRange {
  float first{};
  float last{};

  float FrameCount() const { return last - first + 1; }

  float FrameAt(float elapsed) const {
    return std::clamp(first + elapsed, first, last);
  }
};

// 位置为设计画布上的中心坐标。宽高未乘缩放，便于复用锚点挂接其他图块。
struct LayoutAnchor {
  float x{}, y{}, w{}, h{}, sx = 1, sy = 1, alpha = 1;

  sprites::Affine Transform() const { return {sx, 0, 0, sy, x, y}; }

  LayoutAnchor Apply(LayoutAnchor child) const;
  bool Hit(float mouse_x, float mouse_y, float width = 0,
           float height = 0) const;
};

// 字形几何供 ImGui 测宽与提交，GPU 纹理由菜单画布持有到下一次语言切换。
struct MenuFontPage {
  MenuFont face;
  Texture texture;
  // 页眉、页脚由 AET 覆盖。只在边界外借用黑色图集，画布和当前页寿命相同。
  SceneImage ink;
  sprites::Canvas* layers = nullptr;
};

// 维护一个菜单的解码缓存和绘制命令。命令只借用图块，下一次 BeginFrame 会使借用失效。
// 画布内部引用 output_，其地址必须稳定。
class MenuCanvas {
 public:
  MenuCanvas() = default;
  MenuCanvas(const MenuCanvas&) = delete;
  MenuCanvas& operator=(const MenuCanvas&) = delete;

  void BeginFrame();
  /// 加载时将菜单提交到演出和 HUD 之后的独立视图。
  void Submit(Renderer& renderer, bool force_cpu, bool loading = false);

  /// 图集随菜单语言切换而失效。只在已初始化 bgfx 的主线程调用，失败返回空指针。
  const MenuFontPage* Font(const Rom& rom, std::string_view language);

  const std::vector<sprites::Draw>& Commands() const { return batch_.pending; }

  bool HitButton(std::size_t first, float mouse_x, float mouse_y) const;

  void SetClip(int top, int bottom) {
    top_ = top;
    bottom_ = bottom;
  }

  // 仅在帧首没有借用时清图块。不重置提交版本号或背景缓冲。
  void ClearImages() { images_.clear(); }

  const SceneImage* Image(const std::string& key, const sprites::Tile& tile,
                          sprites::Pixels usage = sprites::Pixels::kColor);
  // 行缩略图只借用已解码的封面，角色卡需要延长图块在缓存内的存活时间。
  const SceneImage* FindImage(const std::string& key, bool keep_alive);

  // 无替换图时保留显式空指针，让 AET 跳过占位精灵。
  const SceneImage*& Replacement(const std::string& key) {
    return replacements_[key];
  }

  void DrawTile(const SceneImage* image, LayoutAnchor anchor);
  // 预览纹理由预览器负责生命周期。只在 GPU 提交流程中引用，不经过 CPU 像素缓存。
  void DrawPreview(ImTextureID texture, LayoutAnchor anchor);

 private:
  friend class AnimationBook;

  AetLayer layer_;
  Texture cpu_;
  MenuFontPage font_;
  std::string font_language_;
  std::map<std::pair<std::string, sprites::Pixels>, SceneImage> images_;
  std::map<std::string, const SceneImage*> replacements_;
  SceneImage output_;
  SceneImage preview_;
  sprites::Canvas batch_{output_};
  std::uint64_t revision_{};
  std::uint64_t generation_{};
  int visits_{};
  int top_{};
  int bottom_ = sprites::kScreenH;
};

// 一套同语言的 AET、SPR 和入口布局。根层指针来自自身 bank_，图块借用共享画布。
// 所有接收入口帧的接口都以该入口的首帧为零点。
class AnimationBook {
 public:
  AnimationBook(MenuCanvas& canvas, const std::string& name, const Rom& source);
  AnimationBook(const AnimationBook&) = delete;
  AnimationBook& operator=(const AnimationBook&) = delete;

  const std::string& Prefix() const { return prefix_; }

  bool HasTile(const std::string& name) const { return atlas_.contains(name); }

  float Marker(const std::string& name, const std::string& key,
               float fallback = 0) const;
  float Length(const std::string& name) const;
  ClipRange Clip(const std::string& name, const std::string& start,
                 const std::string& end, float fallback = 0) const;
  float PanelFrame(const std::string& name, float elapsed, float closing) const;
  float Loop(const std::string& name, float elapsed, bool intro = true) const;
  // 预设 2 的非单位步进。ticks 为经过的 60 Hz 更新数，step 是每步推进的资源帧数。
  float LoopAtStep(const std::string& name, float ticks, float step) const;
  float IconFrame(const std::string& name, int variant) const;
  float LevelFrame(const std::string& name, int level, float elapsed) const;
  float ConfirmFrame(const std::string& name, float elapsed) const;
  LayoutAnchor Anchor(const std::string& name, std::string_view key,
                      float frame);
  void DrawTile(const std::string& name, LayoutAnchor anchor);
  void Draw(const std::string& name, float frame, LayoutAnchor anchor = {});
  // 按子层在父合成内的真实起点采样，保留外层的布局变换和透明度。
  void DrawSegment(const std::string& parent, const std::string& child,
                   float frame, LayoutAnchor anchor);

 private:
  struct Layout {
    float frame = -1;
    std::map<std::string, LayoutAnchor, std::less<>> anchors;
    int visits{};

    void Collect(const sprites::Layer& layer, float time,
                 sprites::Affine parent, float alpha, sprites::PixelGrid grid,
                 int depth = 0);
  };

  struct Mask {
    sprites::Quad quad;
    int blend;
  };

  AnimationBook(MenuCanvas& canvas, const std::string& name, const Rom& source,
                const sprites::File& file);
  sprites::Quad Sprite(const sprites::Layer& layer, float time,
                       sprites::Affine transform, sprites::Pixels usage);
  void Render(const sprites::Layer& layer, float time, sprites::Affine parent,
              float alpha, sprites::PixelGrid grid, int depth = 0,
              const Mask* mask = nullptr);

  MenuCanvas& canvas_;
  std::string prefix_;
  sprites::Atlas atlas_;
  sprites::Bank bank_;
  std::map<std::string, std::map<std::string, float>, std::less<>> markers_;
  std::map<const sprites::Layer*, Layout> layouts_;
};

/// 选曲入口自带屏幕位置，画廊需传入统计页的父锚点。缺少原始图层或数字时返回 false。
bool DrawPlayerRank(AnimationBook& book, const PlayerRank& rank,
                    LayoutAnchor parent = {});

/// 无原始图集时的 ImGui 等级条。使用当前内容区宽度，精确经验值通过悬停查看。
void DrawRankProgress(const PlayerRank& rank);

// ImGui 返回逻辑像素，只需消除窗口留白。每次合成新建，点击在被页面处理后失效。
struct MenuOverlay {
  ImDrawList* draw_list = ImGui::GetBackgroundDrawList();
  const MenuFontPage* font = nullptr;
  ImVec2 size = ImGui::GetIO().DisplaySize;
  float scale = std::max(.001f, std::min(size.x / 1920, size.y / 1080));
  float offset_x = (size.x - scale * 1920) * .5f;
  float offset_y = (size.y - scale * 1080) * .5f;
  float mouse_x = (ImGui::GetIO().MousePos.x - offset_x) / scale;
  float mouse_y = (ImGui::GetIO().MousePos.y - offset_y) / scale;
  bool clicked = false;

  ImVec2 Position(float x, float y) const {
    return {offset_x + x * scale, offset_y + y * scale};
  }

  void Label(std::string_view text, float x, float y, float font_size,
             float width, ImU32 color = IM_COL32_WHITE, float anchor = .5f,
             float opacity = 1);
  void SongTitle(std::string_view text, LayoutAnchor box, float focus_age,
                 ImU32 color);

  bool Hit(LayoutAnchor anchor, float width = 0, float height = 0) const {
    return clicked && anchor.Hit(mouse_x, mouse_y, width, height);
  }
};

}  // namespace anydiva::rom_menu_internal

#endif  // ANYDIVA_SRC_MENU_ROM_MENU_ART_H_
