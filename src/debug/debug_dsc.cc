#include "debug/debug_dsc.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "resources/dsc.h"

namespace anydiva {
namespace {

constexpr const char* kFilters[] = {"全部指令",   "MV 轨道",    "场次与镜头",
                                    "演员动作",   "表情与手势", "道具",
                                    "灯光与画面", "歌词与视频", "节奏目标",
                                    "分支与结束", "物理与风场", "音效"};

// 分支标记是 DSC 内部编码，0 表示两条演出路径共用的指令。
const char* BranchName(int b) {
  return b == 1 ? "通常" : b == 2 ? "成功" : "公共";
}

// 分支未选时仍可查看指令，但不得被当前分支的光标或跳转操作选中。
const char* Route(const ChartTimeline& tl, int index) {
  const auto& c = tl.script.commands[index];
  if (!c.Enabled(tl.branch))
    return "跳过";
  if (c.Control())
    return "控制";
  return tl.routed[index] ? "轨道" : "记录";
}

// 分类依据 SteamRomLoader 的 DscDebugger.Matches。控制指令可在多个分类下出现。
bool InFilter(int filter, int op, bool routed) {
  auto any = [op](std::initializer_list<int> ops) {
    return std::find(ops.begin(), ops.end(), op) != ops.end();
  };
  switch (filter) {
    case 1:
      return routed;
    case 2:
      return any({13, 14, 31, 49, 63, 66, 81});
    case 3:
      return any(
          {2, 3, 4, 7, 8, 27, 37, 38, 44, 57, 59, 62, 64, 74, 77, 91, 96});
    case 4:
      return (op >= 18 && op <= 23) ||
             any({30, 36, 40, 41, 45, 48, 56, 75, 78, 79, 80, 87});
    case 5:
      return any({42, 47, 61, 76, 85, 101});
    case 6:
      return any({39, 51, 52, 53, 54, 55, 83, 86, 88, 90, 93, 94, 95, 97, 98,
                  99, 103, 104, 106});
    case 7:
      return any({24, 25, 34, 67, 68, 102});
    case 8:
      return any({6, 26, 28, 35, 58, 82, 84});
    case 9:
      return any({0, 25, 32, 65, 83});
    case 10:
      return any({69, 70, 71});
    case 11:
      return op == 73;
    default:
      return true;
  }
}

// 只为现代脚本展示可确认的参数名称。空字段沿用原始 pN 编号。
std::string_view ParameterNames(int op) {
  switch (op) {
    case 1:
      return "脚本时间（1/100000 秒）";
    case 2:
    case 62:
      return "演员|X|Y|Z";
    case 3:
      return "演员|角度（千分之一度）";
    case 4:
      return "演员|显示";
    case 6:
      return "类型|X（千分之一格）|Y（千分之一格）|角度（千分之一度）|距离|振幅|频率";
    case 7:
      return "演员|动作编号|混合时长（毫秒）|速度（千分比）";
    case 8:
      return "演员|动作编号";
    case 13:
    case 66:
      return "相机通道|镜头编号";
    case 14:
      return "场次编号";
    case 18:
    case 21:
    case 22:
      return "演员|动画编号|时长（毫秒）|权重";
    case 19:
      return "演员||口型编号|时长（毫秒）|权重";
    case 20:
      return "演员|左右手|手势编号|时长（毫秒）|权重";
    case 23:
      return "演员|启用|时长（毫秒）||目线权重（千分比）";
    case 24:
    case 34:
      return "歌词编号";
    case 26:
      return "难度掩码|区段模式";
    case 27:
    case 77:
    case 91:
      return "动作编号|速度（千分比）|过渡方式|起点（千分比）";
    case 28:
      return "BPM|拍数减一";
    case 31:
    case 81:
      return "时长（毫秒）|起始视点 X|起始视点 Y|起始视点 Z|起始目标 X|起始目标 Y|起始目标 Z|"
             "起始上向量 X|起始上向量 Y|起始上向量 Z|结束视点 X|结束视点 Y|结束视点 Z|"
             "结束目标 X|结束目标 Y|结束目标 Z|结束上向量 X|结束上向量 Y|结束上向量 Z|"
             "速度拐点|速度|启用跟随|跟随演员|跟随点";
    case 37:
      return "演员";
    case 38:
      return "时长（毫秒）|起始 X|起始 Z|结束 X|结束 Z|起始角度|结束角度";
    case 39:
      return "当前演员组投影开关";
    case 42:
      return "道具编号";
    case 47:
      return "演员|左右手|道具编号";
    case 49:
      return "近裁面（千分比）|视场角（千分之一度）";
    case 52:
      return "时长（毫秒）|初始透明度|结束透明度|红|绿|蓝";
    case 53:
      return "起始红|起始绿|起始蓝|结束红|结束绿|结束蓝";
    case 54:
      return "饱和度（千分比）";
    case 55:
      return "场景渐变模式（0～2）";
    case 56:
    case 90:
      return "演员|启用";
    case 57:
      return "演员|服装位置（31 为批量）|显示";
    case 58:
      return "飞行时长（毫秒）";
    case 59:
      return "演员|体型模式";
    case 61:
      return "演员|动画编号|模式|状态";
    case 63:
      return "角度（千分之一度）";
    case 64:
      return "演员|混合时长（毫秒）";
    case 65:
      return "分支（0 公共，1 通常，2 成功）";
    case 67:
      return "播放";
    case 68:
      return "显示模式";
    case 69:
      return "演员||风力系数（千分比）";
    case 73:
      return "音效编号";
    case 74:
      return "时长（毫秒）|起始 X|起始 Y|起始 Z|结束 X|结束 Y|结束 Z|起始角度|结束角度";
    case 83:
      return "时长（毫秒）|淡出颜色（1 黑，其他白）";
    case 84:
      return "目标组标志";
    case 85:
      return "演员|道具动画编号|状态";
    case 87:
      return "演员|左右手|缩放";
    case 88:
      return "X|Y|Z|光源槽位";
    case 95:
      return "启用|预设编号|帧数";
    case 96:
    case 101:
      return "演员|目标透明度（千分比）|帧数|模式";
    case 97:
      return "启用";
    case 98:
      return "取景槽位";
    case 99:
      return "模式|编号|数值";
    case 103:
    case 104:
      return "灯光预设编号";
    case 106:
      return "曝光（千分比）|伽马（千分比）";
    default:
      return {};
  }
}

// 表格和搜索复用同一格式，保留原始整数和参数顺序。
std::string Arguments(std::span<const int> args) {
  std::string out;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (i)
      out += ", ";
    out += std::to_string(args[i]);
  }
  return out;
}

// 只折叠 ASCII 大小写，中文 UTF-8 字节原样比较。
bool Contains(std::string_view text, std::string_view query) {
  auto upper = [](char c) {
    return c >= 'a' && c <= 'z' ? c - ('a' - 'A') : int(c);
  };
  return std::search(text.begin(), text.end(), query.begin(), query.end(),
                     [&](char a, char b) { return upper(a) == upper(b); }) !=
         text.end();
}

// 0x 开头按精确字节偏移匹配，接受省略前导零的输入。其他查询兼容指令名和参数。
bool Matches(const ChartTimeline& tl, int index, std::string_view query) {
  if (query.empty())
    return true;
  const auto& c = tl.script.commands[index];
  if (query.starts_with("0x") || query.starts_with("0X")) {
    int offset{};
    auto end = query.data() + query.size();
    const auto [cursor, error] =
        std::from_chars(query.data() + 2, end, offset, 16);
    return error == std::errc{} && cursor == end && offset == c.offset;
  }
  if (Contains(c.Name(), query) || Contains(c.Meaning(), query) ||
      Contains(BranchName(c.branch), query) ||
      Contains(Route(tl, index), query))
    return true;
  return query == std::to_string(c.op) ||
         Contains(Arguments(tl.script.Args(c)), query);
}

// 场次与数据镜头各自按时间有序，同刻采用最后一次写入，编辑镜头优先级由时间轴判定。
template <class Cue>
const Cue* CueAt(const std::vector<Cue>& cues, double seconds) {
  auto next =
      std::upper_bound(cues.begin(), cues.end(), seconds,
                       [](double t, const Cue& cue) { return t < cue.time; });
  return next == cues.begin() ? nullptr : &*std::prev(next);
}

// 在悬停时展开当前指令的字节偏移、参数名称和分支执行状态。
void Tooltip(const ChartTimeline& tl, int index, double stamp) {
  auto& c = tl.script.commands[index];
  ImGui::BeginTooltip();
  ImGui::Text("#%d   0x%05X   %s   %s   %s", index + 1, c.offset,
              BranchName(c.branch), Route(tl, index), c.Meaning().data());
  ImGui::Text("%d   %s   TIME %s", c.op, c.Name().data(),
              c.tick ? std::to_string(*c.tick).c_str() : "初始");
  auto args = tl.script.Args(c);
  // 旧版可能省略演员或调整参数顺序，不套用现代标签。
  auto names = tl.script.modern ? ParameterNames(c.op) : std::string_view{};
  if (!args.empty())
    ImGui::Separator();
  for (std::size_t i = 0; i < args.size(); ++i) {
    auto split = names.find('|');
    auto label = names.substr(0, split);
    if (split == std::string_view::npos)
      names = {};
    else
      names.remove_prefix(split + 1);
    if (i % 2)
      ImGui::SameLine(260);
    if (label.empty())
      ImGui::Text("p%d = %d", int(i), args[i]);
    else
      ImGui::Text("p%d  %.*s  %d", int(i), int(label.size()), label.data(),
                  args[i]);
  }
  if (stamp < 0)
    ImGui::TextDisabled("歌曲开始前的预置指令");
  if (!c.Enabled(tl.branch))
    ImGui::TextDisabled("当前分支跳过该指令");
  ImGui::EndTooltip();
}

}  // namespace

