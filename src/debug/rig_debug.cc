#include "debug/rig_debug.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <numbers>

#include <imgui.h>

#include "actors/assets.h"

namespace anydiva {
namespace {
using namespace rig;

constexpr ImU32 kLiveColor = IM_COL32(48, 236, 239, 255),
                kReplayColor = IM_COL32(255, 170, 72, 255);
constexpr ImU32 kClothColor = IM_COL32(190, 138, 255, 215),
                kBodyColor = IM_COL32(255, 101, 202, 190);
constexpr ImU32 kStageColor = IM_COL32(255, 205, 100, 200),
                kHitColor = IM_COL32(255, 80, 80, 255);
constexpr ImU32 kWhite = IM_COL32_WHITE;

// 估算后一控件是否能够同行显示，窄窗口自动换行。
void NextTo(float width) {
  if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
    ImGui::SameLine();
}

// 在关节检查表中按 X、Y、Z 写入一行位置或基向量。
void VectorRow(const char* key, Vec value) {
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  ImGui::TextUnformatted(key);
  for (float f : {value.x, value.y, value.z}) {
    ImGui::TableNextColumn();
    ImGui::Text("% .4f", f);
  }
}

// 从 ROM 借用的骨名视图不要求以零结尾，限制输出长度。
void JointName(char* text, std::size_t capacity, const RigFrame& frame, int i) {
  auto name = frame.names[i];
  std::snprintf(text, capacity, "%03d   %.*s", i, int(name.size()),
                name.data());
}

// 顶层展示当前主动作，展开时再列出参与混合的其他动作。
void Layers(const RigFrame& frame) {
  if (frame.layers.empty())
    return;
  auto& clip = frame.layers.front();
  ImGui::TextWrapped("P%d  %.*s   %s   %.2f / %d 帧", frame.slot + 1,
                     int(frame.outfit.size()), frame.outfit.data(),
                     clip.name.c_str(), clip.frame,
                     std::max(0, clip.frames - 1));
  if (frame.instrument) {
    const auto& item = *frame.instrument;
    ImGui::Text("乐器请求 %d  倍率 %.3f  当前 %d  %s", item.requested,
                item.rate, item.selected,
                !item.enabled  ? "停用"
                : item.visible ? "显示"
                               : "隐藏");
  }
  if (frame.layers.size() > 1 && ImGui::TreeNode("动作混合层")) {
    for (auto& l : frame.layers)
      ImGui::TextWrapped("%s  #%d   %.2f 帧   权重 %.3f", l.name.c_str(),
                         l.motion_id, l.frame, l.weight);
    ImGui::TreePop();
  }
}

// 61 的可见位独立于启用开关，节点本身也可能隐藏。停用时保留末帧，不显示旧起点。
void ItemClocks(const RigFrame& frame) {
  if (frame.item_clocks.empty() ||
      !ImGui::TreeNodeEx("道具动画 61", ImGuiTreeNodeFlags_DefaultOpen))
    return;
  for (const auto& item : frame.item_clocks) {
    const auto& state = item.state;
    ImGui::TextWrapped("槽 %d  键 %d  UID %d  %s  可见位 %d", frame.slot,
                       item.key, item.uid, state.enabled ? "启用" : "停用",
                       int(state.visible));
    char limit[24] = "无", origin[24] = "无";
    if (state.limit >= 0)
      std::snprintf(limit, sizeof(limit), "%.0f", state.limit);
    if (state.enabled)
      std::snprintf(origin, sizeof(origin), "%.6f s", state.origin);
    ImGui::TextWrapped("帧 %.3f  上限 %s  起点 %s", state.frame, limit, origin);
  }
  ImGui::TreePop();
}

struct Projection {
  ImDrawList& draw;
  const float* vp;
  float x, y, w, h;
  bool homogeneous_depth;

  // 保持齐次坐标直到线段裁剪结束，处理端点经过镜头背后的近距离特写。
  struct Clip {
    float x, y, z, w;

    bool Finite() const {
      return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) &&
             std::isfinite(w);
    }
  };

  // 世界坐标按列主序矩阵变换，含透视除法所需的 w。
  Clip ClipPoint(Vec p) const {
    auto row = [&](int i) {
      return vp[i] * p.x + vp[i + 4] * p.y + vp[i + 8] * p.z + vp[i + 12];
    };
    return {row(0), row(1), row(2), row(3)};
  }

