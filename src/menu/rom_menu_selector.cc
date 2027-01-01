#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <imgui.h>

#include "actors/costume.h"
#include "menu/library.h"
#include "menu/library_catalog.h"
#include "menu/rom_menu_state.h"
#include "menu/selector_groups.h"
#include "platform/number.h"
#include "sprites/song_art.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
// 页眉、难度条会覆盖列表边缘。仅限制点击和前景文字，AET 半行保留在覆盖层下。
constexpr int kListTop = 74;
constexpr int kListBottom = 605;
// 6E4E94 初始化等待计数，6E52AE 在入场结束或再次选曲后重新计时。
constexpr float kScrollHoldFrames = 30.f;

// 抓帧 7344 的 EID 662、781、790、796 将 PC 键帽拼成三片。普通键只把中片
// 从 10 拉宽到 14，页眉小键的两侧则各向中片覆盖 2，避免拉伸键帽的圆角。
void DrawSelectorKeycap(rom_menu_internal::AnimationBook& book,
                        rom_menu_internal::LayoutAnchor center,
                        const std::string& stem) {
  const bool small = stem == "tab_pc_bs";
  const float height = small ? 50.f : 60.f;
  const float side = small ? 20.f : 26.f;
  const float offset = small ? 13.f : 20.f;
  book.DrawTile(stem + "_c", center.Apply({0, 0, small ? 10.f : 14.f, height}));
  book.DrawTile(stem + "_l", center.Apply({-offset, 0, side, height}));
  book.DrawTile(stem + "_r", center.Apply({offset, 0, side, height}));
}

// scrl 的 st_sp..ed_sp 控制白色游标长度，位置由整个遮罩实例的平移决定。
// 原版 7536 的 EID 694 对应约 13 像素长的游标。按 6E2AE0 的十个常规行槽
// 估算可视比例，取最接近的 AET 帧。第零帧完全透明，短列表最多占整条轨道。
void DrawScrollThumb(rom_menu_internal::AnimationBook& book, int index,
                     int count, float alpha) {
  if (count <= 1 || alpha <= 0)
    return;
  constexpr float kRows = 10.f;
  const auto bar = book.Prefix() + "scrl";
  const auto range = book.Clip(bar, "st_sp", "ed_sp");
  const float frame = range.FrameAt(
      std::max(1.f, std::round(range.FrameCount() * kRows / count) - 1));
  const auto mask = book.Anchor(bar, bar + "_bar_mask__n.pic", frame);
  const auto fill = book.Anchor(bar, bar + "_bar__n.pic", frame);
  if (!mask.h || !fill.h)
    return;
  // 原始 100×312 遮罩的首尾不透明区间分别为 [1,8] 与 [90,97]。
  // 按其斜率移动，扣掉游标自身长度，使第一首和最后一首均不会越界。
  const float travel = std::max(0.f, mask.h * mask.sy - fill.h * fill.sy);
  const float y = travel * std::clamp(float(index) / (count - 1), 0.f, 1.f);
  book.Draw(bar, frame,
            {.x = std::round(y * 89.f / 311.f), .y = y, .alpha = alpha});
}

// 6F0CFF 从高亮底板的 st_sp_02 取数字框，坐标相对于底板中心。
// 9161、9915、17396 三帧的 EID 637/643 均将末位中心放在右缘内 7、中心线上方 4。
// 缺少该布局的语言包沿用外层模板。先在局部定位，最后继承移动中底板的缩放。
rom_menu_internal::LayoutAnchor SelectedDigit(
    rom_menu_internal::AnimationBook& book,
    rom_menu_internal::LayoutAnchor plate, std::string_view key,
    rom_menu_internal::LayoutAnchor fallback) {
  const auto layer = book.Prefix() + "list_base_sel";
  auto box = book.Anchor(layer, key, book.IconFrame(layer, 2));
  if (box.w <= 0 || box.h <= 0)
    return fallback;
  box.x += (box.w * .5f - 7) * box.sx;
  box.y -= 4 * box.sy;
  return plate.Apply(box);
}
}  // namespace

using rom_menu_internal::kCanvasScale;
using rom_menu_internal::LayerSuffix;

// 移动后先更新选中行，再交接背景、封面和曲名。原版 6DA82C 置入等待计数，
// 6DB2F0 递增，6DA918 在普通曲目的计数达到 7 后继续。录屏 2.783–3.050 s
// 先完成行滑动，再经过短暂停留。这里按 60 Hz AET 时钟近似，并跳过途经的封面解码。
void RomMenu::State::UpdateSelection(AnimationBook& book, const Song& song,
                                     double time, bool window_visible) {
  if (focused_song_ != &song) {
    const bool first = !focused_song_;
    const bool moved =
        !first && !window_visible && selection_moved_ > row_changed_;
    if (first) {
      scroll_entered_ = scroll_moved_ = -1;
    } else if (moved) {
      if (scroll_entered_ < 0 ||
          (selection_moved_ - scroll_moved_) * 60 > kScrollHoldFrames)
        scroll_entered_ = selection_moved_;
      scroll_moved_ = selection_moved_;
    }
    focused_song_ = &song;
    row_changed_ = moved ? selection_moved_ : time;
    constexpr int kCoverWaitFrames = 7;
    float delay = first ? 0.f : kCoverWaitFrames;
    if (moved && scroll_direction_) {
      const auto name =
          book.Prefix() + (scroll_direction_ > 0 ? "list_up" : "list_down");
      delay += book.Clip(name, "st_sp", "ed_sp").FrameCount();
    }
    cover_due_ = row_changed_ + delay / 60.;
  }

  if (shown_song_ == &song)
    return;
  // 快速确认时应立即切到当前曲目。静态菜单检查同样不等待动画。
  const bool immediate = UseStaticLayout() || page_ == Page::kStart;
  if (!immediate && time + 1.e-6 < cover_due_)
    return;
  previous_song_ = shown_song_;
  shown_song_ = &song;
  cover_changed_ = immediate ? time : std::min(cover_due_, time);
}

