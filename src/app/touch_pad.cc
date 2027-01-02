#include "app/touch_pad.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>

#include "app/input.h"
#include "gameplay/hud_rom.h"

namespace anydiva {
namespace {
// 左右两组均按上右下左排列。两根摇杆分别占用一对 SDL 轴。
constexpr SDL_GamepadButton kButtons[] = {
    SDL_GAMEPAD_BUTTON_DPAD_UP,   SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
    SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
    SDL_GAMEPAD_BUTTON_NORTH,     SDL_GAMEPAD_BUTTON_EAST,
    SDL_GAMEPAD_BUTTON_SOUTH,     SDL_GAMEPAD_BUTTON_WEST,
    SDL_GAMEPAD_BUTTON_START};
constexpr int kPause = 8, kLeftStick = 9, kRightStick = 10;
constexpr float kRadius = .073f, kStick = .112f, kTravel = .070f;
constexpr ImVec2 kDirection[] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};

ImVec2 Offset(ImVec2 p, ImVec2 direction, float distance) {
  return {p.x + direction.x * distance, p.y + direction.y * distance};
}

struct Layout {
  float unit;
  std::array<ImVec2, 11> centers;

  explicit Layout(ImVec2 size) : unit(std::min(size.y, size.x * .65f)) {
    for (int side = 0; side < 2; ++side) {
      const float x = side ? size.x - .211f * unit : .211f * unit;
      const ImVec2 center{x, size.y - .304f * unit};
      for (int n = 0; n < 4; ++n)
        centers[side * 4 + n] = Offset(center, kDirection[n], .123f * unit);
      centers[kLeftStick + side] = {x, size.y - .697f * unit};
    }
    centers[kPause] = {size.x - .091f * unit, .088f * unit};
  }

  // 命中区比轮廓略大。两键之间取最近者，按键组内移动可换键。
  int Hit(ImVec2 p) const {
    int hit = -1;
    float best = 1;
    for (int i = 0; i <= kRightStick; ++i) {
      const auto c = centers[i];
      const float r = unit * (i >= kLeftStick ? .144f
                              : i == kPause   ? .069f
                                              : .094f);
      const float d =
          ((p.x - c.x) * (p.x - c.x) + (p.y - c.y) * (p.y - c.y)) / (r * r);
      if (d < best) {
        best = d;
        hit = i;
      }
    }
    return hit;
  }
};

SDL_Event Button(int control, bool down, Uint64 time) {
  SDL_Event e{};
  e.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
  e.gbutton.timestamp = time;
  e.gbutton.which = Input::kTouchPadID;
  e.gbutton.button = kButtons[control];
  e.gbutton.down = down;
  return e;
}

SDL_Event Stick(int control, int axis, Sint16 value, Uint64 time) {
  SDL_Event e{};
  e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
  e.gaxis.timestamp = time;
  e.gaxis.which = Input::kTouchPadID;
  e.gaxis.axis = (control == kLeftStick ? SDL_GAMEPAD_AXIS_LEFTX
                                        : SDL_GAMEPAD_AXIS_RIGHTX) +
                 axis;
  e.gaxis.value = value;
  return e;
}
}  // namespace

bool TouchPad::Held(int control) const {
  return std::any_of(
      fingers_.begin(), fingers_.end(),
      [control](const Finger& f) { return f.control == control; });
}

TouchPad::Axes TouchPad::Position(int control) const {
  for (const auto& f : fingers_)
    if (f.control == control)
      return f.axes;
  return {};
}

std::vector<SDL_Event> TouchPad::Process(const SDL_TouchFingerEvent& e,
                                         ImVec2 size) {
  std::vector<SDL_Event> out;
  const bool released =
      e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED;
  // 窗口最小化时尺寸可能已清零。系统取消触点仍需撤销按键和两轴。
  if (e.touchID == SDL_MOUSE_TOUCHID ||
      (!released && (size.x <= 0 || size.y <= 0)))
    return out;
  const Layout pad(size);
  const ImVec2 p{e.x * size.x, e.y * size.y};
  auto it =
      std::find_if(fingers_.begin(), fingers_.end(), [&](const Finger& f) {
        return f.device == e.touchID && f.id == e.fingerID;
      });
  if (e.type == SDL_EVENT_FINGER_DOWN) {
    if (it != fingers_.end())
      return out;
    int hit = pad.Hit(p);
    if (hit < 0 || (hit >= kLeftStick && Held(hit)))
      return out;
    if (hit <= kPause && !Held(hit))
      out.push_back(Button(hit, true, e.timestamp));
    fingers_.push_back({e.touchID, e.fingerID, hit});
    it = fingers_.end() - 1;
  }
  if (it == fingers_.end())
    return out;
  const int old = it->control;
  if (old >= kLeftStick) {
    // 圆形限幅保留指向角。触点离开圆盘后仍归原摇杆，松开时两轴一同归零。
    Axes next{};
    if (!released) {
      const float x = p.x - pad.centers[old].x;
      const float y = p.y - pad.centers[old].y;
      const float scale =
          32767.f / std::max(pad.unit * kTravel, std::hypot(x, y));
      next = {Sint16(std::lround(x * scale)), Sint16(std::lround(y * scale))};
    }
    for (int axis = 0; axis < 2; ++axis)
      if (it->axes[axis] != next[axis])
        out.push_back(Stick(old, axis, next[axis], e.timestamp));
    it->axes = next;
    if (released)
      fingers_.erase(it);
  } else if (released) {
    fingers_.erase(it);
    if (old >= 0 && !Held(old))
      out.push_back(Button(old, false, e.timestamp));
  } else if (e.type == SDL_EVENT_FINGER_MOTION && old != kPause) {
    const int hit = pad.Hit(p);
    const int next = hit < kPause ? hit : -1;
    if (old != next) {
      it->control = -1;
      if (old >= 0 && !Held(old))
        out.push_back(Button(old, false, e.timestamp));
      if (next >= 0 && !Held(next))
        out.push_back(Button(next, true, e.timestamp));
      it->control = next;
    }
  }
  return out;
}