  // 屏幕坐标 y 朝下，图像在输出视口内居中，不含两侧黑边。
  ImVec2 Pixel(const Clip& p) const {
    return {x + (1 + p.x / p.w) * w * .5f, y + (1 - p.y / p.w) * h * .5f};
  }

  // 与 Renderer 的反向深度投影一致，远平面在 OpenGL 为 -w，在 D3D 和 Vulkan 为 0。
  float FarDistance(const Clip& p) const {
    return homogeneous_depth ? p.w + p.z : p.z;
  }

  // 标签与点只在可见区域提交，复用线框的深度边界。
  bool Project(Vec p, ImVec2& out) const {
    const auto q = ClipPoint(p);
    if (!q.Finite() || q.w <= .0001f || std::abs(q.x) > q.w ||
        std::abs(q.y) > q.w || FarDistance(q) < 0 || q.z > q.w)
      return false;
    out = Pixel(q);
    return true;
  }

  // 将线段限制在每个可见半空间。只丢弃完全在视锥外的段，不让发束或网格在近裁面整段消失。
  void Line(Vec a, Vec b, ImU32 color, float thickness = 1) const {
    const auto p = ClipPoint(a), q = ClipPoint(b);
    if (!p.Finite() || !q.Finite())
      return;
    float entry = 0, exit = 1;
    auto clip = [&](float left, float right) {
      if (left >= 0 && right >= 0)
        return true;
      if (left < 0 && right < 0)
        return false;
      const float hit = left / (left - right);
      if (left < 0)
        entry = std::max(entry, hit);
      else
        exit = std::min(exit, hit);
      return entry < exit;
    };
    if (!clip(p.w - .0001f, q.w - .0001f) || !clip(p.w + p.x, q.w + q.x) ||
        !clip(p.w - p.x, q.w - q.x) || !clip(p.w + p.y, q.w + q.y) ||
        !clip(p.w - p.y, q.w - q.y) || !clip(FarDistance(p), FarDistance(q)) ||
        !clip(p.w - p.z, q.w - q.z))
      return;
    auto sample = [&](float t) {
      return Clip{std::lerp(p.x, q.x, t), std::lerp(p.y, q.y, t),
                  std::lerp(p.z, q.z, t), std::lerp(p.w, q.w, t)};
    };
    const auto start = sample(entry), finish = sample(exit);
    if (start.w > 0 && finish.w > 0)
      draw.AddLine(Pixel(start), Pixel(finish), color, thickness);
  }

  // 关节和接触点的半径按屏幕像素给出。
  void Dot(Vec a, ImU32 color, float radius) const {
    ImVec2 p;
    if (Project(a, p))
      draw.AddCircleFilled(p, radius, color, 8);
  }

  // 骨名允许截取自原始字符串，不依赖结尾空字符。
  void Label(ImVec2 p, std::string_view text) const {
    if (text.empty())
      return;
    const auto end = text.data() + text.size();
    draw.AddText({p.x + 1, p.y + 1}, IM_COL32_BLACK, text.data(), end);
    draw.AddText(p, kWhite, text.data(), end);
  }

  // 两个轴向半径确定椭圆，胶囊端帽只画半圈。
  void Ring(Vec center, Vec a, Vec b, ImU32 color, bool half = false) const {
    Vec last = center + a;
    for (int i = 1; i <= (half ? 8 : 16); ++i) {
      float t = std::numbers::pi_v<float> * i / 8;
      Vec next = center + a * std::cos(t) + b * std::sin(t);
      Line(last, next, color);
      last = next;
    }
  }

