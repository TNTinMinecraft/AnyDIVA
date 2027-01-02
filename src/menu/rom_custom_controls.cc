#include <algorithm>
#include <array>
#include <cmath>
#include <string>

#include "gameplay/hud_rom.h"
#include "menu/library.h"
#include "menu/rom_menu_state.h"

namespace anydiva {
namespace {
using rom_menu_internal::LayerSuffix;

// PC 的八行顺序与图集编号不同。18 是街机控制器，03 是其他平台的陀螺仪。
enum Row {
  kButtons,
  kChords,
  kArcade,
  kVibration,
  kVoice,
  kSymbols,
  kMarks,
  kTiming,
  kCount
};

constexpr int kVisible = 7;
constexpr std::array<int, kCount> kArtwork{1, 2, 18, 4, 5, 6, 7, 8};
constexpr std::array<int, kCount> kHelp{0xc1, 0xc2, 0xd6, 0xc3,
                                        0xc4, 0xc5, 0xc6, 0xc7};

// 菜单与演奏共用按键方向表。显示顺序是上、左、下、右。图集中 SWICH 为原始拼写，
// Xbox 的 X 与另一组共用贴图，方向组合中下、右两项也共用 PS 图块。
void DrawSymbols(rom_menu_internal::AnimationBook& book,
                 rom_menu_internal::MenuOverlay& ui,
                 rom_menu_internal::LayoutAnchor value, int style) {
  constexpr std::array<int, 4> kOrder{0, 3, 2, 1};
  constexpr const char* kBase[][4] = {
      {"ps_sankaku", "ps_maru", "ps_batsu", "ps_shikaku"},
      {"swich_x", "swich_a", "swich_b", "swich_y"},
      {"xbox_y", "xbox_b", "xbox_a", "swich_x"}};
  constexpr const char* kArrow[][4] = {{"ps_t", "ps_r", "ps_b", "ps_l"},
                                       {"swich_t", "ps_r", "ps_b", "swich_l"},
                                       {"xbox_t", "ps_r", "ps_b", "xbox_l"}};
  constexpr const char* kLetters[][4] = {{"△", "○", "×", "□"},
                                         {"X", "A", "B", "Y"},
                                         {"Y", "B", "A", "X"},
                                         {"↑", "→", "↓", "←"}};
  for (int i = 0; i < 4; ++i) {
    int lane = kOrder[i], family = HudRom::IconFamily(style);
    int arrow = HudRom::IconDirection(style, lane);
    auto tile = std::string("melody_") +
                (arrow ? kArrow[arrow - 1][lane] : kBase[family][lane]);
    // 动态文字槽自身还带字号缩放，旋律图块按设计画布大小排布。
    auto icon = value;
    icon.sx = icon.sy = 1.f;
    icon.x += (i - 1.5f) * 38.f;
    icon.w = icon.h = 42;
    if (book.HasTile(tile))
      book.DrawTile(tile, icon);
    else
      ui.Label(kLetters[arrow ? 3 : family][lane], icon.x, icon.y, 29, 36,
               IM_COL32_WHITE, .5f, value.alpha);
  }
}
}  // namespace

// 独立于当前演出位。使用配置的判定偏移作为调整草稿的初始值。
void RomMenu::State::OpenCustomControls() {
  controls_ = {};
  controls_.changed = Now();
  CustomGo(CustomStep::kControls);
}

// 64EE97 按更新间隔逐次截断到整数微秒，不把整轮秒数直接换算成点击时间。
// 确认边沿与提示音使用相同的 ROM 按钮 A，不跟随当前曲目的自定义音色。
void RomMenu::State::AdvanceTiming(double now, bool confirm) {
  auto& c = controls_;
  if (!c.measuring)
    return;
  constexpr double kMaxDelta = menu_settings::TimingAdjust::kEndUs + 1;
  const double delta = std::clamp((now - c.last_update) * 1e6, 0., kMaxDelta);
  c.last_update = now;
  if (c.timing.Advance(int(delta), confirm) && library_.menu_audio_ &&
      !library_.opts_.check && !library_.opts_.muted)
    library_.menu_audio_->PreviewHit(0, 0);
  if (c.timing.Finished()) {
    c.offset = c.timing.ResultMs();
    c.measuring = false;
  }
}

// 两项偏移独立编辑，确认时一并写回。简易测量只适用于普通全曲偏移。
void RomMenu::State::AdjustTimingKey(SDL_Keycode key) {
  auto& c = controls_;
  const bool accept = key == SDLK_RETURN || key == SDLK_KP_ENTER;
  const auto* song = library_.song_;
  if (c.measuring) {
    if (key == SDLK_ESCAPE) {
      StopHitPreview();
      c.measuring = false;
      c.timing = {};
    } else if (accept || key == SDLK_SPACE || key == SDLK_D) {
      AdvanceTiming(Now(), true);
    }
    return;
  }
  if (key == SDLK_ESCAPE || accept) {
    if (accept) {
      auto& settings = library_.rhythm_display_;
      (c.arcade ? settings.arcade_offset : library_.offset) = c.offset;
      if (song)
        library_.ApplyRhythm(song->id, c.song_offset, settings.assist);
    }
    c.adjusting = false;
    library_.MenuOperation(accept ? "se_ft_sys_enter_01"
                                  : "se_ft_sys_cansel_01");
    return;
  }
  int& ms = c.song ? c.song_offset : c.offset;
  if ((key == SDLK_TAB || key == SDLK_UP || key == SDLK_DOWN) && song) {
    c.song = !c.song;
  } else if (key == SDLK_LEFT || key == SDLK_RIGHT) {
    ms = ClampTimingMs(ms + (key == SDLK_LEFT ? -1 : 1));
  } else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
    ms = ClampTimingMs(ms + (key == SDLK_PAGEUP ? 10 : -10));
  } else if (key == SDLK_DELETE) {
    ms = 0;
  } else if (key == SDLK_SPACE && !c.song && !c.arcade) {
    c.measuring = true;
    c.timing = {};
    c.last_update = Now();
  }
}

