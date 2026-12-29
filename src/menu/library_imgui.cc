#include <algorithm>
#include <cmath>
#include <utility>

#include <imgui_internal.h>  // 保持快捷键排序与 ImGui 表头方向一致。

#include "menu/library.h"
#include "menu/library_catalog.h"
#include "menu/rom_menu_art.h"

namespace anydiva {
namespace {
constexpr const char* kCategories[]{"全部类型", "3D MV", "视频",
                                    "2D",       "歌单",  "收藏"};
constexpr const char* kOrders[]{"编号", "曲名", "作者", "BPM"};
static_assert(std::size(kCategories) == catalog::kCategoryCount);
constexpr int kSortCount = int(std::size(kOrders));
constexpr int kFilterCount = int(std::size(kCastFilters));

// 翻页键、滚轮、纹理预取和卡片绘制共用页容量，末页允许不足一行。
constexpr int kGridColumns = 4;
constexpr int kGridRows = 2;
constexpr int kPageSize = kGridColumns * kGridRows;

// 带视频图层的 3D MV 仍按实时场景分类。
const char* Kind(const Song& s) {
  return !s.MusicOnly() ? "3D MV" : s.HasMovie() ? "VIDEO" : "2D";
}

// 缩小窗口时给下拉箭头保留可点击宽度。
void ComboWidth(float width) {
  ImGui::SetNextItemWidth(std::max(40.f, width));
}

// 详情栏宽度不足时可通过悬停查看完整文字。
void Label(const std::string& value) {
  ImGui::TextUnformatted(value.c_str());
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    ImGui::SetTooltip("%s", value.c_str());
}
}  // namespace

// 输入框和子菜单自己消费按键。Esc 仍可清空筛选并留在曲库。
void Library::ImguiKey(SDL_Keycode key) {
  if (editing_ && key != SDLK_ESCAPE)
    return;
  if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
    return;
  if (key == SDLK_ESCAPE)
    MenuOperation("se_ft_sys_cansel_01");
  switch (key) {
    case SDLK_ESCAPE:
      if (search_[0] || category_ || filter_) {
        ClearFilters();
        Refresh();
      } else if (!editing_)
        Close();
      break;
    case SDLK_UP:
      Select(index_ - (cover_grid_ ? kGridColumns : 1));
      break;
    case SDLK_DOWN:
      Select(index_ + (cover_grid_ ? kGridColumns : 1));
      break;
    case SDLK_PAGEUP:
      Select(index_ - kPageSize);
      break;
    case SDLK_PAGEDOWN:
      Select(index_ + kPageSize);
      break;
    case SDLK_HOME:
      Select(0);
      break;
    case SDLK_END:
      Select(int(view_.size()) - 1);
      break;
    case SDLK_LEFT:
      if (cover_grid_)
        Select(index_ - 1);
      else
        ChangeLevel(-1);
      break;
    case SDLK_RIGHT:
      if (cover_grid_)
        Select(index_ + 1);
      else
        ChangeLevel(1);
      break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_v:
      MenuOperation("se_ft_music_selector_enter_01");
      Launch(Mode::kMovie);
      break;
    case SDLK_g:
      MenuOperation("se_ft_music_selector_enter_01");
      Launch(Mode::kRhythm);
      break;
    case SDLK_t:
      MenuOperation("se_ft_music_selector_enter_01");
      Launch(Mode::kPractice);
      break;
    case SDLK_p:
      TogglePreview();
      break;
    case SDLK_a:
      ToggleQueue();
      break;
    case SDLK_F1:
      ToggleFavorite();
      break;
    case SDLK_f:
      sort_ = (sort_ + 1) % kSortCount;
      descending_ = false;
      sort_pending_ = true;
      Refresh();
      break;
    case SDLK_q:
    case SDLK_e:
      filter_ =
          (filter_ + (key == SDLK_e ? 1 : kFilterCount - 1)) % kFilterCount;
      Refresh();
      break;
    case SDLK_F2:
      toon_ = !toon_;
      break;
    case SDLK_F5:
      OpenGallery(Gallery::Page::kTheater);
      break;
    case SDLK_o:
    case SDLK_SPACE:  // 菜单上下文的手柄 Start，Y 已用于快速练习。
      show_settings_ = true;
      break;
  }
}

void Library::Menu(const char* renderer) {
  if (!ImGui::BeginMenuBar())
    return;
  if (ImGui::BeginMenu("文件")) {
    if (ImGui::MenuItem("宣传剧场", "F5"))
      OpenGallery(Gallery::Page::kTheater);
    ImGui::Separator();
    if (ImGui::MenuItem("退出", "Esc"))
      Close();
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("曲库")) {
    if (ImGui::MenuItem("游戏菜单", "F7"))
      SwitchMenu();
    ImGui::MenuItem("封面网格", nullptr, &cover_grid_);
    if (ImGui::MenuItem("搜索", "Ctrl+F"))
      focus_ = true;
    if (ImGui::MenuItem("清除筛选")) {
      ClearFilters();
      Refresh();
    }
    if (ImGui::BeginMenu("排序")) {
      for (int n = 0; n < kSortCount; ++n)
        if (ImGui::MenuItem(kOrders[n], nullptr, sort_ == n)) {
          sort_ = n;
          descending_ = false;
          sort_pending_ = true;
          Refresh();
        }
      ImGui::Separator();
      if (ImGui::MenuItem("降序", nullptr, &descending_)) {
        sort_pending_ = true;
        Refresh();
      }
      ImGui::EndMenu();
    }
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("播放")) {
    if (ImGui::MenuItem("播放 MV", "Enter", false, song_ != nullptr))
      Launch(Mode::kMovie);
    if (ImGui::MenuItem("节奏游戏", "G", false,
                        catalog::FindChart(song_, level_) != nullptr))
      Launch(Mode::kRhythm);
    if (ImGui::MenuItem("练习", "T", false,
                        catalog::FindChart(song_, level_) != nullptr))
      Launch(Mode::kPractice);
    ImGui::Separator();
    if (ImGui::MenuItem(menu_preview_ ? "停止试听" : "试听", "P", false,
                        song_ && song_->preview_length > 0))
      TogglePreview();
    if (ImGui::MenuItem("选择角色", "F3", false, song_ && !song_->MusicOnly()))
      OpenCast();
    if (ImGui::MenuItem("选择服装", "F4", false, song_ && !song_->MusicOnly()))
      OpenCast(true);
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("歌单")) {
    const bool starred = song_ && favorites_.contains(song_->id);
    if (ImGui::MenuItem(starred ? "取消收藏" : "收藏歌曲", "F1", false,
                        song_ != nullptr))
      ToggleFavorite();
    if (ImGui::MenuItem("查看收藏", nullptr,
                        category_ == catalog::kFavorites)) {
      category_ = catalog::kFavorites;
      Refresh();
    }
    ImGui::Separator();
    bool listed = song_ && std::find(queue_.begin(), queue_.end(), song_->id) !=
                               queue_.end();
    if (ImGui::MenuItem(listed ? "移出歌单" : "加入歌单", "A", false,
                        song_ != nullptr))
      ToggleQueue();
    if (ImGui::MenuItem("查看歌单", nullptr, category_ == catalog::kPlaylist)) {
      category_ = catalog::kPlaylist;
      Refresh();
    }
    if (ImGui::MenuItem("连续播放", nullptr, false, !queue_.empty()))
      BeginPlaylist();
    if (ImGui::MenuItem(
            "清空播放列表",
            category_ == catalog::kPlaylist ? "Ctrl+Delete" : nullptr, false,
            !queue_.empty()))
      AskClearQueue();
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("画廊")) {
    if (ImGui::MenuItem("宣传剧场", "F5"))
      OpenGallery(Gallery::Page::kTheater);
    if (ImGui::MenuItem("游玩记录"))
      OpenGallery(Gallery::Page::kRecords);
    if (ImGui::MenuItem("本地排名"))
      OpenGallery(Gallery::Page::kRanking);
    if (ImGui::MenuItem("键盘教程"))
      OpenGallery(Gallery::Page::kTutorial);
    ImGui::Separator();
    if (ImGui::MenuItem("制作人员"))
      OpenGallery(Gallery::Page::kStaff);
    if (ImGui::MenuItem("版权信息"))
      OpenGallery(Gallery::Page::kLicense);
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("设置")) {
    if (ImGui::MenuItem("设置与键位", "O / Start"))
      show_settings_ = true;
    if (ImGui::MenuItem("窗口适应屏幕"))
      fit_window_ = true;
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("帮助")) {
    ImGui::MenuItem("Dear ImGui 指标", nullptr, &show_metrics_);
    if (ImGui::MenuItem("关于 AnyDIVA"))
      show_about_ = true;
    ImGui::EndMenu();
  }
  std::string info = std::string("Dear ImGui ") + ImGui::GetVersion() +
                     "   |   bgfx / " + renderer;
  float text_width = ImGui::CalcTextSize(info.c_str()).x;
  if (ImGui::GetContentRegionAvail().x > text_width + 12) {
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - text_width - 12);
    ImGui::TextDisabled("%s", info.c_str());
  }
  ImGui::EndMenuBar();
}