  // 类型及几何参数与 physics_collision.h 的 Collider 保持一致。
  void Wire(const PhysicsReport::Shape& s) const {
    auto color = s.stage ? kStageColor : kBodyColor;
    Vec a = s.a, b = s.b;
    if (s.type == 5) {
      Vec corners[8];
      for (int i = 0; i < 8; ++i) {
        corners[i] = a + Vec{i & 1 ? b.x : 0, i & 2 ? b.y : 0, i & 4 ? b.z : 0};
        for (int mask : {1, 2, 4})
          if (mask & i)
            Line(corners[i], corners[i - mask], color);
      }
      return;
    }
    Vec axis =
        s.type == 1 ? Vec{0, 1, 0} : Unit(s.type == 3 ? b : b - a, {0, 1, 0});
    Vec u =
        Unit(Cross(axis, std::abs(axis.y) < .9f ? Vec{0, 1, 0} : Vec{1, 0, 0}));
    Vec v = Cross(axis, u);
    if (s.type == 3) {
      Line(a - u, a + u, color);
      Line(a - v, a + v, color);
      Line(a, a + axis * .25f, color);
      return;
    }
    float r = s.radius;
    if (r <= 0)
      return;
    u *= r;
    v *= r;
    if (s.type == 2) {
      Ring(a, u, v, color);
      Ring(b, u, v, color);
      for (auto side : {u, v}) {
        Line(a + side, b + side, color);
        Line(a - side, b - side, color);
        Ring(a, side, -axis * r, color, true);
        Ring(b, side, axis * r, color, true);
      }
    } else if (s.type == 1 || s.type == 4) {
      Vec center = s.type == 1 ? a : (a + b) * .5f;
      Vec major = axis * std::sqrt(r * r + Length2(center - a));
      Ring(center, u, v, color);
      Ring(center, major, u, color);
      Ring(center, major, v, color);
    }
  }
};

// CLS 的横纵边和闭合缝合线仅绘制一次，首行白点表示固定根。
void DrawSheets(const Projection& screen, const PhysicsReport& info) {
  for (const auto& s : info.sheets) {
    auto color = s.recorded ? kReplayColor : kClothColor;
    for (int i = 0; i < s.width * s.height; ++i) {
      int j = s.start + i;
      auto p = info.points[j];
      if (i >= s.width)
        screen.Line(p, info.points[j - s.width], color);
      if (i % s.width)
        screen.Line(p, info.points[j - 1], color);
      else if (s.seam && s.width > 2)
        screen.Line(p, info.points[j + s.width - 1], color);
      if (i < s.width)
        screen.Dot(p, kWhite, 1.8f);
    }
  }
}

// 实时链与预计算链分色显示，单独开启接触点时不强制显示整条链。
void DrawStrands(const Projection& screen, const PhysicsReport& info, bool hair,
                 bool trim, bool contacts) {
  for (const auto& c : info.strands) {
    bool marked = c.hair ? hair : trim;
    if (!marked && !contacts)
      continue;
    for (int i = 0; i < c.count; ++i) {
      const auto& link = info.links[c.start + i];
      if (marked) {
        screen.Line(link.a, link.b, c.recorded ? kReplayColor : kLiveColor,
                    1.7f);
        if (!i)
          screen.Dot(link.a, kWhite, 2.5f);
      }
      if (contacts && link.contact)
        screen.Dot(link.b, kHitColor, 3);
    }
  }
}

// 骨架顺序来自 201 节点 ROM 层次表，编号范围分别对应面部、手指和身体。
void DrawJoints(const Projection& screen, const RigFrame& frame, bool body,
                bool fingers, bool face, bool names) {
  for (int i = 0; i < int(frame.world.size()); ++i) {
    bool expression = i >= 15 && i <= 101;
    bool digit = (i >= 111 && i <= 130) || (i >= 147 && i <= 166);
    bool marked = expression ? face : digit ? fingers : body;
    bool label =
        names && (i == 0 || i == 13 || i == 107 || i == 108 || i == 110 ||
                  i == 143 || i == 144 || i == 146 || i == 182 || i == 189);
    if (!marked && !label)
      continue;
    Vec p = Pos(frame.world[i]);
    ImU32 color = expression ? IM_COL32(255, 128, 251, 255)
                  : digit    ? IM_COL32(255, 232, 77, 255)
                             : IM_COL32(130, 255, 101, 255);
    if (marked && frame.parents[i] >= 0) {
      Vec parent = Pos(frame.world[frame.parents[i]]);
      screen.Line(p, parent, IM_COL32(0, 0, 0, 205), 3);
      screen.Line(p, parent, color, 1.5f);
    }
    if (marked)
      screen.Dot(p, color, expression || digit ? 1.7f : 2.6f);
    ImVec2 anchor;
    if (label && screen.Project(p, anchor))
      screen.Label({anchor.x + 5, anchor.y - 5}, frame.names[i]);
  }
}

// 红十字标出动作指定的末端位置，连线长度展示 IK 解算偏差。
void DrawGoals(const Projection& screen, const RigFrame& frame) {
  for (auto& goal : frame.goals) {
    screen.Line(Pos(frame.world[goal.tip]), goal.world, kHitColor, 2);
    ImVec2 p;
    if (screen.Project(goal.world, p)) {
      screen.draw.AddLine({p.x - 6, p.y}, {p.x + 6, p.y}, kHitColor, 2);
      screen.draw.AddLine({p.x, p.y - 6}, {p.x, p.y + 6}, kHitColor, 2);
    }
  }
}

// 轴长按角色模型的米制单位输入，屏幕投影随镜头远近缩放。
void DrawAxes(const Projection& screen, const RigFrame& frame, int node,
              float axis_length) {
  const auto& joint = frame.world[node];
  Vec p = Pos(joint);
  screen.Line(p, TransformPoint(joint, {axis_length, 0, 0}),
              IM_COL32(255, 64, 64, 255), 3);
  screen.Line(p, TransformPoint(joint, {0, axis_length, 0}),
              IM_COL32(64, 255, 64, 255), 3);
  screen.Line(p, TransformPoint(joint, {0, 0, axis_length}),
              IM_COL32(80, 136, 255, 255), 3);
  ImVec2 q;
  if (screen.Project(p, q)) {
    screen.draw.AddCircle(q, 6, kWhite, 16, 2);
    char text[256];
    std::snprintf(text, sizeof(text), "P%d %.*s", frame.slot + 1,
                  int(frame.names[node].size()), frame.names[node].data());
    screen.Label({q.x + 8, q.y + 5}, text);
  }
}
}  // namespace