// 同押行保留 Enter 跳转至组合键映射，左右键切换判定辅助。
void RomMenu::State::CustomControlsKey(SDL_Keycode key) {
  auto& c = controls_;
  auto& settings = library_.rhythm_display_;
  const bool accept = key == SDLK_RETURN || key == SDLK_KP_ENTER;
  const int step = key == SDLK_LEFT ? -1 : key == SDLK_RIGHT ? 1 : 0;
  if (c.adjusting)
    return AdjustTimingKey(key);
  if (key == SDLK_ESCAPE) {
    CustomGo(CustomStep::kHome);
    library_.MenuOperation("se_ft_sys_cansel_01");
    return;
  }
  if (key == SDLK_F2 || key == SDLK_SLASH) {
    ShowHint(std::string(
        option_text_.Lookup(kHelp[c.focus], "↑↓ 选择   ←→ 调整   Enter 确认")));
    return;
  }
  if (key == SDLK_UP || key == SDLK_DOWN || key == SDLK_HOME ||
      key == SDLK_END) {
    const int next = (c.focus + (key == SDLK_UP ? -1 : 1) + kCount) % kCount;
    c.focus = key == SDLK_HOME ? 0 : key == SDLK_END ? kCount - 1 : next;
    c.first = std::clamp(c.first, c.focus - kVisible + 1, c.focus);
    c.changed = Now();
    library_.MenuOperation("se_ft_sys_select_01");
    return;
  }
  if (!step && !accept && key != SDLK_SPACE)
    return;
  if (c.focus == kChords && step) {
    settings.assist = !settings.assist;
  } else if (c.focus == kArcade) {
    settings.arcade_controller = !settings.arcade_controller;
    if (settings.arcade_controller)
      ShowHint(std::string(option_text_.Lookup(
          0xd7, "双摇杆切换为触摸滑条输入，普通手柄请关闭此设置。")));
  } else if (c.focus == kVoice) {
    settings.sing_on_miss = !settings.sing_on_miss;
  } else if (c.focus == kVibration) {
    settings.vibration = !settings.vibration;
  } else if (c.focus == kSymbols) {
    settings.rhythm_icons =
        (settings.rhythm_icons + (step < 0 ? -1 : 1) + HudRom::kIconStyles) %
        HudRom::kIconStyles;
  } else if (c.focus == kMarks) {
    settings.clear_marks = (settings.clear_marks + (step < 0 ? 2 : 1)) % 3;
  } else if (step) {
    return;
  } else if (c.focus == kTiming) {
    c.adjusting = true;
    c.arcade = settings.arcade_controller;
    c.offset = c.arcade ? settings.arcade_offset : library_.offset;
    c.song = false;
    c.song_offset =
        library_.song_ ? library_.SongOffset(library_.song_->id) : 0;
    c.timing = {};
    c.measuring = false;
    c.changed = Now();
  } else if (library_.open_assignment_) {
    library_.open_assignment_(c.focus == kChords);
  }
  library_.MenuOperation("se_ft_sys_enter_01");
}