// 角色筛选使用与卡片相同的代号顺序，首项保留为全部角色。
void Library::Toolbar() {
  const auto width = ImGui::GetContentRegionAvail().x;
  const auto gap = ImGui::GetStyle().ItemSpacing.x;
  const bool wide = width > 980;
  const float combo = wide ? 144.f : 116.f;
  const float action = wide ? 112.f : 86.f;
  const float find =
      width - 2 * combo - action - (wide ? 2 * action + 2 * gap : 0) - 3 * gap;
  ComboWidth(find);
  if (focus_) {
    ImGui::SetKeyboardFocusHere();
    focus_ = false;
  }
  if (ImGui::InputTextWithHint(
          "##find", "搜索曲名、作者、角色或 PV 编号    Ctrl+F", search_,
          sizeof(search_), ImGuiInputTextFlags_EscapeClearsAll))
    Refresh();
  editing_ = ImGui::IsItemActive();
  ImGui::SameLine();
  ComboWidth(combo);
  if (ImGui::Combo("##category", &category_, kCategories,
                   catalog::kCategoryCount))
    Refresh();
  ImGui::SetItemTooltip("筛选曲目类型或查看歌单");
  ImGui::SameLine();
  ComboWidth(combo);
  if (ImGui::Combo("##cast", &filter_, kCastFilters, kFilterCount))
    Refresh();
  ImGui::SetItemTooltip("筛选角色    Q / E");
  ImGui::SameLine();
  if (ImGui::Button("重置筛选", {action, 0})) {
    ClearFilters();
    Refresh();
  }
  if (wide) {
    ImGui::SameLine();
    if (ImGui::Button("画廊  F5", {action, 0}))
      OpenGallery(Gallery::Page::kTheater);
    ImGui::SameLine();
    if (ImGui::Button("设置与键位", {action, 0}))
      show_settings_ = true;
  }
}

