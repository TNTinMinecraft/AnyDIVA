#ifndef ANYDIVA_SRC_MENU_CATALOG_TABLE_H_
#define ANYDIVA_SRC_MENU_CATALOG_TABLE_H_

#include <algorithm>
#include <cmath>

#include <imgui_internal.h>  // 保持快捷键排序与 ImGui 表头方向一致。

#include "menu/library_catalog.h"

namespace anydiva::catalog {
inline constexpr const char* kOrders[]{"编号", "曲名", "作者", "BPM"};

// 带视频图层的 3D MV 仍按实时场景分类。
inline const char* Kind(const Song& song) {
  return !song.MusicOnly() ? "3D MV" : song.HasMovie() ? "VIDEO" : "2D";
}

// 两种布局保留相同的列索引和排序 ID。调用方负责筛选、裁剪和处理选曲。
class SongTable {
  const float width_, height_, scale_;
  const bool touch_, compact_;
  const float content_;

  void Cell(int column, int lines = 1) const {
    ImGui::TableSetColumnIndex(column);
    ImGui::SetCursorPosY(
        ImGui::GetCursorPosY() +
        std::floor((content_ - lines * ImGui::GetTextLineHeight()) * .5f));
  }

 public:
  const float row;

  SongTable(float width, float height, float scale, bool desktop)
      : width_(width),
        height_(height),
        scale_(scale),
        touch_(!desktop),
        compact_(touch_ && width < 500 * scale),
        content_(desktop
                     ? ImGui::GetFrameHeight() + 4
                     : std::max((compact_ ? 2 : 1) * ImGui::GetTextLineHeight(),
                                std::round(44 * scale) -
                                    2 * ImGui::GetStyle().CellPadding.y)),
        row(content_ + 2 * ImGui::GetStyle().CellPadding.y) {}

  bool Begin() const {
    constexpr auto flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                           ImGuiTableFlags_Sortable | ImGuiTableFlags_RowBg |
                           ImGuiTableFlags_Borders |
                           ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("##songs", 6, flags, {width_, height_}))
      return false;
    constexpr auto fixed = ImGuiTableColumnFlags_WidthFixed;
    constexpr auto stretch = ImGuiTableColumnFlags_WidthStretch;
    constexpr auto hidden = ImGuiTableColumnFlags_Disabled;
    const auto extra = compact_ ? hidden : ImGuiTableColumnFlags_None;
    const bool narrow = width_ < 675 * scale_;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(kOrders[0],
                            fixed | ImGuiTableColumnFlags_DefaultSort,
                            (narrow ? 60.f : 74.f) * scale_, 0);
    ImGui::TableSetupColumn(
        "##cover",
        fixed | ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_NoResize,
        content_);
    ImGui::TableSetupColumn(kOrders[1], stretch, 1.6f, 1);
    ImGui::TableSetupColumn(kOrders[2], stretch | extra, 1.f, 2);
    ImGui::TableSetupColumn(kOrders[3], fixed, (narrow ? 52.f : 64.f) * scale_,
                            3);
    ImGui::TableSetupColumn("类型",
                            fixed | ImGuiTableColumnFlags_NoSort | extra,
                            (narrow ? 58.f : 80.f) * scale_);
    return true;
  }

  bool Headers(int& sort, bool& descending, bool& pending) const {
    if (pending) {
      constexpr int columns[]{0, 2, 3, 4};
      ImGui::TableSetColumnSortDirection(columns[sort],
                                         descending
                                             ? ImGuiSortDirection_Descending
                                             : ImGuiSortDirection_Ascending,
                                         false);
      pending = false;
    }
    ImGui::TableHeadersRow();
    auto* specs = ImGui::TableGetSortSpecs();
    if (!specs || !specs->SpecsDirty || !specs->SpecsCount)
      return false;
    specs->SpecsDirty = false;
    const auto& column = specs->Specs[0];
    const bool reverse = column.SortDirection == ImGuiSortDirection_Descending;
    if (sort == int(column.ColumnUserID) && descending == reverse)
      return false;
    sort = int(column.ColumnUserID);
    descending = reverse;
    return true;
  }

  void Empty() const {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(2);
    ImGui::TextDisabled("没有匹配的歌曲");
  }

  bool Row(const Song& song, bool selected, bool queued = false,
           ImTextureID cover = 0, float reveal = -1.f) const {
    ImGui::TableNextRow(0, row);
    ImGui::PushID(song.id);
    ImGui::TableSetColumnIndex(0);
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, {0, .5f});
    const auto flags = ImGuiSelectableFlags_SpanAllColumns |
                       (touch_ ? ImGuiSelectableFlags_None
                               : ImGuiSelectableFlags_AllowDoubleClick);
    const bool pressed =
        ImGui::Selectable(Pv(song.id).c_str(), selected, flags, {0, content_});
    ImGui::PopStyleVar();
    if (reveal >= 0)
      ImGui::SetScrollHereY(reveal);
    if (!touch_ && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
      ImGui::BeginTooltip();
      ImGui::TextUnformatted(song.title.c_str());
      if (!song.english.empty() && song.english != song.title)
        ImGui::TextDisabled("%s", song.english.c_str());
      if (!song.artist.empty())
        ImGui::TextUnformatted(song.artist.c_str());
      ImGui::EndTooltip();
    }
    ImGui::TableSetColumnIndex(1);
    if (cover)
      ImGui::Image(cover, {content_, content_});
    Cell(2, compact_ ? 2 : 1);
    if (queued) {
      ImGui::TextColored({1, .82f, .31f, 1}, "★");
      ImGui::SameLine(0, 3);
    }
    const float title_y = ImGui::GetCursorPosY();
    ImGui::TextUnformatted(song.title.c_str());
    if (compact_) {
      ImGui::SetCursorPosY(title_y + ImGui::GetTextLineHeight());
      ImGui::TextDisabled("%s", song.artist.c_str());
    } else {
      Cell(3);
      ImGui::TextUnformatted(song.artist.c_str());
    }
    Cell(4);
    ImGui::Text("%d", song.bpm);
    if (!compact_) {
      Cell(5);
      ImGui::TextUnformatted(Kind(song));
    }
    ImGui::PopID();
    return pressed;
  }
};
}  // namespace anydiva::catalog
#endif  // ANYDIVA_SRC_MENU_CATALOG_TABLE_H_