// 录像中的原始列表有七个可见锚点。将按钮挂到父层后再定位数值和点击区，
// 使进场动画、窗口缩放和移动光标使用相同坐标。
void RomMenu::State::DrawCustomControls(AnimationBook& book, MenuOverlay& ui,
                                        double time) {
  auto& c = controls_;
  const auto& settings = library_.rhythm_display_;
  const float elapsed =
      UseStaticLayout() ? 150.f : float((time - custom_.opened) * 60);
  const float age = UseStaticLayout() ? 60.f : float((time - c.changed) * 60);
  const std::string panel = "setting_menu_bg_arcade_base_in";
  float frame = book.PanelFrame(panel, elapsed, -1);
  book.Draw(panel, frame);
  book.Draw("setting_notice_txt", book.Loop("setting_notice_txt", elapsed));
  // 两个根层已经含画布中心平移。滑块时间轴逐帧增加可见长度，沿斜边移动一个隐藏行。
  book.Draw("menulist_scrl_bar_base",
            book.Loop("menulist_scrl_bar_base", elapsed));
  const float extent = book.Length("menulist_scrl_bar");
  const float row_height = extent / float(kCount);
  book.Draw("menulist_scrl_bar", std::max(0.f, kVisible * row_height - 1),
            {row_height * .3f * c.first, row_height * c.first});
  for (int slot = 0; slot < kVisible; ++slot) {
    int row = c.first + slot;
    auto p = book.Anchor(panel, "p_config_menu_" + LayerSuffix(slot + 1) + "_c",
                         frame);
    const auto name = "main_base_" + LayerSuffix(kArtwork[row]);
    bool focus = c.focus == row;
    const float sample =
        focus ? book.Loop(name, age, false) : book.Marker(name, "ed_in");
    book.Draw(name, sample, p);
    auto value = p.Apply(book.Anchor(name, "p_opt_txt_03_c", sample));
    std::string_view text;
    if (row == kVibration || row == kArcade || row == kChords) {
      const bool enabled = row == kChords      ? settings.assist
                           : row == kVibration ? settings.vibration
                                               : settings.arcade_controller;
      text = option_text_.Lookup(enabled ? 0xac : 0xad, enabled ? "ON" : "OFF");
    }
    if (row == kMarks)
      text = option_text_.Lookup(0xae + settings.clear_marks, "ALL");
    if (row == kVoice)
      text = option_text_.Lookup(settings.sing_on_miss ? 0xaa : 0xab,
                                 settings.sing_on_miss ? "ON" : "OFF");
    if (row == kSymbols)
      DrawSymbols(book, ui, value, settings.rhythm_icons);
    if (!text.empty())
      ui.Label(text, value.x, value.y, 32, 158, IM_COL32_WHITE, .5f,
               value.alpha);
    if (!c.adjusting && ui.Hit(p, focus ? 880 : 725, 94)) {
      ui.clicked = false;
      if (focus)
        CustomControlsKey(ui.mouse_x > p.x + 65 && ui.mouse_x < p.x + 185
                              ? SDLK_LEFT
                              : SDLK_RETURN);
      else {
        c.focus = row;
        c.changed = time;
        library_.MenuOperation("se_ft_sys_select_01");
      }
    }
  }
  if (c.adjusting)
    DrawTiming(ui, time);
}