bool RigDebug::Enabled() const {
  return body_ || fingers_ || face_ || names_ || targets_ || axes_ || hair_ ||
         trim_ || cloth_ || bodies_ || stage_ || contacts_;
}

void RigDebug::SetPreset(bool on) {
  body_ = targets_ = axes_ = hair_ = trim_ = cloth_ = on;
  fingers_ = face_ = names_ = all_ = bodies_ = stage_ = contacts_ = false;
}

bool RigDebug::Select(const Actors& actors, bool with_physics) {
  auto mask = actors.VisibleSlots();
  if (!mask) {
    ImGui::TextDisabled("等待可见角色的姿态");
    return false;
  }
  if (!(mask & (1u << slot_)))
    slot_ = std::countr_zero(mask);
  bool first = true;
  for (int i = 0; i < 6; ++i)
    if (mask & (1u << i)) {
      char id[] = {'P', char('1' + i), 0};
      if (!first)
        NextTo(50);
      ImGui::RadioButton(id, &slot_, i);
      first = false;
    }
  NextTo(150);
  ImGui::Checkbox("叠加所有角色", &all_);
  if (!actors.Inspect(slot_, frame_, with_physics))
    return false;
  Layers(frame_);
  return true;
}

void RigDebug::Skeleton(const Actors& actors) {
  ImGui::SeparatorText("骨架投影");
  ImGui::Checkbox("躯干与四肢", &body_);
  NextTo(75);
  ImGui::Checkbox("手指", &fingers_);
  NextTo(75);
  ImGui::Checkbox("面部", &face_);
  NextTo(115);
  ImGui::Checkbox("主要骨名", &names_);
  ImGui::Checkbox("IK 目标和误差线", &targets_);
  NextTo(152);
  ImGui::Checkbox("局部坐标轴", &axes_);
  if (axes_) {
    ImGui::SetNextItemWidth(
        std::min(200.f, ImGui::GetContentRegionAvail().x * .6f));
    ImGui::SliderFloat("轴长 (m)", &axis_length_, .01f, .3f, "%.2f",
                       ImGuiSliderFlags_AlwaysClamp);
  }
  if (ImGui::Button("骨架与物理预设"))
    SetPreset(true);
  NextTo(148);
  if (ImGui::Button("关闭角色叠加"))
    SetPreset(false);
  ImGui::SeparatorText("关节检查");
  ImGui::PushID("skeleton");
  bool sampled = Select(actors, false);
  ImGui::PopID();
  if (!sampled)
    return;
  ItemClocks(frame_);
  char text[256];
  JointName(text, sizeof(text), frame_, node_);
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##joint", text, ImGuiComboFlags_HeightLarge)) {
    for (int i = 0; i < int(frame_.names.size()); ++i) {
      JointName(text, sizeof(text), frame_, i);
      if (ImGui::Selectable(text, node_ == i)) {
        node_ = i;
        axes_ = true;
      }
      if (node_ == i)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  auto choose = [&](const char* title, int index) {
    if (ImGui::SmallButton(title)) {
      node_ = index;
      axes_ = true;
    }
  };
  choose("左腕", 110);
  NextTo(52);
  choose("右腕", 146);
  NextTo(36);
  choose("头", 13);
  NextTo(52);
  choose("左踝", 182);
  NextTo(52);
  choose("右踝", 189);
  if (frame_.parents[node_] >= 0) {
    NextTo(52);
    choose("上溯", frame_.parents[node_]);
  }
  int parent = frame_.parents[node_];
  if (parent >= 0) {
    JointName(text, sizeof(text), frame_, parent);
    ImGui::TextWrapped("父关节   %s", text);
  } else
    ImGui::TextDisabled("根关节");
  const auto& m = frame_.world[node_];
  if (ImGui::BeginTable(
          "##basis", 4,
          ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg)) {
    for (auto s : {"关节", "X", "Y", "Z"})
      ImGui::TableSetupColumn(s);
    ImGui::TableHeadersRow();
    VectorRow("世界 (m)", Pos(m));
    if (parent >= 0)
      VectorRow("相对父级",
                TransformPoint(Inverse(frame_.world[parent]), Pos(m)));
    VectorRow("X 红", TransformVector(m, {1, 0, 0}));
    VectorRow("Y 绿", TransformVector(m, {0, 1, 0}));
    VectorRow("Z 蓝", TransformVector(m, {0, 0, 1}));
    for (const auto& goal : frame_.goals)
      if (goal.tip == node_ || goal.tip + 1 == node_)
        VectorRow("IK 目标", goal.world);
    ImGui::EndTable();
  }
  ImGui::SeparatorText("IK 末端偏差");
  ImGui::TextDisabled("红色十字表示动作输入，红线连接解算后的末端。");
  if (ImGui::BeginTable("##ik", 2,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupColumn("末端骨骼");
    ImGui::TableSetupColumn("偏差", ImGuiTableColumnFlags_WidthFixed, 100);
    ImGui::TableHeadersRow();
    for (auto goal : frame_.goals) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      JointName(text, sizeof(text), frame_, goal.tip);
      if (ImGui::Selectable(text, goal.tip == node_,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        node_ = goal.tip;
        axes_ = targets_ = true;
      }
      ImGui::TableNextColumn();
      ImGui::Text("%.2f mm",
                  1000 * Length(goal.world - Pos(frame_.world[goal.tip])));
    }
    ImGui::EndTable();
  }
}

void RigDebug::Physics(const Actors& actors) {
  ImGui::SeparatorText("物理投影");
  ImGui::Checkbox("发束", &hair_);
  NextTo(96);
  ImGui::Checkbox("服饰链", &trim_);
  NextTo(110);
  ImGui::Checkbox("布料网格", &cloth_);
  NextTo(110);
  ImGui::Checkbox("接触点", &contacts_);
  ImGui::Checkbox("角色碰撞体", &bodies_);
  NextTo(156);
  ImGui::Checkbox("舞台碰撞体", &stage_);
  if (ImGui::Button("全部角色物理"))
    all_ = hair_ = trim_ = cloth_ = bodies_ = contacts_ = true;
  NextTo(146);
  if (ImGui::Button("关闭物理叠加"))
    hair_ = trim_ = cloth_ = bodies_ = stage_ = contacts_ = false;
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kLiveColor), "实时链");
  NextTo(94);
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kReplayColor), "OPD 预录");
  NextTo(95);
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kClothColor), "CLS 网格");
  NextTo(91);
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kBodyColor), "角色碰撞");
  ImGui::TextDisabled("白点为链根，红点为最近物理帧的实时链接触点。");
  ImGui::SeparatorText("当前解算");
  ImGui::PushID("physics");
  bool sampled = Select(actors, true);
  ImGui::PopID();
  if (!sampled)
    return;
  const auto& info = frame_.physics;
  if (info.tick < 0) {
    ImGui::TextDisabled("当前角色没有活动物理数据");
    return;
  }
  int shapes = int(std::count_if(info.bodies.begin(), info.bodies.end(),
                                 [](auto& b) { return !b.stage; }));
  ImGui::TextWrapped("物理帧 %d   60 Hz   回跳快照 %d   接触点 %d", info.tick,
                     info.checkpoints, info.contacts);
  if (info.skin_overrides)
    ImGui::TextWrapped("动作起始帧 %d   专用参数覆盖 %d 条链或布片",
                       info.skin_frame, info.skin_overrides);
  ImGui::TextWrapped("OSG 链 %d   链段 %d   CLS %d   OPD %d",
                     int(info.strands.size()), int(info.links.size()),
                     int(info.sheets.size()), info.recorded);
  ImGui::TextWrapped("角色碰撞体 %d   舞台碰撞体 %d", shapes,
                     int(info.bodies.size()) - shapes);
  const auto wind = frame_.stage_wind;
  const auto actor_wind = wind * frame_.wind_scale;
  ImGui::TextWrapped("舞台风速（布料）   %+.4f   %+.4f   %+.4f  m/s",
                     wind.x, wind.y, wind.z);
  ImGui::TextWrapped("角色风速（倍率 %.3f）   %+.4f   %+.4f   %+.4f  m/s",
                     frame_.wind_scale, actor_wind.x, actor_wind.y,
                     actor_wind.z);
  for (const auto& s : info.sheets) {
    ImGui::TextWrapped("%.*s   %d x %d   %s   竖边最大偏差 %.3f mm",
                       int(s.name.size()), s.name.data(), s.width, s.height,
                       s.recorded ? "OPD" : "实时", s.error * 1000);
  }
  if (ImGui::CollapsingHeader("发束与服饰链", ImGuiTreeNodeFlags_DefaultOpen)) {
    float height = std::clamp(ImGui::GetContentRegionAvail().y, 125.f, 300.f);
    if (ImGui::BeginTable("##chains", 4,
                          ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_BordersInnerV,
                          {0, height})) {
      ImGui::TableSetupColumn("链根");
      ImGui::TableSetupColumn("链段", ImGuiTableColumnFlags_WidthFixed, 42);
      ImGui::TableSetupColumn("接触", ImGuiTableColumnFlags_WidthFixed, 42);
      ImGui::TableSetupColumn("解算", ImGuiTableColumnFlags_WidthFixed, 50);
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableHeadersRow();
      for (const auto& c : info.strands) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextUnformatted(c.name.data(), c.name.data() + c.name.size());
        ImGui::SetItemTooltip("%s  %.*s", c.hair ? "发束" : "服饰",
                              int(c.name.size()), c.name.data());
        ImGui::TableNextColumn();
        ImGui::Text("%d", c.count);
        ImGui::TableNextColumn();
        ImGui::Text("%d", c.contacts);
        ImGui::TableNextColumn();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(
                               c.recorded ? kReplayColor : kLiveColor),
                           "%s", c.recorded ? "OPD" : "实时");
      }
      ImGui::EndTable();
    }
  }
}

