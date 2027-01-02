#include <algorithm>
#include <cmath>
#include <utility>

#include "menu/catalog_table.h"
#include "menu/library.h"
#include "menu/library_catalog.h"
#include "menu/rom_menu_art.h"

namespace anydiva {
namespace {
constexpr const char* kCategories[]{"全部类型", "3D MV", "视频",
                                    "2D",       "歌单",  "收藏"};
using catalog::Kind;
using catalog::kOrders;
static_assert(std::size(kCategories) == catalog::kCategoryCount);
constexpr int kSortCount = int(std::size(kOrders));
constexpr int kFilterCount = int(std::size(kCastFilters));

// 翻页键、滚轮、纹理预取和卡片绘制共用页容量，末页允许不足一行。
constexpr int kGridColumns = 4;
constexpr int kGridRows = 2;
constexpr int kPageSize = kGridColumns * kGridRows;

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
    case SDLK_V:
      MenuOperation("se_ft_music_selector_enter_01");
      Launch(Mode::kMovie);
      break;
    case SDLK_G:
      MenuOperation("se_ft_music_selector_enter_01");
      Launch(Mode::kRhythm);
      break;
    case SDLK_T:
      MenuOperation("se_ft_music_selector_enter_01");
      Launch(Mode::kPractice);
      break;
    case SDLK_P:
      TogglePreview();
      break;
    case SDLK_A:
      ToggleQueue();
      break;
    case SDLK_F1:
      ToggleFavorite();
      break;
    case SDLK_F:
      sort_ = (sort_ + 1) % kSortCount;
      descending_ = false;
      sort_pending_ = true;
      Refresh();
      break;
    case SDLK_Q:
    case SDLK_E:
      filter_ =
          (filter_ + (key == SDLK_E ? 1 : kFilterCount - 1)) % kFilterCount;
      Refresh();
      break;
    case SDLK_F2:
      toon_ = !toon_;
      break;
    case SDLK_F5:
      OpenGallery(Gallery::Page::kTheater);
      break;
    case SDLK_O:
    case SDLK_SPACE:  // 菜单上下文的手柄 Start，Y 已用于快速练习。
      show_settings_ = true;
      break;
  }
}

