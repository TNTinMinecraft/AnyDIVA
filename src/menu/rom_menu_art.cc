#include "menu/rom_menu_art.h"

#include <cmath>
#include <stdexcept>
#include <utility>

#include "resources/rom.h"
#include "resources/utf8.h"

namespace anydiva::rom_menu_internal {
namespace {
constexpr sprites::Affine kScreen{kCanvasScale, 0, 0, kCanvasScale};
}  // namespace

using sprites::Affine;
using sprites::Bank;
using sprites::CheckAet;
using sprites::File;
using sprites::Layer;
using sprites::Load;
using sprites::Mul255;
using sprites::PixelGrid;
using sprites::Pixels;
using sprites::PixelsFor;
using sprites::Premultiply;
using sprites::Quad;
using sprites::Read;
using sprites::Tile;
using sprites::TrackMatte;

// ROM 布局使用两位编号，包括 01 至 09 的前导零。
std::string LayerSuffix(int index) {
  return (index < 10 ? "0" : "") + std::to_string(index);
}

// 将局部锚点投影到所属列表行或按钮，并继承父层透明度。
LayoutAnchor LayoutAnchor::Apply(LayoutAnchor child) const {
  return {x + sx * child.x, y + sy * child.y,   child.w, child.h, sx * child.sx,
          sy * child.sy,    alpha * child.alpha};
}

// 鼠标与锚点都在设计画布内，尺寸要乘上父层缩放。透明或缺失的锚点不可点击。
bool LayoutAnchor::Hit(float mouse_x, float mouse_y, float width,
                       float height) const {
  return alpha >= .25f &&
         std::abs(mouse_x - x) * 2 <= (width ? width : w) * sx &&
         std::abs(mouse_y - y) * 2 <= (height ? height : h) * sy;
}

// time 使用父合成帧，位置与绘制路径同样按入口层模式取整，布局锚点额外采样局部帧。
void AnimationBook::Layout::Collect(const Layer& layer, float time,
                                    Affine parent, float alpha, PixelGrid grid,
                                    int depth) {
  if (depth > 32 || ++visits > 65536 || !layer.Contains(time))
    return;
  alpha *= layer.Opacity(time);
  auto matrix = parent * layer.Project(time, grid);
  if (layer.children) {
    auto frame_time = layer.Time(time);
    for (auto i = layer.children->rbegin(); i != layer.children->rend(); ++i)
      Collect(*i, frame_time, matrix, alpha, grid, depth + 1);
  } else if (auto video = layer.video) {
    auto [x, y] = layer.LayoutAnchor(time, matrix);
    anchors.try_emplace(
        layer.name,
        LayoutAnchor{x, y, float(video->width), float(video->height),
                     std::hypot(matrix.a, matrix.b),
                     std::hypot(matrix.c, matrix.d), alpha});
  }
}

// 先释放上帧命令中的借用指针，再淘汰两帧内未使用的图像。
void MenuCanvas::BeginFrame() {
  ++generation_;
  visits_ = 0;
  batch_.pending.clear();
  batch_.drawn = false;
  replacements_.clear();
  top_ = 0;
  bottom_ = sprites::kScreenH;
  std::erase_if(images_, [&](auto& item) {
    return item.second.last_use + 2 < generation_;
  });
}

const MenuFontPage* MenuCanvas::Font(const Rom& rom,
                                     std::string_view language) {
  if (language.empty())
    language = "ja";
  if (font_language_ != language) {
    font_language_ = language;
    try {
      SceneImage atlas;
      auto face = MenuFont::Load(rom, language, atlas);
      font_.texture.Update(atlas);
      font_.face = std::move(face);
      // Update 已复制直通白字。原数组保留相同 alpha，转为预乘黑字供 AET 叠放。
      for (std::size_t i = 0; i < atlas.rgba.size(); i += 4)
        atlas.rgba[i] = atlas.rgba[i + 1] = atlas.rgba[i + 2] = 0;
      atlas.revision = ++revision_;
      font_.ink = std::move(atlas);
      font_.layers = &batch_;
    } catch (const std::runtime_error&) {
      // 缺少字库时维持 ImGui 原字形，不在后续每一帧重试解包。
      font_.texture.Clear();
      font_.face = {};
      font_.ink = {};
      font_.layers = nullptr;
    }
  }
  return font_.texture ? &font_ : nullptr;
}

// 缓存键同时区分图集来源和像素用途，遮罩可与普通精灵共用原始 alpha。
const SceneImage* MenuCanvas::Image(const std::string& key, const Tile& tile,
                                    Pixels usage) {
  auto [it, fresh] = images_.try_emplace(std::make_pair(key, usage));
  if (fresh) {
    auto data = tile.Decode();
    Premultiply(data, usage);
    data.revision = ++revision_;
    it->second = std::move(data);
  }
  it->second.last_use = generation_;
  return &it->second;
}

// 角色卡会连续展示许多帧，封面退场时的临时借用则不延长缓存寿命。
const SceneImage* MenuCanvas::FindImage(const std::string& key,
                                        bool keep_alive) {
  const auto image = images_.find({key, Pixels::kColor});
  if (image == images_.end())
    return nullptr;
  if (keep_alive)
    image->second.last_use = generation_;
  return &image->second;
}

// anchor 使用设计画布上的中心坐标，裁剪范围则已映射到 1280×720 的目标像素。
void MenuCanvas::DrawTile(const SceneImage* data, LayoutAnchor anchor) {
  if (!data || !anchor.w || !anchor.h)
    return;
  auto matrix = anchor.Transform();
  matrix.x -= anchor.w * anchor.sx * .5f;
  matrix.y -= anchor.h * anchor.sy * .5f;
  Quad quad(kScreen * matrix, int(anchor.w), int(anchor.h));
  quad.top = std::max(quad.top, top_);
  quad.bottom = std::min(quad.bottom, bottom_);
  quad.Bind(*data);
  batch_.Draw(quad, 3, anchor.alpha);
}

// 角色必须位于公共背景与装备列表之间。使用预览贴图的原始尺寸计算 UV，
// 允许脚部伸出画布，页脚和选择窗仍由同一个 AET 批次依次覆盖。
void MenuCanvas::DrawPreview(ImTextureID texture, LayoutAnchor anchor) {
  preview_.width = 640;
  preview_.height = 960;
  auto matrix = anchor.Transform();
  matrix.x -= anchor.w * anchor.sx * .5f;
  matrix.y -= anchor.h * anchor.sy * .5f;
  Quad quad(kScreen * matrix, int(anchor.w), int(anchor.h));
  quad.Bind(preview_);
  quad.top = std::max(quad.top, top_);
  quad.bottom = std::min(quad.bottom, bottom_);
  quad.render_texture = static_cast<std::uint32_t>(texture);
  batch_.Draw(quad, 3, anchor.alpha);
}

// 主菜单的占位符比按钮宽约 500 设计像素。只在点击时抽样本按钮刚提交的图块，
// 用与 CPU 合成器相同的逆变换和遮罩，排除人物背景和透明边缘。
bool MenuCanvas::HitButton(std::size_t first, float mouse_x,
                           float mouse_y) const {
  const int x = int(mouse_x * kCanvasScale), y = int(mouse_y * kCanvasScale);
  for (std::size_t i = first; i < batch_.pending.size(); ++i) {
    const auto& draw = batch_.pending[i];
    const auto& sprite = draw.sprite;
    if (x < sprite.left || x >= sprite.right || y < sprite.top ||
        y >= sprite.bottom)
      continue;
    int color[4], mask[4];
    if (!sprite.Sample<true>(x, y, color))
      continue;
    int opacity = draw.alpha;
    if (draw.mask.image) {
      if (!draw.mask.Sample<true>(x, y, mask))
        continue;
      opacity = Mul255(opacity, mask[3]);
    }
    if (Mul255(opacity, color[3]) >= 64)
      return true;
  }
  return false;
}

// GPU 与 CPU 路径消费同一份按顺序记录的命令，CPU 回退最后只上传合成结果。
void MenuCanvas::Submit(Renderer& renderer, bool force_cpu, bool loading) {
  if (batch_.pending.empty())
    throw std::runtime_error("Empty menu AET");
  if (batch_.pending.size() > 2048)
    throw std::runtime_error("Menu draw limit");
  if (force_cpu) {
    if (!batch_.Finish()) {
      if (loading)
        renderer.LoadingBackground();
      return;
    }
    cpu_.Update(output_);
  }
  if (loading) {
    renderer.LoadingArtwork(layer_, batch_.pending,
                            force_cpu ? &cpu_ : nullptr);
  } else if (force_cpu) {
    renderer.Backdrop(cpu_);
  } else
    renderer.Aet(layer_, batch_.pending, true);
}

AnimationBook::AnimationBook(MenuCanvas& canvas, const std::string& name,
                             const Rom& source)
    : AnimationBook(
          canvas, name, source,
          Read(sprites::AnimationPath(source.root, name), 64u << 20)) {
}

// 播放标记相对于入口首帧保存。按主合成优先的顺序绑定同名条目，不保留临时文件指针。
AnimationBook::AnimationBook(MenuCanvas& canvas, const std::string& name,
                             const Rom& source, const File& file)
    : canvas_(canvas),
      prefix_(name + "_"),
      atlas_(Load(source.root, name)),
      bank_(file) {
  if (atlas_.empty())
    throw std::runtime_error("Missing SPR " + name);
  std::size_t scene = Bank::SceneOffset(file);
  std::size_t composition_table = file.U32(scene + 36), remaining = 65536;
  for (std::size_t k = bank_.comps.size(); k--;) {
    std::size_t base = file.U32(composition_table + 8 * k + 4);
    for (std::size_t j = 0; j < bank_.comps[k].size(); ++j) {
      auto& layer = bank_.comps[k][j];
      bank_.roots.try_emplace(layer.name, &layer);
      if (bank_.roots.at(layer.name) != &layer)
        continue;
      auto offset = base + j * 48;
      std::size_t count = file.U32(offset + 32), table = file.U32(offset + 36);
      CheckAet(count <= remaining);
      remaining -= count;
      for (std::size_t index = 0; index < count; ++index) {
        auto marker_offset = table + 8 * index;
        markers_[layer.name].try_emplace(
            file.Name(file.U32(marker_offset + 4)),
            file.Real(marker_offset) - layer.start);
      }
    }
  }
}

// 标记名按资源原文匹配，缺少某个入场或循环段时由调用者提供回退帧。
float AnimationBook::Marker(const std::string& name, const std::string& key,
                            float fallback) const {
  auto it = markers_.find(name);
  if (it == markers_.end())
    return fallback;
  auto j = it->second.find(key);
  return j == it->second.end() ? fallback : j->second;
}

// 返回入口的持续帧数，结束帧本身不参与绘制。
float AnimationBook::Length(const std::string& name) const {
  auto i = bank_.roots.find(name);
  return i == bank_.roots.end() ? 0 : i->second->end - i->second->start;
}

// 有的 ed_out 指向图层末帧之后。统一截到可见区间，缺标记的语言包仍可按实际层长播放。
ClipRange AnimationBook::Clip(const std::string& name, const std::string& start,
                              const std::string& end, float fallback) const {
  const float limit = std::max(0.f, Length(name) - 1);
  const float first = std::clamp(Marker(name, start, fallback), 0.f, limit);
  return {first, std::clamp(Marker(name, end, limit), first, limit)};
}

// 进场后保持最后一帧，退场切换到同一入口的 st_out。-1 代表尚未开始退出。
float AnimationBook::PanelFrame(const std::string& name, float elapsed,
                                float closing) const {
  return closing < 0 ? Clip(name, "st_in", "ed_in").FrameAt(elapsed)
                     : Clip(name, "st_out", "ed_out").FrameAt(closing);
}

// 循环标记 ed_lp 包含末帧。入场动画播完后按完整标记区间循环。
float AnimationBook::Loop(const std::string& name, float frame,
                          bool intro) const {
  const auto range = Clip(name, "st_lp", "ed_lp");
  if (intro && frame < range.first)
    return std::max(0.f, frame);
  return range.first +
         std::fmod(std::max(0.f, intro ? frame - range.first : frame),
                   range.FrameCount());
}

// 28EC50 在超过 ed_lp 时重置到 st_lp，并丢弃越界余量。半速播放的末帧只能
// 占一个更新步，不能先按整帧取模再把结果乘以倍率。
float AnimationBook::LoopAtStep(const std::string& name, float ticks,
                                float step) const {
  const auto intro = Clip(name, "st_in", "ed_lp");
  if (!(step > 0) || !std::isfinite(step))
    return intro.first;
  auto duration = [step](ClipRange range) {
    return std::floor((range.last - range.first) / step) + 1.f;
  };
  const float repeat = ticks - duration(intro);
  if (repeat < 0)
    return intro.FrameAt(ticks * step);
  const auto loop = Clip(name, "st_lp", "ed_lp");
  return loop.FrameAt(std::fmod(repeat, duration(loop)) * step);
}

// 图标、成绩和底板用从 01 起算的独立段。取本段首帧，不能假定每段都足五帧。
// 例如 lv_icon 的最后一段只到 ed_sp_48=238，父入口在 239 帧已经关闭。
float AnimationBook::IconFrame(const std::string& name, int variant) const {
  return Clip(name, "st_sp_" + LayerSuffix(variant),
              "ed_sp_" + LayerSuffix(variant), (variant - 1) * 5.f)
      .first;
}

// 难度条与灰态覆盖层用同一段号。循环长度取自当前语言的 AET，切换时从段首播放。
float AnimationBook::LevelFrame(const std::string& name, int level,
                                float elapsed) const {
  const auto id = LayerSuffix(level + 1);
  const auto range = Clip(name, "st_lp_" + id, "ed_lp_" + id, 10 + 60 * level);
  return range.first + std::fmod(std::max(0.f, elapsed), range.FrameCount());
}

// 从确认标记 st_sp 开始播放，到 ed_sp 时停住，保持提交期间的选中状态。
float AnimationBook::ConfirmFrame(const std::string& name, float frame) const {
  return Clip(name, "st_sp", "ed_sp").FrameAt(frame);
}

// 每个入口缓存一个采样帧。同一帧布局与按钮命中使用同一份原始锚点。
LayoutAnchor AnimationBook::Anchor(const std::string& name,
                                   std::string_view key, float frame) {
  auto i = bank_.roots.find(name);
  if (i == bank_.roots.end())
    return {.alpha = 0};
  auto& layout = layouts_[i->second];
  if (layout.frame != frame) {
    layout.anchors.clear();
    layout.frame = frame;
    layout.visits = 0;
    layout.Collect(*i->second, i->second->start + frame, {}, 1,
                   i->second->EntryGrid());
  }
  auto it = layout.anchors.find(key);
  return it == layout.anchors.end() ? LayoutAnchor{.alpha = 0} : it->second;
}

// 独立 SPR 使用与 AET 自带精灵相同的缓存键和预乘规则。
void AnimationBook::DrawTile(const std::string& name, LayoutAnchor anchor) {
  auto it = atlas_.find(name);
  if (it != atlas_.end())
    canvas_.DrawTile(canvas_.Image(prefix_ + name, it->second), anchor);
}

// time 是父合成帧。曲目替换图已绑定为普通 RGBA，其他图块按遮罩或绘制用途选择像素变体。
Quad AnimationBook::Sprite(const Layer& layer, float time, Affine matrix,
                           Pixels usage) {
  auto v = layer.video;
  auto source = layer.Source(time);
  if (!source)
    return {};
  Quad q(matrix, v->width, v->height);
  q.top = std::max(q.top, canvas_.top_);
  q.bottom = std::min(q.bottom, canvas_.bottom_);
  if (!q.Visible())
    return {};
  const auto& key = *source;
  if (auto r = canvas_.replacements_.find(key);
      r != canvas_.replacements_.end()) {
    if (!r->second)
      return {};
    q.Bind(*r->second);
  } else {
    if (!key.starts_with(prefix_))
      return {};
    auto name = key.substr(prefix_.size());
    auto item = atlas_.find(name);
    if (item == atlas_.end() && name.ends_with('_'))
      item = atlas_.find(name.substr(0, name.size() - 1));
    if (item == atlas_.end())
      return {};
    auto pixels = canvas_.Image(key, item->second, usage);
    q.Bind(*pixels);
  }
  return q;
}

// 遮罩与其混合状态来自同一请求链首。两者只在当前递归中借用，无需复制或缓存纹理。
// 逆序遍历以恢复绘制顺序。相邻遮罩层可隐藏，采样只依赖子层的 TrackMatte 和帧区间。
void AnimationBook::Render(const Layer& layer, float time, Affine parent,
                           float alpha, PixelGrid grid, int depth,
                           const Mask* mask) {
  if (depth >= 32 || ++canvas_.visits_ > 100000 || !layer.active ||
      !layer.Contains(time))
    return;
  // 直接配对的双纹理请求只带链首遮罩的顶点色，进入递归时已经乘过。
  // 子合成内的普通精灵仍须各自采样透明度，即使继承了外部遮罩。
  if (!mask || !layer.video || layer.matte == TrackMatte::kNone)
    alpha *= layer.Opacity(time);
  if (!(alpha > .001f))
    return;
  auto matrix = parent * layer.Project(time, grid);
  if (layer.video) {
    int blend = mask ? mask->blend : layer.blend;
    canvas_.batch_.Draw(Sprite(layer, time, matrix, PixelsFor(blend)), blend,
                        alpha, mask ? &mask->quad : nullptr);
    return;
  }
  if (!layer.children)
    return;
  auto frame = layer.Time(time);
  auto& layers = *layer.children;
  for (int i = int(layers.size()) - 1; i >= 0; --i) {
    auto& child = layers[i];
    if (child.matte == TrackMatte::kNone || i == 0)
      Render(child, frame, matrix, alpha, grid, depth + 1, mask);
    else {
      auto& matte = layers[--i];
      if (!matte.Contains(frame) || !child.Contains(frame))
        continue;
      auto q = Sprite(matte, frame, matrix * matte.Project(frame, grid),
                      PixelsFor(matte.blend, child.matte));
      Mask cut{q, matte.blend};
      if (q.Visible())
        Render(child, frame, matrix, alpha * matte.Opacity(frame), grid,
               depth + 1, &cut);
    }
  }
}

// frame 是入口相对帧。整棵合成共用入口的 __f 精度模式。
void AnimationBook::Draw(const std::string& name, float frame,
                         LayoutAnchor anchor) {
  auto i = bank_.roots.find(name);
  if (i != bank_.roots.end())
    Render(*i->second, i->second->start + frame, kScreen * anchor.Transform(),
           anchor.alpha, i->second->EntryGrid());
}

// 外层 selecting 重复使用同名 st_sp / ed_sp。按钮自己的标记是相对帧，
// 用父合成的实际子层时间窗反推入口时间，不假定同组按钮等长且相邻。
void AnimationBook::DrawSegment(const std::string& parent,
                                const std::string& child, float frame,
                                LayoutAnchor anchor) {
  const auto root = bank_.roots.find(parent);
  if (root == bank_.roots.end())
    return;
  const auto& layer = *root->second;
  if (!layer.children || !layer.scale)
    return;
  for (const auto& segment : *layer.children) {
    if (segment.name != child)
      continue;
    const float local = segment.start + frame;
    if (segment.Contains(local))
      Draw(parent, (local - layer.offset) / layer.scale, anchor);
    return;
  }
}

// 6B6D29 按等级区间提交截断后的帧号。两套 prayer_rank 都是 0..100 闭区间，
// 但零进度分别依赖缩放和透明度，因此保留各自的 AET 遮罩，满级取实际末帧。
bool DrawPlayerRank(AnimationBook& book, const PlayerRank& rank,
                    LayoutAnchor parent) {
  const std::string layer = "prayer_rank";
  if (!rank.available || book.Length(layer) <= 0)
    return false;
  const auto clip = book.Clip(layer, "st_sp", "ed_sp");
  const float frame = rank.maxed ? clip.last : clip.FrameAt(float(rank.frame));
  auto slot = book.Anchor(layer, "p_fnt_cmn_num40x48_01_c", frame);
  const int level = std::clamp(rank.level, 0, 99);
  const auto tens = "rank_num40x48_" + LayerSuffix(level / 10);
  const auto units = "rank_num40x48_" + LayerSuffix(level % 10);
  if (!slot.w || !slot.h || !book.HasTile(tens) || !book.HasTile(units))
    return false;
  book.Draw(layer, frame, parent);
  // 7344 的 EID 784、787 分别显示 0 和 2。每格 40×48，四周各留一像素，
  // 两个精灵的中心相对数字槽偏移 -21 和 +19，个位数同样需要左侧的零。
  book.DrawTile(tens, parent.Apply(slot.Apply({-21, 0, 42, 50})));
  book.DrawTile(units, parent.Apply(slot.Apply({19, 0, 42, 50})));
  return true;
}

// ImGui 也使用同一份帧号，避免接近门槛时因四舍五入提前满条。
void DrawRankProgress(const PlayerRank& rank) {
  if (!rank.available)
    return;
  auto title = "玩家等级 " + LayerSuffix(rank.level);
  if (rank.maxed)
    title += "    满级";
  else
    title += "    " + std::to_string(rank.total - rank.lower) + " / " +
             std::to_string(rank.upper - rank.lower);
  ImGui::ProgressBar(rank.maxed ? 1.f : rank.frame * .01f, {-1, 0},
                     title.c_str());
  if (rank.maxed)
    ImGui::SetItemTooltip("累计经验 %d    已满级", rank.total);
  else
    ImGui::SetItemTooltip("累计经验 %d    升级还需 %d", rank.total,
                          rank.Remaining());
}

// 按对齐点和原始文本框宽度缩放文字，颜色本身的透明度与动画透明度相乘。
void MenuOverlay::Label(std::string_view text, float x, float y,
                        float font_size, float width, ImU32 color, float anchor,
                        float opacity) {
  if (text.empty() || opacity < .01f || width <= 0 || font_size <= 0)
    return;
  auto alpha = (color & IM_COL32_A_MASK) >> IM_COL32_A_SHIFT;
  color = (color & ~IM_COL32_A_MASK) |
          (ImU32(std::clamp(opacity, 0.f, 1.f) * alpha) << IM_COL32_A_SHIFT);
  const int units = font ? font->face.Measure(text) : 0;
  if (units) {
    // 7344 EID 514 以 502.24 × 34.4 绘制 17 个全角单位，只压缩水平方向。
    const float step = std::min(width / units, font_size / MenuFont::kHeight);
    const float left = x - units * step * anchor;
    const float top = y - font_size * .5f;
    const auto id = font->texture.Id();
    draw_list->PushTextureID(id);
    int advance = 0;
    while (!text.empty()) {
      // Measure 已逐字检查同一段输入，当前帧内不会替换图集。
      const auto& glyph = *font->face.Find(unicode::NextCodepoint(text));
      auto start = Position(left + advance * step, top);
      advance += glyph.width;
      auto end = Position(left + advance * step, top + font_size);
      draw_list->AddImage(id, start, end, {glyph.u0, glyph.v0},
                          {glyph.u1, glyph.v1}, color);
    }
    draw_list->PopTextureID();
    return;
  }
  auto* fallback = ImGui::GetFont();
  auto start = text.data(), end = start + text.size();
  float w = fallback->CalcTextSizeA(font_size, 1e6f, 0, start, end).x;
  if (w > width) {
    font_size *= width / w;
    w = width;
  }
  draw_list->AddText(fallback, font_size * scale,
                     Position(x - w * anchor, y - font_size * .5f), color,
                     start, end);
}

namespace {
// 7344 EID 554/577/514 先提交滚动到列表边缘的文字，再覆盖半透明页眉与难度栏。
// 以同一裁剪线拆开单个字形，不能整行切换分辨率，否则滑过分界时字形会闪动。
void DrawCoveredTitle(const MenuOverlay& ui, std::string_view text,
                      LayoutAnchor box, float x, float step) {
  const auto& page = *ui.font;
  if (!page.layers)
    return;
  const auto lo = ui.draw_list->GetClipRectMin();
  const auto hi = ui.draw_list->GetClipRectMax();
  const float top = box.y * kCanvasScale;
  const float bottom = top + box.h * box.sy * kCanvasScale;
  const int first = std::lround((lo.y - ui.offset_y) * kCanvasScale / ui.scale);
  const int last = std::lround((hi.y - ui.offset_y) * kCanvasScale / ui.scale);
  // 录屏 4.5 s 和 230 s 可见下方曲名透过倾斜的设置窗口。前景的裁剪右界
  // 只决定 ImGui 与 AET 交接位置，不能像曲名自身的右界那样丢掉后续字形。
  const float front_right = (hi.x - ui.offset_x) / ui.scale;
  const float left = std::max(box.x, (lo.x - ui.offset_x) / ui.scale);
  const float right = box.x + box.w * box.sx;
  if ((top >= first && bottom <= last && right <= front_right) ||
      top >= sprites::kScreenH || bottom <= 0)
    return;
  // 逆变换和矩形边界共用像素中心规则。相邻字形在同一条列边界交接，不多采一列。
  auto edge = [](float pos, int limit) {
    return int(std::ceil(std::clamp(pos - .5f, 0.f, float(limit))));
  };
  const float scale_x = step * kCanvasScale;
  const float scale_y = (bottom - top) / MenuFont::kHeight;
  const int panel = edge(front_right * kCanvasScale, sprites::kScreenW);
  if (scale_x <= 0 || scale_y <= 0)
    return;
  int advance = 0;
  while (!text.empty()) {
    const auto& glyph = *page.face.Find(unicode::NextCodepoint(text));
    const float start = x + advance * step;
    advance += glyph.width;
    const float end = x + advance * step;
    if (end <= left || start >= right)
      continue;
    Quad q;
    q.image = &page.ink;
    q.left = edge(std::max(left, start) * kCanvasScale, sprites::kScreenW);
    q.right = edge(std::min(right, end) * kCanvasScale, sprites::kScreenW);
    q.inverse = {
        1 / scale_x,
        0,
        0,
        1 / scale_y,
        glyph.u0 * page.ink.width + (.5f - start * kCanvasScale) / scale_x,
        glyph.v0 * page.ink.height + (.5f - top) / scale_y};
    const int y0 = edge(top, sprites::kScreenH);
    const int y1 = edge(bottom, sprites::kScreenH);
    if (y0 < first) {
      q.top = y0;
      q.bottom = std::min(first, y1);
      page.layers->Draw(q, 3, box.alpha);
    }
    if (y1 > last) {
      q.top = std::max(last, y0);
      q.bottom = y1;
      page.layers->Draw(q, 3, box.alpha);
    }
    // 上下两部分已画过，右侧只补中间的矩形，避免重复混合边角。
    if (q.right > panel && y1 > first && y0 < last) {
      q.left = std::max(q.left, panel);
      q.top = std::max(first, y0);
      q.bottom = std::min(last, y1);
      page.layers->Draw(q, 3, box.alpha);
    }
  }
}
}  // namespace

// 6F09A2 / 6F4490 将滚动距离记在宽 1920 的排版空间中。只让选中行的溢出文字滚动，
// 按 60 Hz 设计帧推算等待与位移，重复采样同一帧不会改变滚动进度。
void MenuOverlay::SongTitle(std::string_view text, LayoutAnchor box,
                            float focus_age, ImU32 color) {
  const float width = box.w * box.sx, height = box.h * box.sy;
  if (text.empty() || box.alpha < .01f || width <= 0 || height <= 0)
    return;
  // 选曲器在 1920 排版空间将首字左上角取整，保留后续各字的亚像素进位。
  const int units = font ? font->face.Measure(text) : 0;
  if (units) {
    box.x = std::round(box.x);
    box.y = std::round(box.y);
  }
  float x = box.x;
  float text_width = width;
  if (focus_age >= 0) {
    const auto natural = units
                             ? units * height / MenuFont::kHeight
                             : ImGui::GetFont()
                                   ->CalcTextSizeA(height, 1e6f, 0, text.data(),
                                                   text.data() + text.size())
                                   .x;
    if (natural > width) {
      constexpr float layout_width = 1920, wait_frames = 60, scroll_step = 5;
      const float unit_scale = width / layout_width;
      const float length = natural / unit_scale;
      const float travel =
          std::fmod(std::max(0.f, focus_age - wait_frames) * scroll_step,
                    length + layout_width);
      x += (travel > length ? length + layout_width - travel : -travel) *
           unit_scale;
      text_width = natural;
    }
  }
  if (units)
    DrawCoveredTitle(*this, text, box, x,
                     std::min(text_width / units, height / MenuFont::kHeight));
  // 裁剪范围与正在滑动的行一起移动，并继承列表边界和设置窗口遮挡区域。
  draw_list->PushClipRect(Position(box.x, box.y - height * .1f),
                          Position(box.x + width, box.y + height), true);
  Label(text, x, box.y + (units ? .5f : .45f) * height, height, text_width,
        color, 0, box.alpha);
  draw_list->PopClipRect();
}

}  // namespace anydiva::rom_menu_internal