void RigDebug::Overlay(const Actors& actors, const float* vp, float x, float y,
                       float w, float h, bool homogeneous_depth) {
  if (!Enabled() || !vp || w <= 0 || h <= 0)
    return;
  unsigned mask = actors.VisibleSlots();
  if (!mask)
    return;
  if (!(mask & (1u << slot_)))
    slot_ = std::countr_zero(mask);
  if (!all_)
    mask = 1u << slot_;
  bool with_physics =
      hair_ || trim_ || cloth_ || bodies_ || stage_ || contacts_;
  auto& draw = *ImGui::GetBackgroundDrawList();
  Projection screen{draw, vp, x, y, w, h, homogeneous_depth};
  draw.PushClipRect({x, y}, {x + w, y + h}, true);
  for (int actor = 0; actor < 6; ++actor) {
    if (!(mask & (1u << actor)) || !actors.Inspect(actor, frame_, with_physics))
      continue;
    const auto& info = frame_.physics;
    if (bodies_ || stage_)
      for (const auto& shape : info.bodies)
        if (shape.stage ? stage_ : bodies_)
          screen.Wire(shape);
    if (cloth_)
      DrawSheets(screen, info);
    if (hair_ || trim_ || contacts_)
      DrawStrands(screen, info, hair_, trim_, contacts_);
    if (body_ || fingers_ || face_ || names_)
      DrawJoints(screen, frame_, body_, fingers_, face_, names_);
    if (targets_)
      DrawGoals(screen, frame_);
    if (axes_)
      DrawAxes(screen, frame_, node_, axis_length_);
  }
  draw.PopClipRect();
}
}  // namespace anydiva