// 歌曲可共享图集，按 PV 号和音轨名查找。背景与前景分两遍绘制，避免切歌时相互遮挡。
void RomMenu::State::DrawCover(AnimationBook& book, const Song& song, float age,
                               bool background, bool outgoing) {
  auto id = sprites::PvCode(song.id);
  auto [it, fresh] = song_art_.try_emplace(song.id);
  if (fresh) {
    auto art = sprites::ResolveSongArt(
        song, [&](const auto& stem) { return locale_.Atlas(stem); },
        &thumbnails_);
    it->second = std::move(art.layers);
  }
  auto& atlas = it->second;
  for (std::string name : {"song_bg", "song_jk", "song_logo"}) {
    if ((name == "song_bg") != background)
      continue;
    auto tile = atlas.find(name);
    auto key = book.Prefix() + name + "_dummy";
    canvas_.Replacement(key) =
        tile != atlas.end() ? canvas_.Image(name + id, tile->second) : nullptr;
    auto layer = book.Prefix() + name;
    float frame = book.PanelFrame(layer, age, outgoing ? age : -1.f);
    book.Draw(layer, frame);
  }
  while (song_art_.size() > 8) {
    auto old = std::find_if(
        song_art_.begin(), song_art_.end(), [&](const auto& entry) {
          return entry.first != shown_song_->id &&
                 (!previous_song_ || entry.first != previous_song_->id);
        });
    song_art_.erase(old);
  }
}

// 原始数字按最右一位定位，pitch 是设计画布上的字距，digits 是最小位数。
void RomMenu::State::DrawNumber(AnimationBook& book, LayoutAnchor p, int value,
                                int digits, float pitch, bool index) {
  auto name = index ? "song_num40x34_0" : "score_num24x28_0";
  p.w = index ? 42 : 26;
  p.h = index ? 36 : 30;
  value = std::max(0, value);
  do {
    book.DrawTile(name + std::to_string(value % 10), p);
    value /= 10;
    p.x -= pitch;
    --digits;
  } while (digits > 0 || value);
}

