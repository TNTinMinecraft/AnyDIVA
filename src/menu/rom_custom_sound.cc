#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <exception>
#include <string>
#include <string_view>

#include "menu/library.h"
#include "menu/library_catalog.h"
#include "menu/rom_menu_state.h"

namespace anydiva {
namespace {
using rom_menu_internal::LayerSuffix;

// 当前音效表按 sort_index 排列。存档使用原始 ID，缺少对应条目时只移动浏览光标。
int FindOption(const std::vector<HitOption>& options, int id) {
  auto pos =
      std::find_if(options.begin(), options.end(),
                   [id](const HitOption& item) { return item.id == id; });
  return pos == options.end() ? 0 : int(pos - options.begin());
}
}  // namespace

// 696E26–696F60 的常规演奏页仅列出四类。Mix 专用的两类没有对应演奏入口。
// 一个缺失的包只会停用本行，关闭本页后再打开会重试挂载。
void RomMenu::State::OpenHitSettings() {
  sound_ = {};
  for (int i = 0; i < int(sound_.choices.size()); ++i) {
    try {
      sound_.choices[i] = HitOptions(library_.rom_.root, i);
    } catch (const std::exception&) {
      sound_.choices[i].clear();
    }
  }
  auto first = std::find_if(sound_.choices.begin(), sound_.choices.end(),
                            [](const auto& row) { return !row.empty(); });
  if (first == sound_.choices.end()) {
    ShowHint("未读到原始按键音表");
    return;
  }
  sound_.category = int(first - sound_.choices.begin());
  CustomGo(CustomStep::kSound);
  sound_.changed = sound_.opened = Now();
}

// 上述四张原始表的 25、7、18、2 个名称都按 ID 编入 lang2。滑动行在连滑之后，
// 不按菜单显示顺序推算偏移。语言包不含该条目时使用表内原名。
std::string_view RomMenu::State::HitLabel(int category,
                                          const HitOption& sound) const {
  static constexpr std::array kText = {0x6a, 0x95, 0x83, 0x9c};
  if (sound.id < 0 || sound.id >= kHitCounts[category])
    return sound.name;
  return option_text_.Lookup(kText[category] + sound.id, sound.name);
}

// 699C8D 仅停止第 3 组，避免在返回时打断背景音乐和普通界面音。
void RomMenu::State::StopHitPreview() {
  if (library_.menu_audio_)
    library_.menu_audio_->StopHitPreview();
}

// 697247 按歌曲和真实难度选择标准按键音；连续滑动使用独立的预听片段。
// 无声模式、自动化检查和缺失设备都不应创建新的播放设备。
void RomMenu::State::PreviewHit() {
  if (!library_.menu_audio_ || library_.opts_.muted || library_.opts_.check)
    return;
  const auto& s = sound_;
  const auto& item = s.choices[s.category][s.index];
  const auto* chart = catalog::FindChart(library_.song_, library_.level_);
  if (!library_.menu_audio_->PreviewHit(
          s.category, item.id, library_.song_->id,
          chart ? std::string_view(chart->label) : std::string_view{}))
    ShowHint("当前按键音未能试听");
}

// 696FF0–697036 移动后立即试听。只改浏览位置，按 Esc 返回时偏好仍是已确认值。
void RomMenu::State::MoveHit(int index, int direction) {
  auto& s = sound_;
  int count = int(s.choices[s.category].size());
  if (!count)
    return;
  s.index = (index % count + count) % count;
  s.direction = direction;
  s.changed = Now();
  PreviewHit();
}

// 类别页与候选页分别解释方向键。T 对应逻辑输入 8，允许不动光标再次试听。
void RomMenu::State::HitKey(SDL_Keycode key) {
  auto& s = sound_;
  const bool accept =
      key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE;
  const int direction = key == SDLK_UP || key == SDLK_LEFT      ? -1
                        : key == SDLK_DOWN || key == SDLK_RIGHT ? 1
                                                                : 0;
  if (key == SDLK_ESCAPE) {
    StopHitPreview();
    if (s.browsing)
      s.browsing = false;
    else
      CustomGo(CustomStep::kHome);
    library_.MenuOperation("se_ft_sys_cansel_01");
    return;
  }
  if (key == SDLK_F2 || key == SDLK_SLASH) {
    ShowHint("↑↓ 选择按键音   T 试听   Enter 确定   Esc 返回");
    return;
  }
  const auto& selected = library_.ScopedHits(library_.song_->id);
  if (!s.browsing) {
    if (direction) {
      const int count = int(s.choices.size());
      do {
        s.category = (s.category + direction + count) % count;
      } while (s.choices[s.category].empty());
      StopHitPreview();
      library_.MenuOperation("se_ft_sys_select_01");
      s.changed = Now();
    } else if (accept || key == SDLK_T) {
      s.index = FindOption(s.choices[s.category], selected[s.category]);
      if (accept) {
        s.browsing = true;
        s.direction = 0;
        s.changed = s.opened = Now();
        library_.MenuOperation("se_ft_sys_enter_01");
      } else
        PreviewHit();
    }
    return;
  }
  if (accept) {
    library_.SelectHit(library_.song_->id, s.category,
                       s.choices[s.category][s.index].id);
    StopHitPreview();
    s.browsing = false;
    library_.MenuOperation("se_ft_sys_enter_01");
  } else if (direction)
    MoveHit(s.index + direction, direction);
  else if (key == SDLK_HOME)
    MoveHit(0, 0);
  else if (key == SDLK_END)
    MoveHit(int(s.choices[s.category].size()) - 1, 0);
  else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN)
    MoveHit(s.index + (key == SDLK_PAGEUP ? -9 : 9), 0);
  else if (key == SDLK_T)
    PreviewHit();
}