void Library::VisibleCovers(int rows) {
  if (!song_)
    return;
  std::vector<int> wanted{song_->id};
  for (int i = first_; i < std::min(first_ + rows, int(view_.size())); ++i)
    if (i != index_)
      wanted.push_back(view_[i]->id);
  if (art_.size() > std::max<size_t>(24, wanted.size())) {
    std::erase_if(art_, [&](auto& item) {
      return std::find(wanted.begin(), wanted.end(), item.first) ==
             wanted.end();
    });
  }
  for (int id : wanted)
    if (!art_.contains(id)) {
      auto image = covers_.Get(id, opts_.check);
      if (!image)
        break;
      if (!image->rgba.empty())
        art_[id].UploadMaterial(*image);
      else
        art_.try_emplace(id);
    }
}

void Library::Grid(float width, float height) {
  if (ImGui::BeginChild("##jacket-grid", {width, height}, 0,
                        ImGuiWindowFlags_NoScrollbar)) {
    const auto& style = ImGui::GetStyle();
    auto area = ImGui::GetContentRegionAvail();
    float w = std::floor((area.x - (kGridColumns - 1) * style.ItemSpacing.x) /
                         kGridColumns);
    float h = std::floor((area.y - ImGui::GetFrameHeightWithSpacing() -
                          kGridRows * style.ItemSpacing.y) /
                         kGridRows);
    float side = std::max(
        1.f, std::min(w - 10, h - 2 * ImGui::GetTextLineHeight() - 12));
    if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel)
      Select(index_ + (ImGui::GetIO().MouseWheel < 0 ? kPageSize : -kPageSize));
    first_ = index_ / kPageSize * kPageSize;
    VisibleCovers(kPageSize);
    int end = std::min(first_ + kPageSize, int(view_.size()));
    for (int n = first_; n < end; ++n) {
      if (n % kGridColumns)
        ImGui::SameLine();
      auto& entry = *view_[n];
      ImGui::PushID(entry.id);
      auto pos = ImGui::GetCursorScreenPos();
      if (ImGui::Selectable("##cover", index_ == n,
                            ImGuiSelectableFlags_AllowDoubleClick, {w, h})) {
        Select(n);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
          Launch(Mode::kMovie);
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s\n%s", entry.title.c_str(), entry.artist.c_str());
      auto draw = ImGui::GetWindowDrawList();
      draw->PushClipRect(pos, {pos.x + w, pos.y + h}, true);
      ImVec2 start{pos.x + (w - side) * .5f, pos.y + 4};
      if (auto it = art_.find(entry.id); it != art_.end() && it->second)
        draw->AddImage(it->second.Id(), start,
                       {start.x + side, start.y + side});
      float y = start.y + side + 4;
      draw->AddText({pos.x + 4, y}, ImGui::GetColorU32(ImGuiCol_Text),
                    entry.title.c_str());
      draw->AddText({pos.x + 4, y + ImGui::GetTextLineHeight()},
                    ImGui::GetColorU32(ImGuiCol_TextDisabled),
                    (catalog::Pv(entry.id) + "  " + Kind(entry)).c_str());
      draw->PopClipRect();
      ImGui::PopID();
    }
    if (view_.empty())
      ImGui::TextDisabled("没有匹配的歌曲");
    else {
      ImGui::SetCursorPosY(area.y - ImGui::GetFrameHeightWithSpacing());
      if (ImGui::Button("上一页"))
        Select(index_ - kPageSize);
      ImGui::SameLine();
      ImGui::Text("%d / %d", first_ / kPageSize + 1,
                  (int(view_.size()) + kPageSize - 1) / kPageSize);
      ImGui::SameLine();
      if (ImGui::Button("下一页"))
        Select(index_ + kPageSize);
    }
  }
  ImGui::EndChild();
}