// 同一锚点决定行底板、缩略图和命中区域。缩略图的左边缘会伸出底板，裁剪后仍可选中。
bool RomMenu::State::DrawSongRow(AnimationBook& book, MenuOverlay& ui,
                                 LayoutAnchor p, const Song& song, bool focus,
                                 float focus_age, const LayoutAnchor& window) {
  auto name = book.Prefix() + (focus ? "list sel" : "list");
  auto anchor = [&](const std::string& key, bool natural = false) {
    auto pt = book.Anchor(name, key, 0);
    if (natural)
      pt.sx = pt.sy = 1;
    return p.Apply(pt);
  };
  auto plate = anchor(focus ? "p_list_base_sel_c" : "p_list_base_c");
  auto difficulty = std::min(library_.level_, 4);
  auto c = catalog::FindChart(&song, library_.level_);
  auto icon = [&](const char* stem, int variant, LayoutAnchor pt) {
    const auto layer = book.Prefix() + stem;
    // 02_song 实例 351、377、387 在各自标记段末帧保持，不按统一的五帧长度外推。
    const auto end = book.Marker(layer, "ed_sp_" + LayerSuffix(variant), -1);
    book.Draw(layer,
              end >= 0 && end < book.Length(layer)
                  ? end
                  : book.IconFrame(layer, variant),
              pt);
  };
  icon(focus ? "list_base_sel" : "list_base", c ? 2 + difficulty : 8, plate);
  if (focus)
    book.Draw("list_base_nml_sel", book.Loop("list_base_nml_sel", focus_age),
              anchor("p_list_base_nml_sel_c", true));
  auto thumb = anchor("p_song_jk_thumbnail_c");
  auto id = sprites::PvCode(song.id);
  auto pic = thumbnails_.find(id);
  if (pic == thumbnails_.end()) {
    auto other = sprites::Lower(song.audio_path.stem().string());
    if (other.starts_with("pv_"))
      pic = thumbnails_.find(other.substr(3));
  }
  const SceneImage* thumbnail = nullptr;
  if (pic != thumbnails_.end())
    thumbnail = canvas_.Image("t" + pic->first, pic->second);
  else if (auto cached =
               canvas_.FindImage("song_jk" + id, /*keep_alive=*/false)) {
    thumb.w = thumb.h;
    thumbnail = cached;
  }
  if (thumbnail) {
    // 6E225F 将 CD18 替换成曲目的缩略图。父层负责行缩放，内部精灵仍有自己的
    // 128×64 尺寸、锚点和非等比变换。仅在缺少入口或借用大封面时直接贴图。
    if (pic != thumbnails_.end() && book.Length("song_jk_thumbnail") > 0) {
      canvas_.Replacement(book.Prefix() + "song_jk_thumbnail_dummy") =
          thumbnail;
      book.Draw("song_jk_thumbnail", 0, thumb);
    } else {
      canvas_.DrawTile(thumbnail, thumb);
    }
  }
  auto text = anchor("p_song_name_text_c ");
  float h = text.h * text.sy;
  // ImGui 文字在 AET 之后提交，需同步裁剪到列表范围并避开平移中的开始设置窗口。
  float right = 1920;
  if (window.alpha > .01f && text.y + h > window.y - 70 * window.sy &&
      text.y < window.y + 295 * window.sy)
    right = std::clamp(window.x - 315 * window.sx, 0.f, right);
  ui.draw_list->PushClipRect(ui.Position(0, kListTop / kCanvasScale),
                             ui.Position(right, kListBottom / kCanvasScale),
                             true);
  ui.SongTitle(song.title, text, focus ? focus_age : -1, IM_COL32_BLACK);
  ui.draw_list->PopClipRect();
  int cast = int(song.cast.size());
  if (cast > 1)
    icon("icon_module", std::min(5, cast), anchor("p_icon_module_c"));
  if (library_.favorites_.contains(song.id))
    icon("icon_fav", 2, anchor("p_icon_fav_c", true));
  if (c) {
    // 7344 的焦点徽标在 (218,413)，普通行沿用各自锚点的 0.8 倍缩放。
    if (song.slide || c->slide)
      icon("icon_sld", 2, anchor("p_icon_sld_c"));

    // 每半星一段。谱面星级不在该难度图集范围内时沿用能显示相同数值的首组图标。
    struct Rating {
      float first, last;
      int variant;
    };

    constexpr Rating ranges[] = {
        {1, 4.5f, 2}, {3, 6.5f, 10}, {4, 10, 18}, {6, 10, 31}, {6, 10, 40}};
    float rating{};
    auto parse = platform::FromChars(c->level.data(),
                                     c->level.data() + c->level.size(), rating);
    if (parse.ec == std::errc{} && std::isfinite(rating)) {
      auto r = ranges[difficulty];
      if (rating < r.first || rating > r.last)
        for (auto q : ranges)
          if (rating >= q.first && rating <= q.last) {
            r = q;
            break;
          }
      if (rating >= r.first && rating <= r.last)
        icon("lv_icon", r.variant + int(std::round((rating - r.first) * 2)),
             anchor("p_lv_icon_c", true));
    }
    auto best = library_.scores_.Get(song.id, library_.level_);
    // 6E2791 为每张谱面单独读取 NEW 标志。旧偏好没有开启历史时，仅能从成绩推断已玩。
    const auto started = library_.started_charts_.find(song.id);
    if (!best && (started == library_.started_charts_.end() ||
                  !(started->second & (1 << library_.level_))))
      icon("icon_new", 2, anchor("p_icon_new_c", true));
    int pct = best ? best->PackedAccuracy() : 0;
    auto score = anchor("p_fnt_cmn_num24x28_01_rt");
    auto whole = anchor("p_fnt_cmn_num24x28_02_rt");
    auto tail = anchor("p_fnt_cmn_num24x28_03_rt");
    if (focus) {
      // 外层模板是旧图集的回退。高亮底板自身有独立的分数和达成率数字框。
      score.x -= 10 * score.sx;
      score.y -= 2.5f * score.sy;
      tail.x += 4 * tail.sx;
      tail.y -= 2.5f * tail.sy;
      score = SelectedDigit(book, plate, "p_list3_score_numbers", score);
      tail =
          SelectedDigit(book, plate, "p_list4_achievement_rate_numbers", tail);
      whole = tail;
      whole.x -= (20 * 2 + 12) * tail.sx;
    } else {
      whole.x -= 3 * whole.sx;
    }
    // 原版先由右向左画两位小数、点和整数。EID 600/640 的点恰好位于相邻两字中心。
    DrawNumber(book, tail, pct % 100, 2, 20 * tail.sx);
    book.DrawTile("num24x28_dot", {(whole.x + tail.x - 20 * tail.sx) * .5f,
                                   whole.y + 6 * whole.sy, 12, 12, whole.sx,
                                   whole.sy, whole.alpha});
    DrawNumber(book, whole, pct / 100, 1, 20 * whole.sx);
    // 6F1BE0 仅限制画面上的七位分数，不修改存档或成绩排序。
    DrawNumber(book, score, best ? std::min(best->score, 9'999'999) : 0, 7,
               (focus ? 20 : 18) * score.sx);
    icon("icon_op", 2, anchor("p_icon_op_his_c", true));
    icon("icon_op", 4, anchor("p_icon_op_hid_c", true));
    icon("icon_op", 6, anchor("p_icon_op_sud_c", true));
    if (best) {
      auto& g = best->grade;
      icon("clear_icon",
           g == "PERFECT"     ? 6
           : g == "EXCELLENT" ? 5
           : g == "GREAT"     ? 4
           : g == "STANDARD"  ? 3
                              : 2,
           anchor("p_clear_icon_c"));
    }
  }
  return ui.mouse_y >= kListTop / kCanvasScale &&
         ui.mouse_y < kListBottom / kCanvasScale &&
         (ui.Hit(plate) || (thumbnail && ui.Hit(thumb)));
}

