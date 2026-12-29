#include <algorithm>
#include <cmath>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include <imgui.h>

#include "menu/library.h"
#include "menu/menu_language.h"
#include "menu/rom_menu_state.h"
#include "pipeline/pipeline.h"

namespace anydiva {
namespace {
// 原版 66A350 每个 60 Hz 更新推进主菜单滚动 0.8 帧，入场与亮态仍为 1 帧。
constexpr float kMainScrollRate = .8f;
constexpr char kTitlePrompt[] = "press_a_button";
const std::string kMainButtons[]{
    "nsw_menu_selector_rhythmgame", "nsw_menu_selector_customize",
    "nsw_menu_selector_playlist",   "nsw_menu_selector_gallery",
    "nsw_menu_selector_eshop",      "nsw_menu_selector_option"};

enum class ShortcutBar { kMain, kSelector, kStart };

// PC 页脚按录帧中实际启用的操作从右到左排版。AET 同时含备用提示，
// 直接播放整个合成会多画方向键，并使后续鼠标区域与键帽错开。
SDL_Keycode DrawShortcuts(rom_menu_internal::AnimationBook& book,
                          rom_menu_internal::MenuOverlay& ui,
                          rom_menu_internal::LayoutAnchor row,
                          ShortcutBar bar) {
  struct Shortcut {
    const char* tile;
    std::string_view key;
    SDL_Keycode code;
  };

  // 7344 EID 810–886 的六项。各语言共用图块编号，图块宽度由各自的语言包决定。
  constexpr Shortcut kSelector[] = {{"keytxt_n_01", "Esc", SDLK_ESCAPE},
                                    {"keytxt_n_02", "Enter", SDLK_RETURN},
                                    {"keytxt_n_08", "R", SDLK_r},
                                    {"keytxt_n_10", "F1", SDLK_F1},
                                    {"keytxt_n_11", "T", SDLK_t},
                                    {"keytxt_n_06", "F2", SDLK_SLASH}};
  // 录屏 230 s、233 s，开始设置只显示四项。左右共用一个宽键帽，点两半分别切换。
  constexpr Shortcut kStart[] = {{"keytxt_n_01", "Esc", SDLK_ESCAPE},
                                 {"keytxt_n_02", "Enter", SDLK_RETURN},
                                 {"keytxt_n_13", "←→", SDLK_LEFT},
                                 {"keytxt_n_06", "F2", SDLK_SLASH}};
  constexpr Shortcut kMain[] = {{"keytxt_p_02", "Enter", SDLK_RETURN},
                                {"keytxt_p_21", "Esc", SDLK_ESCAPE}};
  std::span<const Shortcut> actions(kMain);
  if (bar == ShortcutBar::kSelector)
    actions = kSelector;
  if (bar == ShortcutBar::kStart)
    actions = kStart;
  const std::string layer =
      bar == ShortcutBar::kStart ? "key_help_pc_02" : "key_help_pc_01";
  const std::string cap = bar == ShortcutBar::kMain ? "keybs_p_" : "keybs_n_";
  auto anchor = [&](const Shortcut& action) {
    return row.Apply(
        book.Anchor(layer, book.Prefix() + action.tile + ".pic", 15));
  };
  for (const auto& action : actions) {
    if (!anchor(action).w || !book.HasTile(action.tile)) {
      book.Draw(layer, 15, row);
      return SDLK_UNKNOWN;
    }
  }
  const auto first = anchor(actions.front());
  float right = first.x + first.w * first.sx * .5f;
  SDL_Keycode hit = SDLK_UNKNOWN;
  for (const auto& action : actions) {
    auto label = anchor(action);
    label.x = right - label.w * label.sx * .5f;
    book.DrawTile(action.tile, label);
    // 半角字符进位 18 像素，两个全角箭头占 72 像素。不能用 UTF-8 字节数决定键宽。
    const bool arrows = action.code == SDLK_LEFT;
    const float width = 30.f + (arrows ? 72.f : 18.f * action.key.size());
    const float center = right - (label.w + 8 + width * .5f) * label.sx;
    auto piece = [&](const char* part, float offset, float w) {
      book.DrawTile(cap + part, {center + offset * label.sx, label.y, w, 38,
                                 label.sx, label.sy, label.alpha});
    };
    piece("r", width * .5f - 7, 14);
    piece("c", 0, width - 28);
    piece("l", 7 - width * .5f, 14);
    ui.Label(action.key, center, label.y,
             bar == ShortcutBar::kMain ? 32.f : 36.f, width - 16,
             rom_menu_internal::kLabelInk, .5f, label.alpha);
    const float left = center - width * .5f * label.sx;
    if (ui.clicked && label.alpha >= .25f && ui.mouse_x >= left &&
        ui.mouse_x <= right && std::abs(ui.mouse_y - label.y) <= 19 * label.sy)
      hit = arrows && ui.mouse_x >= center ? SDLK_RIGHT : action.code;
    right = left - 16 * label.sx;
  }
  return hit;
}
}  // namespace

using rom_menu_internal::kLabelInk;

// 原版 1AA196 和 6BEC6D 等待活动实例走到结束标记。标题使用独立的全速确认段。
// 未能读到完整标记时沿用原有 15 帧等待，不将整层长度误当确认时长。
float RomMenu::State::ConfirmationFrames() {
  if (page_ != Page::kTitle && page_ != Page::kMain)
    return 15;
  const bool title = page_ == Page::kTitle;
  auto& book = GetBook(title ? "nswgam_adv" : "nswgam_menu");
  const std::string name =
      title ? kTitlePrompt : kMainButtons[main_item_] + "_sel";
  const float first = book.Marker(name, "st_sp", -1);
  if (first < 0 || book.Marker(name, "ed_sp", -1) < first)
    return 15;
  return book.Clip(name, "st_sp", "ed_sp").FrameCount();
}

// 根据当前页共用 AET 帮助栏的动画时钟，键帽、文字和点击范围取同一帧锚点。
void RomMenu::State::DrawKeyHelp(AnimationBook& book, MenuOverlay& ui,
                                 float elapsed, float closing) {
  const auto bar = page_ == Page::kMain    ? ShortcutBar::kMain
                   : page_ == Page::kStart ? ShortcutBar::kStart
                                           : ShortcutBar::kSelector;
  const float clock =
      closing < 0
          ? book.Loop("key_help_anm", elapsed)
          : book.Clip("key_help_anm", "st_out", "ed_out").FrameAt(closing);
  const LayoutAnchor row = book.Length("key_help_anm")
                               ? book.Anchor("key_help_anm", "key_help", clock)
                               : LayoutAnchor{960, 1048};
  const auto key = DrawShortcuts(book, ui, row, bar);
  if (key != SDLK_UNKNOWN) {
    ui.clicked = false;
    if (key == SDLK_ESCAPE)
      library_.MenuOperation("se_ft_sys_cansel_01");
    HandleKey(key);
  }

  // 主菜单保留可点击的 ImGui 切换入口，选曲和开始设置仅保留 F7 快捷键。
  if (bar != ShortcutBar::kMain)
    return;
  book.DrawTile("keybs_p_l", {45, 1048, 14, 38});
  book.DrawTile("keybs_p_c", {58, 1048, 14, 38});
  book.DrawTile("keybs_p_r", {71, 1048, 14, 38});
  ui.Label("F7", 58, 1048, 23, 36, kLabelInk);
  ui.Label("ImGui", 95, 1048, 27, 125, IM_COL32(255, 150, 209, 255), 0);
}

// 主菜单到选曲页共用底层背景时钟。封面透明期间继续播放原来的背景，避免露出清屏色。
void RomMenu::State::DrawBackground() {
  auto& bg = GetBook("nswgam_menubg");
  float page_frame =
      UseStaticLayout() ? 150.f : float((Now() - background_opened_) * 60);
  for (auto name : {"nswgam_cmnbg_bg", "rote_box", "bg_loop_obj",
                    "bg_loop_obj2", "bg_loop_obj3", "bg_loop_colorbox",
                    "bg_loop_box", "bg_loop_collar", "nswgam_cmnbg_bg_eff"})
    bg.Draw(name, bg.Loop(name, page_frame));
}

// 辅助菜单只读取当前画质状态，不直接访问渲染设备。
void RomMenu::State::DrawAuxiliaryPanel(const PipelineSettings& quality,
                                        int msaa) {
  DrawBackground();
  const auto size = ImGui::GetIO().DisplaySize;
  const char* title = page_ == Page::kGalleryTop ? "画廊"
                      : page_ == Page::kTheater  ? "宣传剧场"
                      : page_ == Page::kPlaylist ? "MV 播放列表"
                      : page_ == Page::kOptions  ? "设置"
                                                 : "本地内容";
  ImGui::SetNextWindowPos({size.x * .5f, size.y * .5f}, ImGuiCond_Always,
                          {.5f, .5f});
  ImGui::SetNextWindowSize({std::min(560.f, size.x - 24), 0});
  ImGui::SetNextWindowSizeConstraints({0, 0}, {size.x - 16, size.y - 16});
  ImGui::SetNextWindowBgAlpha(.97f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {20, 16});
  const auto flags = ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoDecoration |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove;
  bool launch = false, back = false;
  if (ImGui::Begin("ROM 辅助菜单###MenuPanel", nullptr, flags)) {
    ImGui::TextColored({.34f, .88f, .9f, 1.f}, "%s", title);
    ImGui::Separator();
    if (page_ == Page::kGalleryTop || page_ == Page::kTheater) {
      constexpr const char* sections[]{"游玩记录", "本地排名", "键盘教程",
                                       "宣传剧场", "制作人员", "版权信息"};
      constexpr const char* films[]{"MEGA39s+", "Arcade", "Arcade Version B",
                                    "Arcade Future Tone",
                                    "Arcade Future Tone with Photo Studio"};
      int& selected =
          page_ == Page::kGalleryTop ? gallery_section_ : film_index_;
      const int count = page_ == Page::kGalleryTop ? int(std::size(sections))
                                                   : int(std::size(films));
      for (int i = 0; i < count; ++i) {
        if (ImGui::Selectable(
                page_ == Page::kGalleryTop ? sections[i] : films[i],
                selected == i, 0, {0, 32})) {
          selected = i;
          launch = true;
        }
      }
      ImGui::TextDisabled("↑ ↓ 选择    Enter %s",
                          page_ == Page::kGalleryTop ? "打开" : "播放");
    } else if (page_ == Page::kPlaylist) {
      int n = int(library_.queue_.size());
      queue_index_ = std::clamp(queue_index_, 0, std::max(0, n - 1));
      if (!n)
        ImGui::TextWrapped(
            "播放列表为空。按 Enter 选择并登记歌曲，也可以在选曲时按 A / L3 加入。");
      else {
        ImGui::Text("共 %d 首    Q / E 排序    A / L3 移除    Ctrl+Delete 清空",
                    n);
        if (ImGui::BeginChild("##queue", {0, std::min(252.f, size.y * .42f)})) {
          for (int i = 0; i < n; ++i) {
            const auto* s = library_.rom_.Find(library_.queue_[i]);
            if (!s)
              continue;
            ImGui::PushID(i);
            std::string name = std::to_string(i + 1) + "    " + s->title;
            if (ImGui::Selectable(name.c_str(), i == queue_index_, 0, {0, 28}))
              queue_index_ = i;
            if (follow_queue_ && queue_index_ == i && !ImGui::IsItemVisible())
              ImGui::SetScrollHereY();
            ImGui::PopID();
          }
        }
        ImGui::EndChild();
        follow_queue_ = false;
      }
      launch = ImGui::Button(
          n ? "从所选曲目连续播放    Enter" : "前往选曲    Enter", {-1, 38});
      if (n) {
        if (ImGui::Button("移除曲目"))
          HandleKey(SDLK_DELETE);
        ImGui::SameLine();
        if (ImGui::Button("登记    Ins"))
          StartRegistration();
        ImGui::SameLine();
        if (ImGui::Button("上移"))
          MoveQueueItem(-1);
        ImGui::SameLine();
        if (ImGui::Button("下移"))
          MoveQueueItem(1);
        ImGui::SameLine();
        if (ImGui::Button("清空播放列表"))
          library_.AskClearQueue();
      }
    } else if (page_ == Page::kOptions) {
      ImGui::Text("渲染风格    %s",
                  library_.toon_ ? "Mega Mix" : "Future Tone");
      const auto& q = quality;
      ImGui::Text("抗锯齿    %s    超采样    %.1fx",
                  q.aa == 0   ? "MLAA"
                  : q.aa == 1 ? "FXAA"
                              : "关闭",
                  1. + q.scale * .5);
      ImGui::Text("多重采样    %s", msaa == 4   ? "4x"
                                    : msaa == 2 ? "2x"
                                                : "关闭");
      ImGui::Text("%s全曲校准    %+d ms",
                  library_.ArcadeController() ? "街机" : "普通",
                  library_.PlaybackOffset());
      ImGui::Text("自动试听    %s", library_.auto_preview_ ? "开启" : "关闭");
      ImGui::Text("背景音乐    %s",
                  library_.kBgmThemes[library_.selector_theme_ + 1]);
      ImGui::Text(
          "菜单音乐 %.0f%%    音效 %.0f%%    打击音 %.0f%%    演出 %.0f%%",
          library_.bgm_volume_ * 100, library_.se_volume_ * 100,
          library_.button_volume_ * 100, library_.stage_volume_ * 100);
      ImGui::TextDisabled("Ctrl+F3    手柄与按键映射");
      launch = ImGui::Button("演出、画质、声音与输入设置    Enter", {-1, 38});
    } else {
      ImGui::Text("已挂载本地 ROM    %d 首曲目    %d 个舞台",
                  int(library_.rom_.songs.size()), library_.rom_.stage_count);
      auto root = library_.rom_.root.u8string();
      ImGui::TextWrapped("%s", reinterpret_cast<const char*>(root.c_str()));
      ImGui::TextWrapped(
          "当前为离线模式。未接入在线商店，可在曲库中查看已安装的内容。");
      launch = ImGui::Button("查看曲库    Enter", {-1, 38});
    }
    ImGui::Separator();
    back = ImGui::Button("返回    Esc", {120, 32});
    ImGui::SameLine();
    if (ImGui::Button("ImGui 曲库    F7", {175, 32}))
      switch_menu_ = true;
  }
  ImGui::End();
  ImGui::PopStyleVar();
  if (back)
    HandleKey(SDLK_ESCAPE);
  else if (launch)
    Press();
}

// 原版 7513 滚动到 1.6 帧时只提交原角色。等列表落位才切换装饰，连续按键不会叠出多张半透明人物。
void RomMenu::State::DrawMainArtwork(AnimationBook& book, float elapsed,
                                     float focus_age, bool moving) {
  static const std::string kFaces[]{
      "chara_mainmenu_rhythmgame", "chara_mainmenu_custom",
      "chara_mainmenu_playlist",   "chara_mainmenu_gallery",
      "chara_mainmenu_eshop",      "chara_mainmenu_option"};
  if (!moving && artwork_index_ != main_item_) {
    outgoing_artwork_ = artwork_index_;
    artwork_index_ = main_item_;
    artwork_start_frame_ = elapsed - std::max(0.f, focus_age);
  }
  const auto age = elapsed - artwork_start_frame_;
  if (!moving && outgoing_artwork_ != artwork_index_) {
    const auto out = book.Clip(kFaces[outgoing_artwork_], "st_out", "ed_out");
    if (age < out.FrameCount())
      book.Draw(kFaces[outgoing_artwork_], out.FrameAt(age));
  }
  const float clock =
      moving ? std::max(age, book.Marker(kFaces[artwork_index_], "st_lp"))
             : age;
  book.Draw(kFaces[artwork_index_], book.Loop(kFaces[artwork_index_], clock));
}

// 6BE4C3～6BE583 用菜单音乐主题注册右上角曲名。基础 ROM 的 FT 条目只有空定位点，
// 缺图时借用同一已安装语言包的整套 AET 与 SPR，避免把外部图片套到不同尺寸的布局。
void RomMenu::State::DrawMusicCredit(AnimationBook& main, float elapsed) {
  static constexpr const char* kLayers[]{
      "result_c_right_first", "result_c_right_verb", "result_c_right"};
  static constexpr const char* kPictures[]{
      "bgm_c_light_first", "bgm_c_light_verb", "bgm_c_light_ft"};
  const int theme =
      library_.selector_theme_ >= 0 ? library_.selector_theme_ : 1;
  auto& source = credit_books_[theme];
  if (!source) {
    source = &main;
    if (!main.HasTile(kPictures[theme]))
      for (auto pack : kMenuLanguages) {
        if (pack.code == locale_.Language())
          continue;
        MenuLocale other(library_.rom_, pack.code);
        if (!other.HasPair("nswgam_menu"))
          continue;
        try {
          auto& candidate = other.OpenPair(
              "nswgam_menu", [&](const Rom& rom) -> AnimationBook& {
                auto key = "credit_" + std::string(pack.code);
                return books_.try_emplace(key, canvas_, "nswgam_menu", rom)
                    .first->second;
              });
          if (candidate.HasTile(kPictures[theme]) &&
              candidate.Length(kLayers[theme]) > 0) {
            source = &candidate;
            break;
          }
        } catch (const std::runtime_error&) {
          // 当前语言仍可用。损坏的可选曲名包不影响输入和其他原始图层。
        }
      }
  }
  source->Draw(kLayers[theme], source->Loop(kLayers[theme], elapsed));
}

// 标题或主菜单的动画与点击共用同一帧，confirmed 小于零时尚未开始确认。
void RomMenu::State::DrawFront(MenuOverlay& ui, float page_frame, float age,
                               float confirmed) {
  if (page_ == Page::kTitle) {
    auto& title = GetBook("nswgam_adv");
    for (auto name :
         {"nswgam_adv_bg", "rote_box__f", "bg_loop_obj", "bg_loop_obj2",
          "bg_loop_obj3", "bg_loop_obj_note__f", "bg_loop_colorbox__f",
          "bg_loop_collar", "bg_loop_stick", "bg_loop_box__f", "light01c__f",
          "copylight", "bg_loop_belt__f", "39s_logo"})
      title.Draw(name, title.Loop(name, page_frame));
    // 1A9F24 仅为待机提示设置半速。1AA20E 重建确认实例时恢复单位步长。
    title.Draw(kTitlePrompt,
               confirmed < 0 ? title.LoopAtStep(kTitlePrompt, page_frame, .5f)
                             : title.ConfirmFrame(kTitlePrompt, confirmed));
    ui.Label("F7    ImGui", 1870, 1033, 28, 220, kLabelInk, 1);
    if (ui.clicked)
      Press();
    return;
  }
  DrawBackground();
  auto& book = GetBook("nswgam_menu");
  // 66A4C0 按 p_menu_list%02d_a 查询。GPU 7513 在滚动 1.6 帧时仍只提交
  // 六个 A 槽，布局内有透明度的 05_b 是边界辅助点，不应重复绘制在线商店。
  static const std::string kSlots[]{"p_menu_list01_a", "p_menu_list02_a",
                                    "p_menu_list03_a", "p_menu_list04_a",
                                    "p_menu_list05_a", "p_menu_list06_a"};
  static_assert(std::size(kSlots) == std::size(kMainButtons));
  const bool prompt = library_.confirm_exit_;
  if (native_exit_ && !prompt)
    main_loop_resumed_ = Now();
  if (selection_moved_ > main_loop_resumed_ || confirmed >= 0)
    main_loop_resumed_ = -1;
  const std::string scroll =
      scroll_direction_ > 0 ? "menu_list_up" : "menu_list_down";
  const auto move = book.Clip(scroll, "st_sp", "ed_sp");
  const auto intro = book.Clip("menu_list_in", "st_in", "ed_in");
  const float scroll_age = age * kMainScrollRate;
  const bool moving = scroll_direction_ && scroll_age < move.FrameCount() &&
                      confirmed < 0 && !prompt;
  const float focus_age =
      age - (scroll_direction_ ? move.FrameCount() / kMainScrollRate : 0.f);
  DrawMainArtwork(book, page_frame, focus_age, moving);
  const bool entering = !prompt && !scroll_direction_ &&
                        page_frame < intro.FrameCount() && confirmed < 0 &&
                        previous_main_item_ == main_item_;
  std::string layout =
      moving ? scroll : (entering ? "menu_list_in" : "menu_list_loop");
  float sample = moving     ? move.FrameAt(scroll_age)
                 : entering ? intro.FrameAt(page_frame)
                            : book.Loop(layout, page_frame);
  int hit = -1;
  float nearest = 1080;
  for (int pass : {0, 1})
    for (int k = 0; k < int(std::size(kSlots)); ++k) {
      int i = ((moving ? previous_main_item_ : main_item_) + k) %
              int(std::size(kMainButtons));
      if ((!moving && i == main_item_) != bool(pass))
        continue;
      auto p = book.Anchor(layout, kSlots[k], sample);
      if (p.alpha <= .001f)
        continue;
      auto first = canvas_.Commands().size();
      if (pass) {
        auto name = kMainButtons[i] + "_sel";
        // 6BE99B 后主菜单失去焦点，退出询问背后的亮态停在 ed_sp。
        // 恢复时预设 3 只播放循环。普通移焦仍从入场段开始。
        float frame = book.Loop(name, focus_age);
        if (prompt)
          frame = book.Clip(name, "st_sp", "ed_sp").last;
        else if (confirmed >= 0)
          frame = book.ConfirmFrame(name, confirmed);
        else if (main_loop_resumed_ >= 0)
          frame =
              book.Loop(name, float((Now() - main_loop_resumed_) * 60), false);
        book.DrawSegment("nsw_menu_selector_selecting", name, frame, p);
      } else
        book.Draw(kMainButtons[i], book.Loop(kMainButtons[i], page_frame), p);
      float distance = std::abs(ui.mouse_y - p.y);
      if (ui.Hit(p) && ui.mouse_y < 922 && distance < nearest &&
          canvas_.HitButton(first, ui.mouse_x, ui.mouse_y)) {
        hit = i;
        nearest = distance;
      }
    }
  // 6C1240 以优先级 11 / 15 提交底栏两层，均盖在 8 / 9 的菜单行和人物之上。
  book.Draw("footer_back", book.Loop("footer_back", page_frame));
  DrawMusicCredit(book, page_frame);
  book.Draw("nsw_menu_fotter", book.Loop("nsw_menu_fotter", page_frame));
  DrawKeyHelp(book, ui, page_frame);
  if (hit == main_item_)
    Press();
  else if (hit >= 0) {
    library_.MenuOperation("se_ft_sys_select_01");
    SelectMainItem(hit);
  }
}

// 原版 7665 的退出确认来自 dialog_01，两个按钮分别挂在 03、04 锚点。
// 只接管标题和主菜单上的退出窗口。缺失必要入口时沿用曲库的 ImGui 确认框。
bool RomMenu::State::DrawExitPrompt(const MenuOverlay& ui, double time) {
  if (!library_.confirm_exit_ ||
      (page_ != Page::kTitle && page_ != Page::kMain)) {
    exit_opened_ = exit_closing_ = -1;
    return false;
  }
  auto& book = GetBook("nswgam_menu");
  const std::string dialog = "dialog_01";
  if (!book.Length(dialog) || !book.Length("cmn_menu_yes") ||
      !book.Length("cmn_menu_no"))
    return false;
  const bool opened_now = exit_opened_ < 0;
  if (opened_now)
    exit_opened_ = time;
  if (!library_.dismiss_)
    exit_closing_ = -1;
  if (library_.dismiss_ && exit_closing_ < 0)
    exit_closing_ = time;
  float elapsed = UseStaticLayout() ? 30.f : float((time - exit_opened_) * 60);
  float closing = exit_closing_ < 0 ? -1.f : float((time - exit_closing_) * 60);
  auto out = book.Clip(dialog, "st_out", "ed_out");
  if (closing >= 0 && (UseStaticLayout() || closing >= out.FrameCount())) {
    exit_opened_ = exit_closing_ = -1;
    library_.confirm_exit_ = library_.dismiss_ = false;
    return true;
  }
  // 6BE8AD 为对话框指定预设 1，保持入场末帧。两个按钮有各自的亮态循环。
  const float frame = book.PanelFrame(dialog, elapsed, closing);
  const auto yes = book.Anchor(dialog, "p_submenu_03_c", frame);
  const auto no = book.Anchor(dialog, "p_submenu_04_c", frame);
  if (!yes.w || !no.w)
    return false;
  book.Draw(dialog, frame);
  for (bool accept : {false, true}) {
    const std::string layer = accept ? "cmn_menu_yes" : "cmn_menu_no";
    float pulse =
        accept == library_.exit_yes_ ? book.Loop(layer, elapsed, false) : 0.f;
    book.Draw(layer, pulse, accept ? yes : no);
  }
  // 触发退出询问的右键已在 HandlePointer 消费，不能再把同次按下当成取消。
  if (!opened_now && closing < 0 && !ImGui::GetIO().WantCaptureMouse) {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
      library_.AnswerPrompt(false);
    else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      if (yes.Hit(ui.mouse_x, ui.mouse_y))
        library_.AnswerPrompt(true);
      else if (no.Hit(ui.mouse_x, ui.mouse_y))
        library_.AnswerPrompt(false);
    }
  }
  return true;
}

}  // namespace anydiva