namespace {
// 用与谱面相同的方向和颜色绘制。图形键不依赖系统字体是否包含特殊符号。
void Symbol(ImDrawList& draw, ImVec2 p, float r, int lane, int family,
            ImU32 ink) {
  const float w = r * .22f;
  if (family == 3) {
    const ImVec2 v = kDirection[lane], t = kDirection[(lane + 1) % 4];
    const auto tip = Offset(p, v, r);
    draw.AddLine(Offset(p, v, -r), tip, ink, w);
    for (int sign : {-1, 1})
      draw.AddLine(Offset(p, t, sign * .92f * r), tip, ink, w);
  } else if (family != 0) {
    const char label[]{(family == 1 ? "XABY" : "YBAX")[lane], 0};
    auto* font = ImGui::GetFont();
    const float size = r * 2.6f;
    const auto box = font->CalcTextSizeA(size, FLT_MAX, 0, label);
    draw.AddText(font, size, {p.x - box.x * .5f, p.y - box.y * .5f}, ink,
                 label);
  } else if (lane == 0) {
    draw.AddTriangle({p.x, p.y - 1.1f * r}, {p.x + r, p.y + .78f * r},
                     {p.x - r, p.y + .78f * r}, ink, w);
  } else if (lane == 1) {
    draw.AddCircle(p, .94f * r, ink, 32, w);
  } else if (lane == 2) {
    r *= .82f;
    draw.AddLine({p.x - r, p.y - r}, {p.x + r, p.y + r}, ink, w);
    draw.AddLine({p.x - r, p.y + r}, {p.x + r, p.y - r}, ink, w);
  } else {
    r *= .84f;
    draw.AddRect({p.x - r, p.y - r}, {p.x + r, p.y + r}, ink, 0, 0, w);
  }
}
}  // namespace

void TouchPad::Draw(ImVec2 size, int style) const {
  auto& draw = *ImGui::GetForegroundDrawList();
  const Layout pad(size);
  const float h = pad.unit;
  constexpr ImU32 white = IM_COL32(235, 248, 255, 213);
  constexpr ImU32 cyan = IM_COL32(66, 234, 245, 240);
  constexpr ImU32 colors[]{
      IM_COL32(91, 255, 209, 245), IM_COL32(255, 115, 129, 245),
      IM_COL32(104, 186, 255, 245), IM_COL32(254, 151, 231, 245)};
  const auto disc = [&](ImVec2 p, float r, ImU32 color, bool active) {
    draw.AddCircleFilled(p, r, active ? color : IM_COL32(10, 18, 34, 145));
    draw.AddCircle(p, r, active ? IM_COL32_WHITE : color, 48,
                   h * (active ? .005f : .0026f));
  };
  for (int i = 0; i < kPause; ++i) {
    const int lane = i % 4;
    const auto p = pad.centers[i];
    const bool pressed = Held(i);
    const auto color = i < 4 ? white : colors[lane];
    const int family = i < 4 || HudRom::IconDirection(style, lane)
                           ? 3
                           : HudRom::IconFamily(style);
    disc(p, h * kRadius, color, pressed);
    Symbol(draw, p, h * .031f, lane, family,
           pressed ? IM_COL32(16, 29, 48, 255) : color);
  }
  for (int i : {kLeftStick, kRightStick}) {
    auto p = pad.centers[i];
    const auto color = Held(i) ? cyan : white;
    disc(p, h * kStick, IM_COL32(195, 226, 247, 143), false);
    for (int n = 0; n < 4; ++n) {
      const auto base = Offset(p, kDirection[n], h * .073f);
      const auto tip = Offset(p, kDirection[n], h * .089f);
      for (int sign : {-1, 1})
        draw.AddLine(Offset(base, kDirection[(n + 1) % 4], sign * h * .016f),
                     tip, color, h * .005f);
    }
    auto [x, y] = Position(i);
    p.x += x * (h * kTravel / 32767.f);
    p.y += y * (h * kTravel / 32767.f);
    draw.AddCircleFilled(p, h * .042f,
                         Held(i) ? cyan : IM_COL32(118, 159, 192, 115));
    draw.AddCircle(p, h * .042f, color, 36, h * .003f);
  }
  auto p = pad.centers[kPause];
  disc(p, h * .049f, white, false);
  for (int sign : {-1, 1}) {
    const float x = p.x + sign * h * .011f;
    draw.AddLine({x, p.y - h * .018f}, {x, p.y + h * .018f}, white, h * .008f);
  }
}

}  // namespace anydiva