// 角色与曲名的布局分别有 6 和 10 个分组。两套原始锚点共用全部、收藏和翻页键。
const char* RomMenu::State::HeaderPanel() const {
  switch (library_.sort_) {
    case selector::kByName:
      return "sort_name";
    case selector::kByGrade:
      return "sort_result";
    case selector::kByStars:
      return library_.level_ < 2 ? "sort_difficulty_esy_to_nml"
                                 : "sort_difficulty_hrd_to_ext";
    default:
      return "sort_chara";
  }
}

// 7344 的角色标签和 9161 的读音标签都保持普通槽中心。选中图在原位放大，
// 最后绘制并优先接收重叠区域的点击，不把左右相邻分组向外推。
void RomMenu::State::DrawHeader(AnimationBook& book, MenuOverlay& ui,
                                float page_frame, float closing) {
  SyncChartTab();
  const int last = FavoriteTab();
  const std::string kind = HeaderPanel();
  const auto tab_name = [&](int index) -> std::string {
    if (!index)
      return "sort_all";
    if (index == last)
      return "sort_fav";
    if (library_.sort_ == selector::kByStars)
      return "sort_difficulty_" + LayerSuffix(index);
    return kind + "_" + LayerSuffix(index);
  };
  const auto tab_layer = [&](int index) {
    if (library_.sort_ == selector::kByStars && index > 0 && index < last)
      return selector::Stars(library_.level_).Tile(index);
    return tab_name(index);
  };
  const auto panel = book.Prefix() + kind;
  float slide = book.PanelFrame(panel, page_frame, closing);
  book.Draw(book.Prefix() + "header_belt",
            book.Loop(book.Prefix() + "header_belt", page_frame));
  book.Draw(panel, slide);
  // 选曲与开始设置共用页眉。经验来自玩家档案，切歌、改难度均不重播进度。
  const auto rank = library_.scores_.Rank();
  if (rank.available && !rom_menu_internal::DrawPlayerRank(book, rank)) {
    auto label = "Lv. " + LayerSuffix(rank.level) + "   " +
                 (rank.maxed ? "MAX" : std::to_string(rank.frame) + "%");
    ui.Label(label, 1707, 60, 32, 390);
  }
  const std::string focused = tab_name(filter_tab_);
  const auto small = book.Anchor(panel, "p_" + focused + "_c", slide);
  auto large = book.Anchor(panel, "p_" + focused + "_sel_c", slide);
  if (small.w > 0) {
    large.x = small.x;
    large.y = small.y;
  }
  int hit = -1;
  for (int slot = 0; slot <= last; ++slot) {
    const int i = slot == last ? last : slot == last - 1 ? 0 : slot + 1;
    if (i == filter_tab_)
      continue;
    const auto name = tab_name(i);
    auto pt = book.Anchor(panel, "p_" + name + "_c", slide);
    // 第二段叠黑色禁用片。循环整层会让本来可用的标签每半秒闪黑。
    const auto layer = book.Prefix() + tab_layer(i);
    const auto base = book.Clip(layer, "st_sp_01", "ed_sp_01");
    const bool empty = IsTabEmpty(i);
    book.Draw(layer,
              empty ? book.Marker(layer, "st_sp_02", base.last)
                    : base.first + std::fmod(page_frame, base.FrameCount()),
              pt);
    if (ui.Hit(pt))
      hit = i;
  }
  const auto selected = book.Prefix() + tab_layer(filter_tab_) + "_sel";
  book.Draw(selected, book.Loop(selected, page_frame), large);
  if (ui.Hit(large))
    hit = filter_tab_;
  for (int i : {1, 2}) {
    auto p = book.Anchor(panel, "key_help_header_" + LayerSuffix(i), slide);
    DrawSelectorKeycap(book, p, "tab_pc_bs");
    ui.Label(i == 1 ? "Q" : "E", p.x - 1, p.y, 24, 34,
             IM_COL32(116, 116, 116, 255), .5f, p.alpha);
    if (page_ == Page::kSongs && ui.Hit(p, 60, 60)) {
      ui.clicked = false;
      hit = -1;
      StepFilter(i == 1 ? -1 : 1);
    }
  }
  if (page_ == Page::kSongs && hit >= 0) {
    ui.clicked = false;
    SetFilter(hit);
  }
}