void DscInspector::Rebuild(const ChartTimeline& timeline) {
  rows_.clear();
  for (int i = 0; i < int(timeline.script.commands.size()); ++i) {
    const auto& c = timeline.script.commands[i];
    if ((!skipped_ && !c.Enabled(timeline.branch)) ||
        !InFilter(filter_, c.op, timeline.routed[i]))
      continue;
    if (Matches(timeline, i, search_))
      rows_.push_back(i);
  }
  indexed_ = true;
  anchor_ = -1;
}

void DscInspector::Draw(const ChartTimeline& timeline, double seconds,
                        bool allow_seek, double& seek_to) {
  if (!ImGui::CollapsingHeader("DSC 指令", ImGuiTreeNodeFlags_DefaultOpen))
    return;
  const auto& script = timeline.script;
  if (script.commands.empty()) {
    ImGui::TextDisabled("当前曲目没有 DSC 指令");
    return;
  }

  int branch = timeline.branch;
  int pc = script.LastAt(seconds, branch);
  ImGui::Text("%s分支    %s    %d / %d", BranchName(branch),
              script.version.c_str(), pc + 1, int(script.commands.size()));
  ImGui::TextDisabled("脚本 %.5f s    MUSIC_PLAY %.5f s",
                      seconds + timeline.music_start, timeline.music_start);
  const auto* field = CueAt(timeline.fields, seconds);
  const auto* camera = CueAt(timeline.cameras, seconds);
  const auto shot = timeline.UsesEdit(seconds, camera) ? "编辑"
                    : camera ? std::to_string(camera->index)
                             : "-";
  ImGui::Text("场次 %s    镜头 %s    %s",
              field ? std::to_string(field->index).c_str() : "-", shot.c_str(),
              seconds >= timeline.end_time ? "PV_END" : script.name.c_str());
  // 同一 TIME 最后的指令可能只是分支门控，额外展示最近实际写入演出轨道的指令。
  int cue = pc;
  while (cue >= 0 && !timeline.routed[cue])
    --cue;
  if (cue >= 0) {
    const auto& command = script.commands[cue];
    ImGui::Text("最近轨道  0x%05X   %s", command.offset, command.Name().data());
  }
  float width = ImGui::GetContentRegionAvail().x;
  ImGui::SetNextItemWidth(145.f);
  bool refresh =
      ImGui::Combo("##dscFilter", &filter_, kFilters, IM_ARRAYSIZE(kFilters));
  if (width > 310)
    ImGui::SameLine();
  ImGui::SetNextItemWidth(-1);
  refresh |= ImGui::InputTextWithHint("##dscQuery", "名称、含义、参数、0x偏移",
                                      search_, sizeof search_,
                                      ImGuiInputTextFlags_EscapeClearsAll);
  refresh |= ImGui::Checkbox("含跳过", &skipped_);
  ImGui::SameLine();
  if (ImGui::Checkbox("跟随", &follow_))
    anchor_ = -1;
  if (!indexed_ || refresh)
    Rebuild(timeline);
  if (rows_.empty()) {
    ImGui::TextDisabled("没有匹配的指令");
    return;
  }
  auto command = [&](int i) -> const DscCommand& {
    return script.commands[rows_[i]];
  };
  auto stamp = [&](int i) { return script.AudioTime(command(i), branch); };
  int last =
      int(std::upper_bound(rows_.begin(), rows_.end(), pc) - rows_.begin()) - 1;
  while (last >= 0 && !command(last).Enabled(branch))
    --last;
  int first = last, after = last + 1, count = int(rows_.size());
  if (last >= 0) {
    while (first > 0 && command(first - 1).tick == command(last).tick)
      --first;
    while (after < count && command(after).tick == command(last).tick)
      ++after;
  }
  auto can_seek = [&](int row) {
    return row >= 0 && row < count && command(row).Enabled(branch) &&
           command(row).tick && stamp(row) >= 0 &&
           stamp(row) < timeline.end_time;
  };
  auto jump = [&](const char* label, int i, int step) {
    while (i >= 0 && i < count && !can_seek(i))
      i += step;
    ImGui::BeginDisabled(!allow_seek || !can_seek(i));
    if (ImGui::Button(label) && allow_seek && can_seek(i))
      seek_to = stamp(i);
    ImGui::EndDisabled();
  };
  if (width > 365)
    ImGui::SameLine();
  jump("上一组", first - 1, -1);
  ImGui::SameLine();
  jump("下一组", after, 1);
  ImGui::TextDisabled("%d 条   %s   悬停查看参数", count,
                      allow_seek ? "点击定位" : "演奏中只读");

  float height = std::clamp(ImGui::GetContentRegionAvail().y, 194.f, 650.f);
  bool details = width >= 550;
  auto flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
               ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
               ImGuiTableFlags_BordersInnerV;
  if (!ImGui::BeginTable("##dscTable", details ? 5 : 3, flags, {0, height}))
    return;
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("歌曲秒", ImGuiTableColumnFlags_WidthFixed, 102);
  if (details)
    ImGui::TableSetupColumn("偏移", ImGuiTableColumnFlags_WidthFixed, 66);
  ImGui::TableSetupColumn("状态", ImGuiTableColumnFlags_WidthFixed, 47);
  ImGui::TableSetupColumn("指令", ImGuiTableColumnFlags_WidthStretch, 1.6f);
  if (details)
    ImGui::TableSetupColumn("参数", ImGuiTableColumnFlags_WidthStretch, 1.f);
  ImGui::TableHeadersRow();

  ImGuiListClipper clipper;
  clipper.Begin(count);
  // 回跳至首条匹配指令以前时，游标没有选中行，但跟随视图仍需回到顶部。
  const int focus = std::max(first, 0);
  const bool scroll = follow_ && focus != anchor_;
  if (scroll)
    clipper.IncludeItemByIndex(focus);
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      int index = rows_[row];
      const auto& c = command(row);
      bool enabled = c.Enabled(branch);
      bool active = enabled && row >= first && row < after;
      double time = stamp(row);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      char label[40];
      if (c.tick)
        std::snprintf(label, sizeof label, "%.5f", time);
      else
        std::snprintf(label, sizeof label, "初始");
      ImGui::PushID(index);
      if (!enabled)
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
      if (ImGui::Selectable(label, active,
                            ImGuiSelectableFlags_SpanAllColumns) &&
          allow_seek && can_seek(row))
        seek_to = time;
      if (scroll && row == focus)
        ImGui::SetScrollHereY(.3f);
      bool hovered = ImGui::IsItemHovered();
      if (details) {
        ImGui::TableNextColumn();
        ImGui::Text("%05X", c.offset);
      }
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(Route(timeline, index));
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(c.Name().data());
      if (details) {
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(Arguments(script.Args(c)).c_str());
      }
      if (!enabled)
        ImGui::PopStyleColor();
      if (hovered)
        Tooltip(timeline, index, time);
      ImGui::PopID();
    }
  }
  anchor_ = focus;
  ImGui::EndTable();
}

}  // namespace anydiva