void Library::Table(float width, float height) {
  const bool narrow = width < 675;
  const float thumb = ImGui::GetFrameHeight() + 4;
  const float row = thumb + 2 * ImGui::GetStyle().CellPadding.y;
  constexpr auto flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                         ImGuiTableFlags_Sortable | ImGuiTableFlags_RowBg |
                         ImGuiTableFlags_Borders |
                         ImGuiTableFlags_SizingStretchProp;
  if (!ImGui::BeginTable("##songs", 6, flags, {width, height}))
    return;
  constexpr auto fixed = ImGuiTableColumnFlags_WidthFixed;
  constexpr auto stretch = ImGuiTableColumnFlags_WidthStretch;
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("编号", fixed | ImGuiTableColumnFlags_DefaultSort,
                          narrow ? 60.f : 74.f, 0);
  ImGui::TableSetupColumn(
      "##cover",
      fixed | ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_NoResize,
      thumb);
  ImGui::TableSetupColumn("曲名", stretch, 1.6f, 1);
  ImGui::TableSetupColumn("作者", stretch, 1.f, 2);
  ImGui::TableSetupColumn("BPM", fixed, narrow ? 52.f : 64.f, 3);
  ImGui::TableSetupColumn("类型", fixed | ImGuiTableColumnFlags_NoSort,
                          narrow ? 58.f : 80.f);
  if (sort_pending_) {
    constexpr int columns[]{0, 2, 3, 4};
    ImGui::TableSetColumnSortDirection(columns[sort_],
                                       descending_
                                           ? ImGuiSortDirection_Descending
                                           : ImGuiSortDirection_Ascending,
                                       false);
    sort_pending_ = false;
  }
  ImGui::TableHeadersRow();
  if (auto specs = ImGui::TableGetSortSpecs();
      specs && specs->SpecsDirty && specs->SpecsCount) {
    auto& column = specs->Specs[0];
    auto reverse = column.SortDirection == ImGuiSortDirection_Descending;
    if (sort_ != int(column.ColumnUserID) || descending_ != reverse) {
      sort_ = int(column.ColumnUserID);
      descending_ = reverse;
      Refresh();
    }
    specs->SpecsDirty = false;
  }
  if (view_.empty()) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(2);
    ImGui::TextDisabled("没有匹配的歌曲");
  } else {
    first_ = std::max(0, int(ImGui::GetScrollY() / row));
    const int rows = std::max(1, int((height - ImGui::GetFrameHeight()) / row));
    // 滚轮改变选曲，拖动原生滚动条仅浏览列表，不修改当前选择。
    auto wheel = ImGui::GetIO().MouseWheel;
    if (wheel && ImGui::IsWindowHovered() && !ImGui::GetIO().KeyCtrl)
      Select(index_ - (wheel > 0 ? 1 : -1) * std::max(1, int(std::abs(wheel))));
    VisibleCovers(rows + 3);
    bool follow = std::exchange(reveal_, false);
    ImGuiListClipper clip;
    clip.Begin(int(view_.size()), row);
    if (follow)
      clip.IncludeItemByIndex(index_);
    while (clip.Step())
      for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
        const auto& item = *view_[i];
        ImGui::TableNextRow(0, row);
        ImGui::PushID(item.id);
        ImGui::TableSetColumnIndex(0);
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, {0, .5f});
        if (ImGui::Selectable(catalog::Pv(item.id).c_str(), index_ == i,
                              ImGuiSelectableFlags_SpanAllColumns |
                                  ImGuiSelectableFlags_AllowDoubleClick,
                              {0, thumb})) {
          Select(i);
          if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            Launch(Mode::kMovie);
        }
        ImGui::PopStyleVar();
        if (follow && i == index_ && (i < first_ || i >= first_ + rows))
          ImGui::SetScrollHereY(i < first_ ? 0.f : 1.f);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
          ImGui::BeginTooltip();
          ImGui::TextUnformatted(item.title.c_str());
          if (!item.english.empty() && item.english != item.title)
            ImGui::TextDisabled("%s", item.english.c_str());
          if (!item.artist.empty())
            ImGui::TextUnformatted(item.artist.c_str());
          ImGui::EndTooltip();
        }
        ImGui::TableSetColumnIndex(1);
        auto it = art_.find(item.id);
        if (it != art_.end() && it->second)
          ImGui::Image(it->second.Id(), {thumb, thumb});
        auto cell = [thumb](int column) {
          ImGui::TableSetColumnIndex(column);
          ImGui::SetCursorPosY(
              ImGui::GetCursorPosY() +
              std::floor((thumb - ImGui::GetTextLineHeight()) * .5f));
        };
        cell(2);
        if (std::find(queue_.begin(), queue_.end(), item.id) != queue_.end()) {
          ImGui::TextColored({1, .82f, .31f, 1}, "★");
          ImGui::SameLine(0, 3);
        }
        ImGui::TextUnformatted(item.title.c_str());
        cell(3);
        ImGui::TextUnformatted(item.artist.c_str());
        cell(4);
        ImGui::Text("%d", item.bpm);
        cell(5);
        ImGui::TextUnformatted(Kind(item));
        ImGui::PopID();
      }
  }
  ImGui::EndTable();
}