// 造型失效时与播放请求使用相同的临时回退，保留其他有效位置的缩略图。
// 开始设置保留选曲页的 F3 画风和 F4 换装键帽，弹窗不会改变对应操作。
void RomMenu::State::DrawSongInfo(AnimationBook& book, MenuOverlay& ui,
                                  const Song& song, float tabs, bool moving) {
  auto cap = [&](const std::string& base, const std::string& name,
                 float page_frame, const std::string& stem,
                 std::string_view key, ImU32 color) {
    auto p = book.Anchor(base, name, page_frame);
    p.sx = p.sy = 1;
    p.x = std::trunc(p.x);
    DrawSelectorKeycap(book, p, stem);
    ui.Label(key, p.x, p.y, 24, 36, color, .5f, p.alpha);
    if (page_ == Page::kSongs && (key == "←" || key == "→") &&
        ui.Hit(p, 60, 60)) {
      ui.clicked = false;
      library_.ChangeLevel(key == "←" ? -1 : 1);
    }
    return p;
  };
  cap(book.Prefix() + "lv_tab_arcade", "key_help_lv_tab_01", tabs,
      "shadow_pc_bs2", "←", IM_COL32_WHITE);
  cap(book.Prefix() + "lv_tab_arcade", "key_help_lv_tab_02", tabs,
      "shadow_pc_bs2", "→", IM_COL32_WHITE);
  auto style_key = cap("visual_settings", "key_help_lv_tab_01", 0,
                       "shadow_pc_bs", "F3", IM_COL32_WHITE);
  auto style = book.Anchor("visual_settings", "visual_settings_txt", 0);
  style.x = std::trunc(style.x);
  // 原版 7344 的 EID 793 使用语言包内的 170 × 50 图块，避免重复排版标志文字。
  const char* style_tile =
      library_.toon_ ? "visual_settings_01" : "visual_settings_02";
  if (book.HasTile(style_tile))
    book.DrawTile(style_tile, style);
  else
    ui.Label(library_.toon_ ? "MEGA39's" : "Future Tone", style.x, style.y, 27,
             style.w);
  if (ui.Hit(style_key) || ui.Hit(style)) {
    library_.toon_ = !library_.toon_;
    library_.MenuOperation("se_ft_music_selector_select_01");
    ui.clicked = false;
  }
  if (song.MusicOnly())
    return;
  auto saved = library_.ScopedCast(song);
  if (portrait_pv_ != song.id || portrait_cast_ != saved) {
    portrait_pv_ = song.id;
    portrait_cast_ = saved;
    portraits_.clear();
    try {
      if (library_.outfits_.empty())
        library_.outfits_ = LoadWardrobe(library_.rom_);
      auto available = library_.PlaybackCast(song);
      if (available != portrait_cast_ && !portrait_cast_.empty())
        ShowHint("部分造型已临时回退。按 R 检查，应用后才会更新保存的阵容。");
      for (auto& [slot, name] : ResolveCast(song, library_.outfits_, available))
        portraits_.push_back(CostumeModule(library_.rom_, name));
    } catch (const std::exception&) {
      return;
    }
  }
  if (portraits_.empty())
    return;
  int n = 0;
  for (int id : portraits_) {
    std::string name = "sel_md" + sprites::PvCode(id) + "cmn";
    auto key = book.Prefix() + "setting_chara_" + LayerSuffix(++n) + "_dummy";
    auto& image = canvas_.Replacement(key);
    // 列表滑动时保留右下底板和键帽，人物在落位时重新出现。
    if (id < 0 || moving)
      continue;
    if (auto cached = canvas_.FindImage(name, /*keep_alive=*/true)) {
      image = cached;
    } else {
      auto atlas = sprites::Load(library_.rom_.root, name);
      if (auto i = atlas.find("md_img"); i != atlas.end())
        image = canvas_.Image(name, i->second);
    }
  }
  float frame = 10 * n - 1;
  book.Draw(book.Prefix() + "module_setting", frame);
  auto p = book.Anchor(book.Prefix() + "module_setting", "p_info_set_c", frame);
  p.sx = p.sy = 1;
  book.Draw("info_set_txt_01",
            book.IconFrame("info_set_txt_01", library_.custom_scope_ + 1), p);
  cap(book.Prefix() + "module_setting_rs", "key_help_lv_tab_01", 0,
      "info_set_pc_bs", "F4", IM_COL32(116, 116, 116, 255));
}

