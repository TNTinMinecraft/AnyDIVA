#ifndef ANYDIVA_SRC_GAMEPLAY_HUD_CANVAS_H_
#define ANYDIVA_SRC_GAMEPLAY_HUD_CANVAS_H_

#include <cmath>
#include <cstddef>
#include <numbers>
#include <string>
#include <string_view>

#include <imgui.h>

#include "gameplay/rhythm.h"

namespace anydiva::hud_internal {
inline constexpr ImU32 kInk = IM_COL32(7, 14, 33, 255);
inline constexpr ImU32 kPanel = IM_COL32(10, 21, 41, 239);
inline constexpr ImU32 kPaper = IM_COL32(246, 252, 255, 255);
inline constexpr ImU32 kMuted = IM_COL32(169, 188, 212, 255);
inline constexpr ImU32 kMint = IM_COL32(73, 242, 211, 255);
inline constexpr ImU32 kAmber = IM_COL32(255, 214, 88, 255);
inline constexpr ImU32 kCoral = IM_COL32(255, 112, 137, 255);
inline constexpr ImU32 kColors[] = {IM_COL32(82, 250, 188, 255),
                                    IM_COL32(255, 112, 146, 255),
                                    IM_COL32(99, 193, 255, 255),
                                    IM_COL32(233, 158, 255, 255),
                                    kAmber,
                                    kAmber};
inline constexpr const char* kKeys[] = {"W", "D", "S", "A", "Q", "E"};
inline constexpr const char* kAlternatives[] = {"I", "L", "K", "J", "U", "O"};
inline constexpr float kPi = std::numbers::pi_v<float>;
inline constexpr float kTop = 56.f, kBottom = 654.f;

// 颜色同时用于演奏提示与判定调试，透明度输入为 0 至 1。
ImU32 Fade(ImU32 color, float alpha);
ImU32 JudgeColor(const std::string& grade);
const char* JudgeLabel(const std::string& grade, int code);

// 逻辑画布中的位置和位移，长度单位为 720p 下的像素。
struct Point {
  float x, y;

  Point operator+(Point b) const { return {x + b.x, y + b.y}; }

  Point operator-(Point b) const { return {x - b.x, y - b.y}; }

  Point operator*(float scale) const { return {x * scale, y * scale}; }

  float Distance(Point b) const { return std::hypot(x - b.x, y - b.y); }
};

// 谱面原点在左上，坐标范围为 480×272。轨迹和靶心在同一逻辑画布上对齐。
Point Target(const RhythmNote& n);

// left 是剩余飞行时间占比。使用与 ROM、调试预览一致的谱面曲线。
Point Flight(const RhythmNote& n, float left);

// 布局统一使用 1280×720。提交顶点、裁剪矩形和描边时才换算为实际视口像素。
struct Hud {
  ImDrawList* draw;
  float scale;
  ImVec2 origin;

  // 视口长宽比变化时居中留边。draw 为当前 ImGui 帧借用的背景列表。
  explicit Hud(const ImGuiViewport& viewport);

  ImVec2 Screen(Point p) const;

  // 与上一级裁剪求交。调用者绘制完本区域后必须配对 PopClipRect。
  void Clip(Point a, Point b);

  void Rect(Point a, Point b, ImU32 color, float radius = 0);

  void Line(Point a, Point b, ImU32 color, float width);

  void Disc(Point p, float r, ImU32 color);

  void Ring(Point p, float r, ImU32 color, float width);

  // 从正上方顺时针绘制一圈的 fraction 部分，跳过几乎为零的弧段。
  void Arc(Point p, float r, float fraction, ImU32 color, float width);

  // anchor 为水平对齐比例，0 左对齐、1 右对齐。max_width 为零时不限制字宽。
  void Text(Point p, float size, ImU32 color, std::string_view label,
            float anchor = 0, float max_width = 0);

  // 六轨图标用几何图元绘制，不依赖系统字体是否包含面键符号。
  void Glyph(Point p, float r, int lane, ImU32 color);

  // 临近靶心时将飞行图标融入外圈，避免遮挡命中指示。
  void Flying(const RhythmNote& note, float left, float alpha = 1);

  // focus 指向待判定组，pressed 仅点亮同押中已按齐的成员。
  void Cap(const RhythmNote& note, float progress, bool focus, bool pressed,
           bool chord);

  // 同押连接同组成员，连滑只连接可见范围内的上一组，避免跨越已结算段。
  void Links(const RhythmChart& chart, std::size_t index, std::size_t first,
             const RhythmGame* game);

  // 用奖励自己的组号定位，避免低帧率下弹出位置跟随后一组。ImGui 动画持续一秒。
  void Bonus(const RhythmGame& game, const RhythmAward& award, double time,
             bool slide);

  // time 为音轨秒。按派发游标截取候选组，再逆序绘制，让最近一组处于上层。
  void Board(const RhythmGame& game, double time, int modifier = 0);

  // 曲名按标题区单独裁剪。生命条以 255 为满值，底边按已结算组的参考分推进。
  void Header(const RhythmGame& game, const std::string& title,
              const std::string& difficulty, int trailing_life = -1);

  // 仅按音轨秒衰减判定与奖励提示，暂停时保持当前进度。held 为六轨逻辑状态。
  void Footer(const RhythmGame& game, double time, int held, bool practice);

  // 负时间已有音符生成时，将倒计时缩小并置顶，避免遮挡第一组。
  void Countdown(const RhythmGame& game, double time, int modifier = 0);
};
}  // namespace anydiva::hud_internal

#endif  // ANYDIVA_SRC_GAMEPLAY_HUD_CANVAS_H_