void Library::Details() {
  // 玩家等级独立于当前筛选和谱面。先占用这一行，再按剩余高度计算封面。
  rom_menu_internal::DrawRankProgress(scores_.Rank());
  if (!song_) {
    ImGui::TextDisabled("选择一首歌曲查看详情");
    return;
  }
  const auto& s = *song_;
  auto& style = ImGui::GetStyle();
  float width = ImGui::GetContentRegionAvail().x;
  ImGui::SeparatorText("曲目信息");
  const float room = ImGui::GetContentRegionAvail().y -
                     5 * ImGui::GetTextLineHeightWithSpacing() -
                     4 * ImGui::GetFrameHeightWithSpacing() - 18;
  float side = std::min(width, std::max(96.f, std::floor(room)));
  float origin = ImGui::GetCursorPosX();
  ImGui::SetCursorPosX(origin + std::floor((width - side) / 2));
  auto art_it = art_.find(s.id);
  if (art_it != art_.end() && art_it->second)
    ImGui::Image(art_it->second.Id(), {side, side});
  else {
    ImGui::BeginChild("##empty", {side, side}, ImGuiChildFlags_Borders);
    ImGui::TextDisabled("%s", art_it == art_.end() ? "正在读取封面" : "无封面");
    ImGui::EndChild();
  }
  ImGui::TextUnformatted(s.title.c_str());
  ImGui::SetItemTooltip("%s\n%s", s.title.c_str(), s.english.c_str());
  ImGui::TextDisabled("%s", s.artist.c_str());
  ImGui::SetItemTooltip("%s", s.artist.c_str());
  ImGui::Text("%s    %s    %d BPM    %d:%02d", catalog::Pv(s.id).c_str(),
              Kind(s), s.bpm, int(duration_) / 60, int(duration_) % 60);
  auto names = catalog::Performers(s);
  Label(names.empty() ? "无演出角色" : names);
  ImGui::Separator();
  auto selected = catalog::FindChart(song_, level_);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("难度");
  ImGui::SameLine();
  ComboWidth(ImGui::GetContentRegionAvail().x);
  std::string difficulty =
      selected ? selected->label + "    ★ " + selected->level : "无可用谱面";
  ImGui::BeginDisabled(!selected);
  if (ImGui::BeginCombo("##chart", difficulty.c_str())) {
    for (int n = 0; n < catalog::kLevelCount; ++n)
      if (auto c = catalog::FindChart(song_, n)) {
        if (ImGui::Selectable((c->label + "    ★ " + c->level).c_str(),
                              level_ == n))
          level_ = n;
        if (level_ == n)
          ImGui::SetItemDefaultFocus();
      }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();
  // ROM 开始设置同样约束 ImGui 的 G 快捷启动。恢复时仅重置影响成绩的两项。
  if (selected && !s.tutorial && (no_fail_ || rhythm_display_.modifier != 0)) {
    if (ImGui::SmallButton("恢复计分")) {
      no_fail_ = false;
      rhythm_display_.modifier = 0;
    }
    ImGui::SetItemTooltip("关闭不失败，将音符选项恢复为 NONE");
    ImGui::SameLine();
    ImGui::TextDisabled("当前不计成绩和经验");
  }
  if (auto best = scores_.Get(s.id, level_))
    ImGui::Text("最佳成绩   %s   %d   %.2f%%", best->grade.c_str(), best->score,
                best->PackedAccuracy() / 100.);
  else
    ImGui::TextDisabled("最佳成绩   暂无记录");
  const float half = std::floor((width - style.ItemSpacing.x) * .5f);
  const float action = std::floor((width - style.ItemSpacing.x * 3 - 94) / 3);
  if (CanChangeVideo()) {
    bool alternate = alternate_videos_.contains(s.id);
    if (ImGui::Checkbox("更换 PV", &alternate))
      ToggleVideo();
    ImGui::SetItemTooltip("MV 鉴赏使用此曲的替代舞台和场景动画");
  }
  if (ImGui::Button("播放 MV  (Enter)", {half, 0}))
    Launch(Mode::kMovie);
  ImGui::SameLine();
  ImGui::BeginDisabled(s.preview_length <= 0);
  if (ImGui::Button(menu_preview_ ? "停止试听  (P)" : "试听  (P)", {-1, 0}))
    TogglePreview();
  ImGui::EndDisabled();
  ImGui::BeginDisabled(!selected);
  if (ImGui::Button("节奏游戏  (G)", {half, 0}))
    Launch(Mode::kRhythm);
  ImGui::SameLine();
  if (ImGui::Button("练习  (T)", {-1, 0}))
    Launch(Mode::kPractice);
  ImGui::EndDisabled();
  ImGui::BeginDisabled(s.MusicOnly());
  if (ImGui::Button("角色", {action, 0}))
    OpenCast();
  ImGui::SetItemTooltip("F3  选择各演出位置的角色");
  ImGui::SameLine();
  if (ImGui::Button("服装", {action, 0}))
    OpenCast(true);
  ImGui::SetItemTooltip("F4  选择服装与印花");
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(s.vocal_files.empty() && s.alternate_files.empty());
  if (ImGui::Button("音轨", {action, 0}))
    ImGui::OpenPopup("tracks");
  ImGui::EndDisabled();
  if (ImGui::BeginPopup("tracks")) {
    if (ImGui::Selectable("主音轨", !tracks_.contains(s.id))) {
      resolved_track_pvs_.insert(s.id);
      if (tracks_.erase(s.id))
        SchedulePreview();
    }
    for (auto list : {&s.vocal_files, &s.alternate_files})
      for (auto& [n, path] : *list) {
        if (!catalog::AvailableFile(path))
          continue;
        const auto& labels =
            list == &s.vocal_files ? s.vocal_names : s.alternate_names;
        const auto filename = path.filename().u8string();
        auto label =
            labels.contains(n)
                ? labels.at(n)
                : std::string(reinterpret_cast<const char*>(filename.c_str()));
        // 同名音轨仍用原始表类型和槽号区分，切换 UI 语言不改变偏好的路径。
        label += (list == &s.vocal_files ? "###vocal" : "###alternate") +
                 std::to_string(n);
        if (ImGui::Selectable(label.c_str(), tracks_.contains(s.id) &&
                                                 tracks_.at(s.id) == path)) {
          if (!tracks_.contains(s.id) || tracks_.at(s.id) != path) {
            tracks_[s.id] = path;
            SchedulePreview();
          }
        }
      }
    ImGui::EndPopup();
  }
  ImGui::SameLine();
  bool queued = std::find(queue_.begin(), queue_.end(), s.id) != queue_.end();
  if (ImGui::Button(queued ? "移出歌单" : "加入歌单", {-1, 0}))
    ToggleQueue();
}

void Library::DrawImGui(Renderer& renderer) {
  auto size = ImGui::GetIO().DisplaySize;
  auto& style = ImGui::GetStyle();
  const float margin = 8.f;
  ImVec2 full{std::max(1.f, size.x - 2 * margin),
              std::max(1.f, size.y - 2 * margin)};
  if (fit_window_ || display_.x != size.x || display_.y != size.y) {
    ImGui::SetNextWindowPos({margin, margin});
    ImGui::SetNextWindowSize(full);
    display_ = size;
    fit_window_ = false;
  }
  if (focus_ || confirm_exit_)
    ImGui::SetNextWindowCollapsed(false);
  ImGui::SetNextWindowSizeConstraints(
      {std::min(790.f, full.x), std::min(470.f, full.y)}, full);
  bool open = true;
  if (ImGui::Begin("AnyDIVA - 曲库", &open,
                   ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoScrollbar)) {
    Menu(renderer.Backend());
    Toolbar();
    ImGui::Separator();
    auto space = ImGui::GetContentRegionAvail();
    float h = std::max(120.f, space.y - ImGui::GetFrameHeightWithSpacing() -
                                  style.ItemSpacing.y - 1);
    float side = std::clamp(std::floor(space.x * .295f), 296.f, 448.f);
    if (cover_grid_)
      Grid(space.x - side - style.ItemSpacing.x, h);
    else
      Table(space.x - side - style.ItemSpacing.x, h);
    ImGui::SameLine();
    if (ImGui::BeginChild("##detail", {0, h}, ImGuiChildFlags_Borders))
      Details();
    ImGui::EndChild();
    ImGui::Separator();
    if (!error.empty()) {
      if (ImGui::Button("关闭错误"))
        error.clear();
      ImGui::SameLine();
      ImGui::TextColored({1, .62f, .5f, 1}, "%s", error.c_str());
      ImGui::SetItemTooltip("%s", error.c_str());
    } else {
      ImGui::AlignTextToFramePadding();
      ImGui::Text("%d / %d 首", int(view_.size()), int(rom_.songs.size()));
      ImGui::SameLine(0, 22);
      if (ImGui::Button("游戏菜单 F7"))
        SwitchMenu();
      ImGui::SameLine();
      if (ImGui::Button(cover_grid_ ? "列表视图" : "封面网格"))
        cover_grid_ = !cover_grid_;
      if (space.x > 970) {
        ImGui::SameLine();
        ImGui::TextDisabled("F 排序    A 歌单    F11 全屏");
      }
      ImGui::SameLine(
          std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - 218));
      ImGui::Text("歌单  %d", int(queue_.size()));
      ImGui::SameLine();
      ImGui::BeginDisabled(queue_.empty());
      if (ImGui::Button("连续播放", {-1, 0}))
        BeginPlaylist();
      ImGui::EndDisabled();
    }
    Dialogs(&renderer);
  }
  ImGui::End();
  if (!open)
    Close();
  if (show_metrics_)
    ImGui::ShowMetricsWindow(&show_metrics_);
}
}  // namespace anydiva