// 退出动画仍渲染内容，禁止响应窗口内控件，避免同次点击再次提交播放请求。
void RomMenu::State::DrawStartSettings(AnimationBook& book, MenuOverlay& ui,
                                       float page_frame, float confirmed,
                                       float slide, bool closing, double time) {
  auto win = book.Prefix() + "startsetting_window";
  book.Draw(win, slide);
  bool inside = false;
  // 仅真实的指针移动或点击才抢回键盘焦点，窗口滑入时不要被静止的鼠标选中。
  auto& io = ImGui::GetIO();
  if (!closing && confirmed < 0 && !io.WantCaptureMouse &&
      !library_.show_settings_ && !library_.show_cast_ &&
      !library_.confirm_exit_ &&
      (ui.clicked || io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
    // 鼠标移到页脚或其他控件时保留原焦点，左右键帽应操作当前行。
    int hover = book.Anchor(win, "p_start_btn_c", slide)
                        .Hit(ui.mouse_x, ui.mouse_y, 566, 88)
                    ? 0
                    : -1;
    for (int i = 1; i <= 3; ++i) {
      auto p =
          book.Anchor(win, "p_startsetting_selector_" + LayerSuffix(i), slide);
      if (p.Hit(ui.mouse_x, ui.mouse_y, 532, 50) &&
          SettingEnabled(SettingAt(i)))
        hover = i;
    }
    if (hover >= 0 && hover != setting_focus_) {
      setting_focus_ = hover;
      focus_changed_ = time;
    }
  }
  const float focus_age =
      UseStaticLayout() ? page_frame : float((time - focus_changed_) * 60);
  auto draw_row = [&](int id, std::string_view label, std::string_view value,
                      bool enabled = true) {
    auto p =
        book.Anchor(win, "p_startsetting_selector_" + LayerSuffix(id), slide);
    // 亮态的名称和文本框与普通态位置不同。命中和绘制都随窗口平移，不保留上次打开的焦点。
    const bool active =
        enabled && !closing && confirmed < 0 && setting_focus_ == id;
    auto name = book.Prefix() + "startsetting_selector_01_" +
                (active    ? "on"
                 : enabled ? "off"
                           : "blank");
    float frame = active ? book.Loop(name, focus_age, /*intro=*/false)
                         : std::max(0.f, book.Length(name) - 1);
    book.Draw(name, frame, p);
    auto a = p.Apply(book.Anchor(
        name, active ? "p_startsetting_name_sel_c" : "p_startsetting_name_c",
        frame));
    auto v = p.Apply(book.Anchor(name, "p_startsetting_txt_c", frame));
    ui.Label(label, a.x, a.y, 23 * a.sy, a.w * a.sx,
             active ? IM_COL32_WHITE : IM_COL32(94, 98, 109, 255), .5f,
             a.alpha);
    ui.Label(value, v.x, v.y, 24 * v.sy, v.w * v.sx, IM_COL32_WHITE, .5f,
             v.alpha);
    if (closing)
      return 0;
    inside |= ui.Hit(p, 615, 106);
    // 两个箭头都在底板中心右侧。用选项值的实际中心区分方向，滑入时也跟随父层移动。
    const float divider = v.w > 0 ? v.x : p.x;
    return enabled && ui.Hit(p, 532, 50) ? (ui.mouse_x < divider ? -1 : 1) : 0;
  };
  const auto& labels = locale_.Labels();
  // 0x2e–0x37、0x3b–0x3d、0x62–0x63 来自各语言 lang2/str_array.bin。
  // 焦点、灰态和实际按键共用 SettingAt / SettingEnabled，不能只把文字换成灰色。
  auto toggle = [&](bool on) {
    return option_text_.Lookup(on ? 0x32 : 0x33, on ? "ON" : "OFF");
  };
  const auto selection =
      registering_ ? registration_ : library_.Selection(StartMode());
  for (int id = 1; id <= 3; ++id) {
    const auto item = SettingAt(id);
    const bool enabled = SettingEnabled(item);
    std::string_view title;
    std::string_view value;
    std::string vocal;
    char timestamp[24];
    switch (item) {
      case Setting::kNoFail:
        title = option_text_.Lookup(0x35, labels.no_fail);
        value = toggle(library_.no_fail_);
        break;
      case Setting::kModifier: {
        constexpr const char* kModifiers[] = {"NONE", "HI SPEED", "HIDDEN",
                                              "SUDDEN"};
        const int mode = std::clamp(library_.rhythm_display_.modifier, 0, 3);
        title = option_text_.Lookup(0x36, labels.options);
        value = option_text_.Lookup(0x2e + mode, kModifiers[mode]);
        break;
      }
      case Setting::kPracticeStart:
        title = option_text_.Lookup(0x3d, "Start Time");
        std::snprintf(timestamp, sizeof(timestamp), "%d:%02d",
                      library_.practice_start_ / 60,
                      library_.practice_start_ % 60);
        value = timestamp;
        break;
      case Setting::kDifficulty:
        title = option_text_.Lookup(0x3c, "Change Video");
        value = registration_.level == 2 ? option_text_.Lookup(0x62, "HARD")
                                         : option_text_.Lookup(0x63, "NORMAL");
        break;
      case Setting::kVocal:
        title = option_text_.Lookup(0x37, labels.voice);
        vocal = SelectVocal(0);
        value = vocal;
        break;
      case Setting::kSuccess:
        title = option_text_.Lookup(0x3b, "Success Effects");
        value = toggle(selection.branch == 2);
        break;
      case Setting::kVideo:
        title = option_text_.Lookup(0x3c, "Change Video");
        value = toggle(selection.alternate);
        break;
      case Setting::kMode:
        continue;
    }
    if (!enabled)
      value = option_text_.Lookup(0x34, labels.unavailable);
    if (const int step = draw_row(id, title, value, enabled))
      ChangeSetting(id, step);
  }
  auto p = book.Anchor(win, "p_start_btn_c", slide);
  // 原版 0x12B261 与 0x12B561 分别选择 _on / _off 表，登记用第五个有效条目。
  constexpr const char* start_buttons[]{"rhythmgame_start", "pvviewing_start",
                                        "practice_start"};
  bool focused = setting_focus_ == 0 || confirmed >= 0;
  auto button = book.Prefix() + "startsetting_" +
                (registering_ ? "regist" : start_buttons[play_mode_]) +
                (focused ? "_btn_on" : "_btn_off");
  // 6FB19E / 6FB576 对应循环亮态和静态普通态。重新聚焦或切模式时从新实例的段首播放。
  float button_frame = std::max(0.f, book.Length(button) - 1);
  if (confirmed >= 0)
    button_frame = book.ConfirmFrame(button, confirmed);
  else if (focused)
    button_frame = book.Loop(button, focus_age, /*intro=*/false);
  book.Draw(button, button_frame, p);
  auto arrow = book.Prefix() + (focused ? "startsetting_start_arrow_on"
                                        : "startsetting_start_arrow_off");
  if (confirmed < 0 && !registering_) {
    auto leave = book.Clip(arrow, "st_out", "ed_out");
    float out_age = closing ? float((time - window_closing_) * 60) : 0.f;
    // 普通箭头没有循环段。反复播放完整入口会每隔 12 帧隐去两帧。
    float frame = focused ? book.Loop(arrow, focus_age, /*intro=*/false)
                          : book.Clip(arrow, "st_in", "ed_in").last;
    if (!closing || out_age < leave.FrameCount())
      book.Draw(arrow, closing ? leave.FrameAt(out_age) : frame, p);
  }
  if (closing)
    return;
  if (ui.Hit(p, 566, 88)) {
    setting_focus_ = 0;
    if (!registering_ && std::abs(ui.mouse_x - p.x) > .35f * 566 * p.sx)
      ChangeSetting(0, ui.mouse_x < p.x ? -1 : 1);
    else
      Press();
  } else if (ui.clicked && ui.mouse_y < 1015 && !inside && p.alpha >= .25f &&
             !ui.Hit(p, 630, 175)) {
    library_.MenuOperation("se_ft_sys_cansel_01");
    GoToPage(Page::kSongs);
  }
}

// 采样当前难度帧的普通标签。选中标签含宽透明边，无需重选，不能挤占末行和相邻标签。
int RomMenu::State::DrawDifficultyTabs(AnimationBook& book,
                                       const MenuOverlay& ui, const Song& song,
                                       float frame) {
  static constexpr const char* kDifficultyKeys[]{"esy", "nml", "hrd", "ext",
                                                 "exex"};
  auto layer = book.Prefix() + "lv_tab_arcade";
  book.Draw(layer, frame);
  int hit = -1;
  for (int i = 0; i < 5; ++i) {
    if (!catalog::FindChart(&song, i))
      book.Draw(std::string("lv_tab_arcade_") + kDifficultyKeys[i] + "_off",
                frame);
    if (page_ == Page::kSongs && ui.clicked &&
        i != std::min(library_.level_, 4) &&
        ui.Hit(book.Anchor(
            layer, book.Prefix() + "lv_" + kDifficultyKeys[i] + ".pic", frame)))
      hit = i;
  }
  return hit;
}

// 开始设置叠在普通列表上，非焦点曲目仍保持原亮度。只有离开选曲页
// 才采样整页退场，不能用弹窗的透明度驱动列表自己的退场曲线。
std::pair<std::string, float> RomMenu::State::ListLayout(AnimationBook& book,
                                                         float elapsed,
                                                         float age,
                                                         float closing) const {
  if (closing >= 0) {
    auto name = book.Prefix() + "list_out2";
    return {name, book.Clip(name, "st_out", "ed_out").FrameAt(closing)};
  }
  if (scroll_direction_) {
    auto name =
        book.Prefix() + (scroll_direction_ > 0 ? "list_up" : "list_down");
    auto move = book.Clip(name, "st_sp", "ed_sp");
    if (age < move.FrameCount())
      return {name, move.FrameAt(age)};
  }
  const auto in = book.Prefix() + "list_in";
  auto entry = book.Clip(in, "st_in", "ed_in");
  if (elapsed < entry.FrameCount() && !scroll_direction_)
    return {in, entry.FrameAt(elapsed)};
  const auto loop = book.Prefix() + "list_loop";
  return {loop, book.Loop(loop, elapsed)};
}

// 6E53D0 由列表移动触发，6E52D7 先隐去游标，再让底板单独退场。
// 7344 和 7432 中底板已透明，曲数仍显示。数字不随光标位置变化。
void RomMenu::State::DrawScrollInfo(AnimationBook& book, int n, float elapsed,
                                    float closing) {
  if (scroll_entered_ >= 0 && n > 1 && !UseStaticLayout()) {
    const auto base = book.Prefix() + "scrl_base";
    const float age =
        elapsed - float((scroll_entered_ - selector_opened_) * 60);
    const float idle = elapsed - float((scroll_moved_ - selector_opened_) * 60);
    const float intro = book.Clip(base, "st_in", "ed_in").FrameCount();
    const float out =
        std::max(closing, std::min(age - intro, idle) - kScrollHoldFrames);
    const float state = book.PanelFrame(base, age, out);
    book.Draw(base, state);
    if (out < 0)
      DrawScrollThumb(book, library_.index_, n,
                      book.Anchor(base, base + ".pic", state).alpha);
    else if (out >= book.Clip(base, "st_out", "ed_out").FrameCount())
      scroll_entered_ = -1;
  }
  const auto count = book.Prefix() + "song_num";
  float frame = book.PanelFrame(count, elapsed, closing);
  auto position = book.Anchor(count, "p_fnt_cmn_num40x34_01_rt", frame);
  book.Draw(count, frame);
  DrawNumber(book, position, n, 1, 34, true);
  DrawNumber(book, book.Anchor(count, "p_fnt_cmn_num40x34_02_rt", frame),
             library_.selector_total_, 1, 24, true);
}

// page_frame、age 和 confirmed 使用 60 Hz 设计帧，time 为单调时钟秒。先绘出同一首歌，再提交一次操作。
void RomMenu::State::DrawSongSelector(MenuOverlay& ui, float page_frame,
                                      float age, float confirmed, double time) {
  auto& book = GetBook("nswgam_songselector");
  if (!library_.song_ || library_.view_.empty())
    SetFilter(0);
  if (!library_.song_ || !book.Length(book.Prefix() + "list_loop"))
    throw std::runtime_error("Missing song selector layout");
  if (thumbnails_.empty())
    thumbnails_ = locale_.Atlas("sel_pvtmb");
  auto& song = *library_.song_;
  bool start = page_ == Page::kStart;
  float row_time =
      UseStaticLayout() ? 150.f : float((time - selector_opened_) * 60);
  auto win = book.Prefix() + "startsetting_window";
  float closing =
      selector_closing_ < 0 ? -1 : float((time - selector_closing_) * 60);
  float slide = book.PanelFrame(win, page_frame, -1);
  if (window_closing_ >= 0) {
    auto leave = book.Clip(win, "st_out", "ed_out");
    float exit_age = float((time - window_closing_) * 60);
    slide = leave.FrameAt(exit_age);
    if (exit_age >= leave.FrameCount())
      window_closing_ = -1;
    else
      ui.clicked = false;
  }
  bool window_visible = start || window_closing_ >= 0;
  LayoutAnchor window =
      window_visible ? book.Anchor(win, "p_startsetting_selector_01", slide)
                     : LayoutAnchor{.alpha = 0};
  window_alpha_ = window.alpha;
  auto [layout, sample] = ListLayout(book, row_time, age, closing);
  bool moving = layout == book.Prefix() + "list_up" ||
                layout == book.Prefix() + "list_down";
  UpdateSelection(book, song, time, window_visible);
  const float focus_age =
      UseStaticLayout() ? row_time : float((time - row_changed_) * 60);
  float enter = UseStaticLayout() ? 10.f : float((time - cover_changed_) * 60);
  if (enter >= book.Clip(book.Prefix() + "song_jk", "st_out", "ed_out")
                   .FrameCount() ||
      closing >= 0)
    previous_song_ = nullptr;
  if (closing >= 0 ||
      (!previous_song_ &&
       enter < book.Clip(book.Prefix() + "song_bg", "st_in", "ed_in").last))
    DrawBackground();
  // 过渡时先画两张背景，再画两张封面和曲名，保持跨图集的原始层序。
  for (bool background : {true, false}) {
    if (previous_song_)
      DrawCover(book, *previous_song_, enter, background, true);
    DrawCover(book, *shown_song_, closing < 0 ? enter : closing, background,
              closing >= 0);
  }
  int hit = -1, n = int(library_.view_.size());
  // 录屏 2.79–2.89 s 的白边与旧行一同上滑，直到新行在第五个定位槽落位。
  const int center = library_.index_ - (moving ? scroll_direction_ : 0);
  const auto& visual_song = *library_.view_[(center + n) % n];
  // EID 435 的首尾普通行延伸到页眉和难度栏之后，裁剪由画布边界和后续图层完成。
  for (int pass : {0, 1})
    for (int slot = 1; slot <= 11; ++slot) {
      bool focus = slot == 5;
      if (focus != bool(pass))
        continue;
      auto p = book.Anchor(
          layout, "p_selector_dummy_" + LayerSuffix(slot) + "_c", sample);
      const float half = p.h * p.sy * .5f;
      if (p.alpha <= .001f || p.y + half <= 0 || p.y - half >= 1080)
        continue;
      int i = (center + slot - 5 + 6 * n) % n;
      if (DrawSongRow(book, ui, p, *library_.view_[i], focus, focus_age,
                      window))
        hit = i;
    }
  DrawHeader(book, ui, row_time, closing);
  book.Draw("nsw_menu_fotter_arcade",
            book.Loop("nsw_menu_fotter_arcade", row_time));
  if (shown_level_ != library_.level_) {
    level_changed_ = shown_level_ < 0 ? selector_opened_ : time;
    shown_level_ = library_.level_;
  }
  const float tab_age =
      UseStaticLayout() ? row_time : float((time - level_changed_) * 60);
  const float tabs = book.LevelFrame(book.Prefix() + "lv_tab_arcade",
                                     std::min(shown_level_, 4), tab_age);
  int tab = DrawDifficultyTabs(book, ui, visual_song, tabs);
  DrawScrollInfo(book, n, row_time, closing);
  DrawSongInfo(book, ui, visual_song, tabs, moving);
  if (window_visible)
    DrawStartSettings(book, ui, page_frame, confirmed, slide, !start, time);
  else if (ui.clicked) {
    if (tab >= 0) {
      if (catalog::FindChart(&song, tab)) {
        if (tab != library_.level_)
          library_.MenuOperation("se_ft_music_selector_difficulty_change_01");
        library_.level_ = tab;
        if (library_.sort_ == selector::kByStars ||
            library_.sort_ == selector::kByGrade)
          SetFilter(0);
        else
          library_.Refresh();
      } else
        ShowHint(std::string("此曲没有 ") + catalog::kLevels[tab] + " 谱面");
    } else if (hit == library_.index_ || ui.Hit({1580, 435}, 680, 640))
      Press();
    else if (hit >= 0)
      SelectSong(hit);
  }
  DrawKeyHelp(book, ui, row_time, closing);
}

// 让各个 AET 入口完成自己的退场。只有转场结束才重置筛选器和选中项。
void RomMenu::State::AdvanceSelector(double time, bool dialog) {
  if (selector_closing_ < 0)
    return;
  if (dialog) {
    selector_closing_ = -1;
    return;
  }
  auto& book = GetBook("nswgam_songselector");
  float end = 0;
  for (auto key : {"list_out2", HeaderPanel(), "scrl_base", "song_num",
                   "song_bg", "song_jk", "song_logo"})
    end = std::max(
        end, book.Clip(book.Prefix() + key, "st_out", "ed_out").FrameCount());
  if ((time - selector_closing_) * 60 + 1e-6 >= end)
    GoToPage(registering_ ? Page::kPlaylist : Page::kMain);
}

}  // namespace anydiva
