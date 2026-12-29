#include "gameplay/hud_canvas.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include <imgui.h>

#include "gameplay/hud.h"
#include "gameplay/hud_life.h"
#include "gameplay/note_display.h"

namespace anydiva::hud_internal {
ImU32 Fade(ImU32 color, float alpha) {
  auto a = static_cast<ImU32>(std::clamp(alpha, 0.f, 1.f) * 255.f);
  return (color & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
}

// 正确档位沿用轨道配色，SAD、错键和漏键共用警示色。
ImU32 JudgeColor(const std::string& grade) {
  if (grade == "COOL")
    return kAmber;
  if (grade == "FINE")
    return kMint;
  if (grade == "SAFE")
    return kColors[2];
  return kCoral;
}

// 判定历史保留错键的四档编号，其他判定沿用游戏提供的标签。
const char* JudgeLabel(const std::string& grade, int code) {
  constexpr const char* wrong[]{"WRONG01", "WRONG02", "WRONG03", "WRONG04"};
  return code >= 4 && code <= 7 ? wrong[code - 4] : grade.c_str();
}

Point Target(const RhythmNote& n) {
  return {n.x * (1280.f / 480), n.y * (720.f / 272)};
}

Point Flight(const RhythmNote& n, float left) {
  auto [x, y] = n.Flight(left);
  return {x * (1280.f / 480), y * (720.f / 272)};
}

Hud::Hud(const ImGuiViewport& viewport) : draw(ImGui::GetBackgroundDrawList()) {
  scale = std::min(viewport.Size.x / 1280, viewport.Size.y / 720);
  origin = {viewport.Pos.x + (viewport.Size.x - 1280 * scale) / 2,
            viewport.Pos.y + (viewport.Size.y - 720 * scale) / 2};
}

ImVec2 Hud::Screen(Point p) const {
  return {origin.x + p.x * scale, origin.y + p.y * scale};
}

void Hud::Clip(Point a, Point b) {
  draw->PushClipRect(Screen(a), Screen(b), true);
}

void Hud::Rect(Point a, Point b, ImU32 color, float radius) {
  draw->AddRectFilled(Screen(a), Screen(b), color, radius * scale);
}

void Hud::Line(Point a, Point b, ImU32 color, float width) {
  draw->AddLine(Screen(a), Screen(b), color, width * scale);
}

void Hud::Disc(Point p, float r, ImU32 color) {
  draw->AddCircleFilled(Screen(p), r * scale, color, 32);
}

void Hud::Ring(Point p, float r, ImU32 color, float width) {
  draw->AddCircle(Screen(p), r * scale, color, 40, width * scale);
}

void Hud::Arc(Point p, float r, float fraction, ImU32 color, float width) {
  if (fraction <= .002f)
    return;
  draw->PathArcTo(Screen(p), r * scale, -kPi / 2, kPi * (2 * fraction - .5f),
                  std::max(3, static_cast<int>(48 * fraction)));
  draw->PathStroke(color, ImDrawFlags_None, width * scale);
}

void Hud::Text(Point p, float size, ImU32 color, std::string_view label,
               float anchor, float max_width) {
  if (label.empty())
    return;
  ImFont* font = ImGui::GetFont();
  const char* first = label.data();
  const char* end = first + label.size();
  float width = font->CalcTextSizeA(size, 1e6f, 0, first, end).x;
  if (max_width > 0 && width > max_width) {
    size *= max_width / width;
    width = max_width;
  }
  auto pos = Screen({p.x - anchor * width, p.y - size * .5f});
  draw->AddText(font, size * scale, {std::round(pos.x), std::round(pos.y)},
                color, first, end);
}

void Hud::Glyph(Point p, float r, int lane, ImU32 color) {
  float w = r * .31f;
  switch (lane) {
    case 0:
      draw->AddTriangle(Screen(p + Point{0, -r}), Screen(p + Point{r, .8f * r}),
                        Screen(p + Point{-r, .8f * r}), color, w * scale);
      break;
    case 1:
      Ring(p, r, color, w);
      break;
    case 2: {
      Point a{.85f * r, .85f * r}, b{a.x, -a.y};
      Line(p - a, p + a, color, w);
      Line(p - b, p + b, color, w);
      break;
    }
    case 3: {
      Point half{r * .85f, r * .85f};
      draw->AddRect(Screen(p - half), Screen(p + half), color, scale, 0,
                    w * scale);
      break;
    }
    default: {
      float sx = lane == 4 ? -r : r;
      Point tip = p + Point{.78f * sx, 0};
      Line(p - Point{.86f * sx, r}, tip, color, w * 1.55f);
      Line(tip, p - Point{.86f * sx, -r}, color, w * 1.55f);
      break;
    }
  }
}

void Hud::Flying(const RhythmNote& note, float left, float alpha) {
  if (alpha <= 0)
    return;
  Point p = Flight(note, left);
  if (p.x < -40 || p.x > 1320 || p.y < kTop - 40 || p.y > kBottom + 40)
    return;
  auto color = Fade(kColors[note.lane], alpha);
  float distance = Target(note).Distance(p);
  if (distance < 40) {
    Ring(Target(note), 22 + .4f * distance, color, 3);
    if (distance >= 18)
      Disc(p, 3 + (distance - 18) * .44f, color);
    return;
  }
  Point tail = p;
  for (int i = 1; i <= 12; ++i) {
    Point end = Flight(note, std::min(1.f, left + i * .006f));
    Line(tail, end, Fade(color, alpha * (13 - i) * .045f), float(13 - i));
    tail = end;
  }
  Disc(p, 19, Fade(color, alpha * .24f));
  Disc(p, 17, Fade(kInk, alpha));
  Disc(p, 14, color);
  Glyph(p, 8, note.lane, Fade(kInk, alpha));
}

void Hud::Cap(const RhythmNote& note, float progress, bool focus, bool pressed,
              bool chord) {
  Point p = Target(note);
  ImU32 color = kColors[note.lane];
  if (focus) {
    Ring(p, 30, Fade(color, .34f), 5);
    draw->AddTriangleFilled(Screen(p + Point{-5, -39}),
                            Screen(p + Point{5, -39}),
                            Screen(p + Point{0, -32}), kPaper);
  }
  Disc(p, 27, Fade(kInk, .96f));
  Ring(p, 21, pressed ? kPaper : Fade(color, focus ? 1.f : .75f), 2);
  if (pressed)
    Disc(p, 19, color);
  else
    Arc(p, 24, progress, chord ? kAmber : kPaper, 3);
  float offset = note.Slide() ? (note.lane == 4 ? 5.f : -5.f) : 0.f;
  if (note.Slide())
    Glyph({p.x - 2.15f * offset, p.y}, 5, note.lane, pressed ? kInk : color);
  Text({p.x + offset, p.y}, 25, pressed ? kInk : kPaper, kKeys[note.lane], .5f);
  if (note.Hold() || note.Chain()) {
    Rect(p + Point{-23, 22}, p + Point{23, 41}, kInk, 5);
    Text({p.x, p.y + 31}, 14, color, "HOLD", .5f);
  }
}

void Hud::Links(const RhythmChart& chart, std::size_t index, std::size_t first,
                const RhythmGame* game) {
  // 预览读取全谱。实机按本轮已成功分配的成员绘制，避免连线指向未出现的端点。
  const auto& g = game ? game->Group(index) : chart.groups[index];
  if (g.continuation) {
    if (index == first)
      return;
    for (auto& note : g.notes) {
      if (!note.Chain())
        continue;
      const auto& prior =
          game ? game->Group(index - 1) : chart.groups[index - 1];
      for (auto& prev : prior.notes) {
        if (!prev.Chain() || prev.lane != note.lane)
          continue;
        Line(Target(prev), Target(note), Fade(kInk, .86f), 10);
        Line(Target(prev), Target(note), kAmber, 4);
        break;
      }
    }
    return;
  }
  for (std::size_t i = 1; i < g.notes.size(); ++i) {
    Point p = Target(g.notes[i]), nearest = Target(g.notes.front());
    for (std::size_t j = 1; j < i; ++j) {
      Point q = Target(g.notes[j]);
      if (p.Distance(q) < p.Distance(nearest))
        nearest = q;
    }
    Line(p, nearest, Fade(kInk, .72f), 7);
    Line(p, nearest, Fade(kAmber, index == first ? 1.f : .68f), 3);
  }
}

void Hud::Bonus(const RhythmGame& game, const RhythmAward& award, double time,
                bool slide) {
  float age = static_cast<float>(time - award.time);
  if (!award.points || age < 0 || age >= 1 ||
      award.group >= game.chart.groups.size())
    return;
  const auto& notes = game.chart.groups[award.group].notes;
  if (notes.empty())
    return;
  bool maximum = slide && award.points >= 1000;
  Point p = Target(notes.front());
  p.x = std::clamp(p.x, 100.f, 1180.f);
  p.y =
      std::clamp(p.y + (slide ? 12 : -58) - 44 * age, kTop + 20, kBottom - 20);
  std::string label = maximum ? "MAX SLIDE  +"
                      : slide ? "SLIDE  +"
                              : "CHANCE  +";
  label += std::to_string(award.points);
  float alpha = std::min(1.f, (1 - age) * 4);
  Text(p + Point{1, 1}, 21, Fade(kInk, alpha), label, .5f);
  Text(p, 21, Fade(slide ? kAmber : kMint, alpha), label, .5f);
}

void Hud::Board(const RhythmGame& game, double time, int modifier) {
  const auto& groups = game.chart.groups;
  const auto end = game.ActiveEnd();
  for (std::size_t i = end; i > game.next; --i) {
    if (NoteDisplay::Visible(game, i - 1, time, modifier) &&
        (!groups[i - 1].continuation ||
         (i - 1 > game.next &&
          NoteDisplay::Visible(game, i - 2, time, modifier))))
      Links(game.chart, i - 1, game.next, &game);
  }
  for (std::size_t i = end; i > game.next; --i) {
    if (!game.Active(i - 1))
      continue;
    const auto& g = game.Group(i - 1);
    const auto display =
        NoteDisplay::Sample(game.chart, i - 1, time, modifier, &game);
    if (display.start > time)
      continue;
    bool focus = i - 1 == game.next;
    float left = std::clamp(display.left, 0.f, 1.f);
    for (std::size_t slot = 0; slot < g.notes.size(); ++slot) {
      const auto& note = g.notes[slot];
      bool pressed = focus && game.MemberHit(i - 1, slot);
      if (g.continuation && note.Chain() && !focus) {
        Disc(Target(note), g.chain_end ? 10.f : 7.f, kInk);
        Disc(Target(note), g.chain_end ? 8.f : 5.f, kAmber);
        continue;
      }
      Cap(note, 1 - left, focus, pressed, g.notes.size() > 1);
      if (!pressed && !(g.continuation && note.Chain()))
        Flying(note, left, display.alpha);
    }
  }
  Bonus(game, game.chance_award, time, false);
  Bonus(game, game.slide_award, time, true);
  float age = static_cast<float>(time - game.last_hit);
  if (!game.next || age < 0 || age > .28f)
    return;
  float t = age / .28f;
  ImU32 tint = Fade(JudgeColor(game.last_judge), 1 - t);
  const auto& prior = game.Group(game.JudgedGroup());
  for (const auto& note : prior.notes) {
    Point p = Target(note);
    Ring(p, 26 + 21 * t, tint, 5 - 4 * t);
    for (int i = 0; i < 8; ++i) {
      float a = i * kPi / 4;
      Point dir{std::cos(a), std::sin(a)};
      Line(p + dir * (33 + 25 * t), p + dir * (43 + 20 * t),
           Fade(kPaper, 1 - t), 2);
    }
  }
}

void Hud::Header(const RhythmGame& game, const std::string& title,
                 const std::string& difficulty, int trailing_life) {
  Rect({0, 0}, {1280, kTop}, kPanel);
  Rect({18, 12}, {148, 42}, Fade(kMint, .13f), 5);
  Text({83, 27}, 17, kMint, difficulty, .5f, 118);
  Clip({164, 0}, {455, kTop});
  Text({164, 27}, 21, kPaper, title);
  draw->PopClipRect();
  const ImU32 health = LifeWarning(game.life, game.no_fail) ? kCoral : kMint;
  Text({480, 27}, 16, health, "生命");
  Rect({526, 22}, {722, 32}, Fade(kPaper, .18f), 5);
  if (trailing_life < 0)
    trailing_life = game.life;
  auto fill = [&](int life, ImU32 color) {
    if (life > 0)
      Rect({526, 22}, {526 + 196 * (life / 255.f), 32}, color, 5);
  };
  if (trailing_life != game.life)
    fill(std::max(trailing_life, game.life),
         trailing_life > game.life ? kCoral : kColors[2]);
  fill(std::min(trailing_life, game.life), health);
  auto hp = std::to_string(game.life);
  Text({770, 27}, 18, kPaper, hp, 1);
  Line({790, 15}, {790, 39}, Fade(kMuted, .26f), 1);
  Text({810, 27}, 16, kMuted, "达成率");
  char value[48];
  std::snprintf(value, sizeof value, "%.2f%%", game.PackedAccuracy() / 100.);
  Text({983, 27}, 23, kMint, value, 1, 112);
  Line({1005, 15}, {1005, 39}, Fade(kMuted, .26f), 1);
  Text({1026, 27}, 16, kMuted, "得分");
  std::snprintf(value, sizeof value, "%07d", game.score);
  Text({1258, 27}, 31, kPaper, value, 1);
  Rect({0, kTop - 3}, {1280, kTop}, Fade(kMuted, .25f));
  if (game.BorderProgress() > 0)
    Rect({0, kTop - 3}, {1280 * game.BorderProgress(), kTop}, kMint);
}

void Hud::Footer(const RhythmGame& game, double time, int held, bool practice) {
  Rect({0, kBottom}, {1280, 720}, kPanel);
  Line({0, kBottom}, {1280, kBottom}, Fade(kMuted, .24f), 1);
  Text({21, 675}, 17, practice ? kMint : kPaper,
       practice ? "练习模式" : "演奏模式");
  Text({21, 698}, 15, kMuted, "Esc 暂停");
  float age = static_cast<float>(time - game.last_hit);
  if (game.next && age >= 0 && age < .9f) {
    float alpha = std::min(1.f, (.9f - age) * 4);
    bool just =
        game.last_judge == "COOL" && game.GetHitTiming() == HitTiming::kCenter;
    Text({144, 686}, 25, Fade(JudgeColor(game.last_judge), alpha),
         just               ? "JUST COOL"
         : game.last_almost ? "ALMOST"
                            : JudgeLabel(game.last_judge, game.last_code),
         0, 132);
    if (game.last_judge != "WORST") {
      char label[32];
      std::snprintf(label, sizeof label, "%+.0f ms", game.last_error);
      Text({355, 687}, 16, Fade(kPaper, alpha), label, 1);
    }
  } else if (time < 0) {
    Text({144, 686}, 17, kPaper, "图标重合时按键");
  }
  constexpr int order[] = {4, 0, 1, 2, 3, 5};
  for (int i = 0; i < 6; ++i) {
    int lane = order[i], bit = 1 << lane;
    bool down = (held & bit) != 0;
    ImU32 color = kColors[lane];
    float x = 640 + (i - 2.5f) * 78 + (i == 0 ? -10.f : i == 5 ? 10.f : 0.f);
    Rect({x - 36, 667}, {x + 36, 706}, down ? color : Fade(color, .13f), 6);
    draw->AddRect(Screen({x - 36, 667}), Screen({x + 36, 706}),
                  Fade(color, down ? 1.f : .5f), 6 * scale);
    Glyph({x - 21, 686}, 7, lane, down ? kInk : color);
    Text({x, 686}, 19, down ? kInk : kPaper, kKeys[lane], .5f);
    Text({x + 21, 686}, 16, down ? kInk : kMuted, kAlternatives[lane], .5f);
    if (game.hold_mask & bit)
      Rect({x - 29, 709}, {x + 29, 713}, kAmber, 2);
  }
  if (game.hold_mask && game.HoldVisual().mask) {
    Text({911, 680}, 17, kAmber,
         "HOLD  +" + std::to_string(game.hold_score - game.hold_origin));
    Rect({911, 699}, {1051, 703}, Fade(kAmber, .25f), 2);
    Rect({911, 699}, {911 + 28 * static_cast<float>(game.HoldSeconds()), 703},
         kAmber, 2);
  } else if (game.max_award && time >= game.max_award_time &&
             time - game.max_award_time < 2) {
    Text({911, 686}, 17, kAmber, "MAX  +" + std::to_string(game.max_award));
  } else if (game.Active(game.next) && game.chart.groups[game.next].bonus) {
    Text({911, 686}, 17, kAmber, "CHANCE TIME");
  } else if (const float left = game.SafetyRemaining(time); left > 0) {
    const auto protection =
        left < 11 ? "生命保护  " + std::to_string(int(left)) : "生命保护";
    Text({911, 686}, 16, kMint, protection);
  }
  Text({1190, 685}, 32, game.combo ? kPaper : kMuted,
       std::to_string(game.combo), 1);
  Text({1258, 687}, 16, kMuted, "连击", 1);
}

void Hud::Countdown(const RhythmGame& game, double time, int modifier) {
  if (time >= 0 || game.finished || game.chart.groups.empty())
    return;
  for (std::size_t i = game.next; i < game.ActiveEnd(); ++i) {
    if (!NoteDisplay::Visible(game, i, time, modifier))
      continue;
    Disc({640, 84}, 18, Fade(kInk, .8f));
    Text({640, 84}, 22, kPaper,
         std::to_string(static_cast<int>(std::ceil(-time))), .5f);
    return;
  }
  Point center{640, 345};
  Disc(center, 60, Fade(kInk, .85f));
  Ring(center, 54, Fade(kMint, .19f), 4);
  Arc(center, 54, static_cast<float>(time - std::floor(time)), kMint, 4);
  Text(center, 55, kPaper, std::to_string(static_cast<int>(std::ceil(-time))),
       .5f);
  Rect({512, 422}, {768, 458}, Fade(kInk, .8f), 7);
  Text({640, 440}, 18, kPaper, "准备演奏  ·  双手均可操作", .5f);
}

}  // namespace anydiva::hud_internal

namespace anydiva {
using hud_internal::Fade;
using hud_internal::Hud;
using hud_internal::kBottom;
using hud_internal::kTop;

void DrawRhythmHud(const RhythmGame& game, double audio_seconds, int held,
                   const std::string& title, const std::string& difficulty,
                   bool practice, int modifier, float dim, int trailing_life) {
  Hud hud(*ImGui::GetMainViewport());
  if (!(hud.scale > 0) || !std::isfinite(audio_seconds))
    return;
  hud.Clip({0, 0}, {1280, 720});
  if (dim > 0)
    hud.Rect({0, 0}, {1280, 720}, Fade(IM_COL32_BLACK, std::min(dim, 1.f)));
  hud.Clip({0, kTop}, {1280, kBottom});
  if (!game.chart.groups.empty()) {
    hud.Countdown(game, audio_seconds, modifier);
    hud.Board(game, audio_seconds, modifier);
  }
  hud.draw->PopClipRect();
  hud.Header(game, title, difficulty, trailing_life);
  hud.Footer(game, audio_seconds, held, practice);
  hud.draw->PopClipRect();
}
}  // namespace anydiva