// 中线表示 2 秒采样中心，两侧颜色标出有效区间。时钟来自本轮整数微秒累计值。
void RomMenu::State::DrawTiming(MenuOverlay& ui, double time) {
  auto& c = controls_;
  const auto point = [&ui](float x, float y) { return ui.Position(x, y); };
  ui.draw_list->AddRectFilled(point(1160, 220), point(1840, 806),
                              IM_COL32(15, 34, 65, 239), 9 * ui.scale);
  constexpr auto kAccent = IM_COL32(111, 241, 255, 255);
  const auto signed_ms = [](int value) {
    return (value > 0 ? "+" : "") + std::to_string(value) + " ms";
  };
  if (c.measuring) {
    AdvanceTiming(time, ui.clicked);
    ui.clicked = false;
  }
  if (c.measuring) {
    const auto& timer = c.timing;
    ui.Label("简易校准    " + std::to_string(timer.Round()) + " / 3", 1500, 300,
             45, 620);
    ui.Label(timer.Taken() ? "已记录" : "光点到中线时按 Enter 或单击", 1500,
             395, 35, 620, kAccent);
    // 最后一秒内光点在标尺上移动，超过中线 400 ms 后进入下一轮。
    const auto position = [](int us) {
      return 1500.f + (us - menu_settings::TimingAdjust::kTargetUs) * .0005f;
    };
    ui.draw_list->AddRectFilled(point(position(1'850'000), 476),
                                point(position(2'150'000), 522),
                                IM_COL32(128, 222, 255, 65));
    ui.draw_list->AddLine(point(1220, 499), point(1780, 499), IM_COL32_WHITE,
                          3 * ui.scale);
    ui.draw_list->AddLine(point(1500, 449), point(1500, 546), IM_COL32_WHITE,
                          4 * ui.scale);
    ui.draw_list->AddCircleFilled(
        point(std::max(1220.f, position(timer.ElapsedUs())), 499),
        17 * ui.scale, IM_COL32(255, 102, 181, 255));
    ui.Label("有效样本    " + std::to_string(timer.Valid()) + " / 3", 1500, 620,
             34, 625);
    ui.Label("Esc 停止测量", 1500, 724, 31, 625);
    return;
  }
  ui.Label("判定调整", 1500, 285, 44, 625);
  auto row = [&](bool song, float y, std::string label, int ms) {
    const bool selected = song == c.song;
    const auto color = selected ? kAccent : IM_COL32_WHITE;
    ui.Label(label, 1220, y, 32, 284, color, 0);
    ui.Label("−", 1520, y, 40, 50, color);
    ui.Label(signed_ms(ms), 1635, y, 35, 155, color);
    ui.Label("+", 1750, y, 40, 50, color);
    if (ui.Hit({1500, y, 610, 55})) {
      ui.clicked = false;
      c.song = song;
      if (std::abs(ui.mouse_x - 1520) < 30 || std::abs(ui.mouse_x - 1750) < 30)
        AdjustTimingKey(ui.mouse_x < 1635 ? SDLK_LEFT : SDLK_RIGHT);
    }
  };
  row(false, 358, c.arcade ? "街机全曲" : "普通全曲", c.offset);
  if (library_.song_)
    row(true, 426, "单曲 PV " + std::to_string(library_.song_->id),
        c.song_offset);
  ui.Label("合计    " + signed_ms(c.offset + c.song_offset), 1500, 504, 40,
           625);
  ui.Label("↑ ↓ 选择    ← → 微调    Delete 清零", 1500, 568, 29, 625);
  if (c.timing.Finished())
    ui.Label("测量结果    " + signed_ms(c.timing.ResultMs()) + "    有效 " +
                 std::to_string(c.timing.Valid()) + " / 3",
             1500, 618, 29, 625);
  if (!c.song && !c.arcade) {
    ui.Label("空格    三轮简易校准", 1500, 671, 33, 625, kAccent);
    if (ui.Hit({1500, 671, 530, 48})) {
      ui.clicked = false;
      AdjustTimingKey(SDLK_SPACE);
    }
  }
  ui.Label("Enter 保存", 1340, 748, 31, 262);
  ui.Label("Esc 放弃", 1660, 748, 31, 262);
  if (ui.Hit({1500, 748, 610, 60})) {
    ui.clicked = false;
    AdjustTimingKey(ui.mouse_x < 1500 ? SDLK_RETURN : SDLK_ESCAPE);
  }
}
}  // namespace anydiva