void Library::Menu(const char* renderer) {
  if (!ImGui::BeginMenuBar())
    return;
  if (ImGui::BeginMenu("文件")) {
    if (opts_.pick_directory && ImGui::MenuItem("选择游戏目录"))
      opts_.pick_directory();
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
    if (open_assignment_ && ImGui::MenuItem("输入与手柄设置", "Ctrl+F3"))
      open_assignment_(false);
    if (opts_.touch_scale > 0 &&
        ImGui::MenuItem("虚拟手柄振动", nullptr, &rhythm_display_.touch_vibration,
                        bool(opts_.touch_feedback))) {
      if (rhythm_display_.touch_vibration)
        opts_.touch_feedback();
      if (save_options_)
        save_options_();
    }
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
  const float scale = std::max(1.f, opts_.touch_scale);
  const bool wide = width > 980 * scale;
  const float combo = (wide ? 144.f : 116.f) * scale;
  const float action = (wide ? 112.f : 86.f) * scale;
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
  covers_.Load(wanted, opts_.check);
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
      if (!opts_.touch_scale && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s\n%s", entry.title.c_str(), entry.artist.c_str());
      auto draw = ImGui::GetWindowDrawList();
      draw->PushClipRect(pos, {pos.x + w, pos.y + h}, true);
      ImVec2 start{pos.x + (w - side) * .5f, pos.y + 4};
      if (auto cover = covers_.Get(entry.id).value_or(0))
        draw->AddImage(cover, start, {start.x + side, start.y + side});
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

void Library::ScrollTable(float scale) {
  auto& io = ImGui::GetIO();
  const float dt = std::clamp(io.DeltaTime, .001f, .05f);
  if (ImGui::IsMouseClicked(0)) {
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() -
                        ImGui::GetStyle().ScrollbarSize;
    tracking_table_ = ImGui::IsWindowHovered() && io.MousePos.x < right &&
                      io.MousePos.y >= ImGui::GetCursorScreenPos().y;
    dragging_table_ = false;
    table_velocity_ = 0;
  }
  if (reveal_ || io.MouseWheel)
    table_velocity_ = 0;
  if (tracking_table_) {
    dragging_table_ |= io.MouseDragMaxDistanceSqr[0] > 64 * scale * scale;
    if (!ImGui::IsMouseDown(0)) {
      tracking_table_ = false;
    } else if (dragging_table_) {
      ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
      table_velocity_ = table_velocity_ * .55f - io.MouseDelta.y / dt * .45f;
    }
  } else if (std::abs(table_velocity_) > 10 * scale) {
    ImGui::SetScrollY(ImGui::GetScrollY() + table_velocity_ * dt);
    table_velocity_ *= std::exp(-6 * dt);
  }
}

void Library::Table(float width, float height) {
  const bool touch = opts_.touch_scale > 0;
  catalog::SongTable table(width, height, std::max(1.f, opts_.touch_scale),
                           !touch);
  if (!table.Begin())
    return;
  if (table.Headers(sort_, descending_, sort_pending_))
    Refresh();
  if (touch)
    ScrollTable(opts_.touch_scale);
  if (view_.empty()) {
    table.Empty();
  } else {
    first_ = std::max(0, int(ImGui::GetScrollY() / table.row));
    const int rows =
        std::max(1, int((height - ImGui::GetFrameHeight()) / table.row));
    // 滚轮改变选曲，拖动原生滚动条仅浏览列表，不修改当前选择。
    auto wheel = ImGui::GetIO().MouseWheel;
    if (wheel && ImGui::IsWindowHovered() && !ImGui::GetIO().KeyCtrl)
      Select(index_ - (wheel > 0 ? 1 : -1) * std::max(1, int(std::abs(wheel))));
    VisibleCovers(rows + 3);
    bool follow = std::exchange(reveal_, false);
    ImGuiListClipper clip;
    clip.Begin(int(view_.size()), table.row);
    if (follow)
      clip.IncludeItemByIndex(index_);
    while (clip.Step())
      for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
        const auto& item = *view_[i];
        const auto cover = covers_.Get(item.id).value_or(0);
        const bool queued =
            std::find(queue_.begin(), queue_.end(), item.id) != queue_.end();
        float reveal = -1;
        if (follow && i == index_ && (i < first_ || i >= first_ + rows))
          reveal = i < first_ ? 0.f : 1.f;
        if (table.Row(item, index_ == i, queued, cover, reveal) &&
            !dragging_table_) {
          // 触摸等第二次松手再启动，避免将双击后的拖动误判成播放。
          const bool play =
              touch ? i == index_ && ImGui::IsMouseReleased(0) &&
                          ImGui::GetIO().MouseClickedLastCount[0] == 2
                    : ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
          Select(i);
          if (play)
            Launch(Mode::kMovie);
        }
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
  const auto selected = catalog::FindChart(song_, level_);
  const bool unranked =
      selected && !s.tutorial && (no_fail_ || rhythm_display_.modifier != 0);
  const bool alternate_video = CanChangeVideo();
  const float room =
      ImGui::GetContentRegionAvail().y -
      (5 + unranked) * ImGui::GetTextLineHeightWithSpacing() -
      (4 + alternate_video) * ImGui::GetFrameHeightWithSpacing() -
      2 * style.ItemSpacing.y - 10;
  float side = std::min(width, std::max(96.f, std::floor(room)));
  float origin = ImGui::GetCursorPosX();
  ImGui::SetCursorPosX(origin + std::floor((width - side) / 2));
  const auto cover = covers_.Get(s.id);
  if (cover && *cover)
    ImGui::Image(*cover, {side, side});
  else {
    ImGui::BeginChild("##empty", {side, side}, ImGuiChildFlags_Borders);
    ImGui::TextDisabled("%s", cover ? "无封面" : "正在读取封面");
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
  if (unranked) {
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
  const float playlist = ImGui::CalcTextSize("加入歌单").x + 2 * style.FramePadding.x;
  const float action =
      std::floor((width - style.ItemSpacing.x * 3 - playlist) / 3);
  if (alternate_video) {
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

void Library::DrawImGui(Renderer* renderer) {
  const auto* viewport = ImGui::GetMainViewport();
  auto& style = ImGui::GetStyle();
  const bool touch = opts_.touch_scale > 0;
  const float scale = std::max(1.f, opts_.touch_scale);
  // 横屏软键盘展开时优先保留搜索框和筛选结果。
  const bool compact = touch && viewport->Size.y < 210 * scale;
  // 始终铺满 ImGui 逻辑视口，窗口化、Retina 和横屏软键盘共用同一套坐标。
  ImGui::SetNextWindowPos(viewport->Pos);
  ImGui::SetNextWindowSize(viewport->Size);
  ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                           ImGuiWindowFlags_NoMove |
                           ImGuiWindowFlags_NoSavedSettings |
                           ImGuiWindowFlags_NoBringToFrontOnFocus;
  if (!compact)
    flags |= ImGuiWindowFlags_MenuBar;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  const bool visible = ImGui::Begin("AnyDIVA - 曲库", nullptr, flags);
  ImGui::PopStyleVar(2);
  if (visible) {
    if (!compact)
      Menu(renderer ? renderer->Backend() : "");
    Toolbar();
    ImGui::Separator();
    auto space = ImGui::GetContentRegionAvail();
    const float footer =
        compact ? 0
                : ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y + 1;
    const float h = std::max(1.f, space.y - footer);
    // 列表和封面网格共用右侧栏。只有软键盘压缩视口时才暂时让出空间。
    const float side =
        std::clamp(std::floor(space.x * .295f), 296 * scale, 448 * scale);
    const float width =
        compact ? space.x : space.x - side - style.ItemSpacing.x;
    if (cover_grid_ && !compact)
      Grid(width, h);
    else
      Table(width, h);
    if (!compact) {
      ImGui::SameLine();
      if (ImGui::BeginChild("##detail", {0, h}, ImGuiChildFlags_Borders))
        Details();
      ImGui::EndChild();
      ImGui::Separator();
    }
    if (!compact && !error.empty()) {
      if (ImGui::Button("关闭错误"))
        error.clear();
      ImGui::SameLine();
      ImGui::TextColored({1, .62f, .5f, 1}, "%s", error.c_str());
      ImGui::SetItemTooltip("%s", error.c_str());
    } else if (!compact) {
      ImGui::AlignTextToFramePadding();
      ImGui::Text("%d / %d 首", int(view_.size()), int(rom_.songs.size()));
      ImGui::SameLine(0, 22 * scale);
      if (ImGui::Button("游戏菜单 F7"))
        SwitchMenu();
      ImGui::SameLine();
      if (ImGui::Button(cover_grid_ ? "列表视图" : "封面网格"))
        cover_grid_ = !cover_grid_;
      if (!touch && space.x > 970) {
        ImGui::SameLine();
        ImGui::TextDisabled("F 排序    A 歌单    F11 全屏");
      }
      ImGui::SameLine(std::max(ImGui::GetCursorPosX(),
                               ImGui::GetWindowWidth() - 218 * scale));
      ImGui::Text("歌单  %d", int(queue_.size()));
      ImGui::SameLine();
      ImGui::BeginDisabled(queue_.empty());
      if (ImGui::Button("连续播放", {-1, 0}))
        BeginPlaylist();
      ImGui::EndDisabled();
    }
    Dialogs(renderer);
  }
  ImGui::End();
  if (show_metrics_)
    ImGui::ShowMetricsWindow(&show_metrics_);
}
}  // namespace anydiva