// 原版 430 秒镜头中的四个类别由 custom_sound_menu_arcade2 定位，亮态文本有独立挂点。
void RomMenu::State::DrawHitSettings(AnimationBook& book, MenuOverlay& ui,
                                     double time) {
  const std::string panel = "custom_sound_menu_arcade2";
  auto& s = sound_;
  const float elapsed =
      UseStaticLayout() ? 150.f : float((time - custom_.opened) * 60);
  const float age = UseStaticLayout() ? 60.f : float((time - s.changed) * 60);
  float frame = book.PanelFrame(panel, elapsed, -1);
  book.Draw(panel, frame);
  int hit = -1;
  for (int i = 0; i < int(s.choices.size()); ++i) {
    auto p = book.Anchor(
        panel, "p_custom_sound_menu_" + LayerSuffix(i + 1) + "_c", frame);
    const auto& choices = s.choices[i];
    bool active = s.category == i;
    const auto name = "custom_sound_menu_" + LayerSuffix(i + 1);
    float sample =
        active ? book.Loop(name, age, false) : book.Marker(name, "ed_in");
    if (choices.empty())
      p.alpha *= .45f;
    book.Draw(name, sample, p);
    const auto label =
        active ? "p_sound_name_txt_02_c" : "p_sound_name_txt_01_c";
    auto text = p.Apply(book.Anchor(name, label, sample));
    if (choices.empty())
      continue;
    const int id = library_.ScopedHits(library_.song_->id)[i];
    const int index = s.browsing && active ? s.index : FindOption(choices, id);
    ui.Label(HitLabel(i, choices[index]), text.x, text.y, active ? 36 : 31,
             text.w, IM_COL32_WHITE, .5f, text.alpha);
    if (!s.browsing && ui.Hit(p, active ? 915 : 780, 94))
      hit = i;
  }
  if (hit >= 0) {
    ui.clicked = false;
    if (hit == s.category)
      HitKey(SDLK_RETURN);
    else {
      s.category = hit;
      s.changed = time;
      StopHitPreview();
      library_.MenuOperation("se_ft_sys_select_01");
    }
  }
  if (s.browsing)
    DrawHitCandidates(book, ui, time);
}

// 83/84 两套移动动画分别向上和向下移动卡片，普通行和焦点共用 06 号中心定位点。
// 触摸滑条只有两项，短列表不靠重复同名选项填满屏幕。
void RomMenu::State::DrawHitCandidates(AnimationBook& book, MenuOverlay& ui,
                                       double time) {
  const auto& s = sound_;
  const auto& choices = s.choices[s.category];
  const int count = int(choices.size());
  const float elapsed =
      UseStaticLayout() ? 150.f : float((time - s.opened) * 60);
  const float age = UseStaticLayout() ? 60.f : float((time - s.changed) * 60);
  std::string layout = elapsed < book.Length("sound_list_in")
                           ? "sound_list_in"
                           : "sound_list_loop";
  std::string slide = s.direction > 0 ? "sound_list_up" : "sound_list_down";
  const bool moving = s.direction && age < book.Length(slide) && count > 9;
  if (moving)
    layout = slide;
  float frame =
      moving ? age : std::fmod(elapsed, std::max(1.f, book.Length(layout)));
  const int center = s.index - (moving ? s.direction : 0);
  // footer_back 的上缘在设计画布 y=922。文字比 AET 晚提交，不能指望页脚
  // 自动遮住它；卡片、两套字体和鼠标命中均以同一原始锚点为界。
  auto footer = book.Anchor("footer_back", "footer_back", 0);
  const float edge =
      footer.h > 0 ? footer.y - footer.h * footer.sy * .5f : 922.f;
  const int bottom = std::clamp(int(edge * rom_menu_internal::kCanvasScale), 0,
                                sprites::kScreenH);
  const float limit = bottom / rom_menu_internal::kCanvasScale;
  canvas_.SetClip(0, bottom);
  int hit = -1;
  for (int slot = 1; slot <= 11; ++slot) {
    int offset = slot - 6;
    if (count <= 9 && (offset < -(count / 2) || offset >= (count + 1) / 2))
      continue;
    auto p = book.Anchor(
        layout, "p_custom_sound_se_list_" + LayerSuffix(slot) + "_c", frame);
    if (p.alpha <= .001f || p.y < 0 || p.y >= limit)
      continue;
    const int index = ((center + offset) % count + count) % count;
    const bool active = index == s.index;
    const char* row = "custom_sound_se_list";
    const float sample =
        active ? book.Loop(row, age, false) : book.Marker(row, "ed_in");
    book.Draw(row, sample, p);
    const auto label =
        active ? "p_custom_se_name_txt_sel_c" : "p_custom_se_name_txt_c";
    auto text = p.Apply(book.Anchor(row, label, sample));
    ui.draw_list->PushClipRect(ui.Position(0, 0), ui.Position(1920, limit),
                               true);
    ui.Label(HitLabel(s.category, choices[index]), text.x, text.y,
             active ? 34 : 28, text.w,
             active ? IM_COL32_WHITE : rom_menu_internal::kLabelInk, .5f,
             text.alpha);
    ui.draw_list->PopClipRect();
    if (ui.mouse_y >= 0 && ui.mouse_y < limit && ui.Hit(p, 620, 78))
      hit = index;
  }
  canvas_.SetClip(0, sprites::kScreenH);
  if (hit >= 0) {
    ui.clicked = false;
    if (hit == s.index)
      HitKey(SDLK_RETURN);
    else
      MoveHit(hit, 0);
  }
}
}  // namespace anydiva
