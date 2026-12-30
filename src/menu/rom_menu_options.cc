#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <string>
#include <utility>

#include <SDL.h>
#include <imgui.h>

#include "menu/library.h"
#include "menu/rom_menu_state.h"
#include "menu/settings_layout.h"
#include "pipeline/pipeline.h"
#include "pipeline/render.h"

namespace anydiva {
namespace {
using Action = OptionMenu::Action;
using Dialog = OptionMenu::Dialog;
using Panel = OptionMenu::Page;
using rom_menu_internal::LayerSuffix;

constexpr const char* kTop[] = {"sound",  "display",     "graphic",
                                "npr__f", "autosave__f", "save"};
// 帮助条的实测 ID 与子项素材编号不一致，见 OptionMenu::6C2D70。
constexpr int kHelpIds[][6] = {{0xcc, 0xe0, 0xe6, 0xee, 0xcf, 0xd0},
                               {0x110, 0xdc, 0xdd, 0xde, 0xdf},
                               {0xe1, 0xe2, 0xe3},
                               {0xe7, 0xe8, 0xe9, 0xeb, 0xed}};
constexpr const char* kHelp[][6] = {
    {"选择输出设备、菜单主题和音量", "选择显示器、窗口模式和分辨率",
     "调整渲染比例、抗锯齿、阴影和反射",
     "切换角色的 Future Tone 或 MEGA39's 外观",
     "自动保存本地设置、歌单与换装选择", "将当前设置写入本地配置文件"},
    {"为菜单、演出和按键音选择输出设备", "切换菜单音乐主题", "调整背景音乐音量",
     "调整打击音量", "调整系统操作音量"},
    {"选择输出画面的显示器", "窗口、无边框桌面或独占全屏",
     "设置窗口或独占全屏的像素尺寸"},
    {"选择画质预设，修改单项后显示实际匹配的方案",
     "调整三维画面比例，保留原始菜单分辨率", "选择 MLAA 或 FXAA",
     "调整阴影图精度", "调整平面反射精度"}};

// 原版显示器名仅提供编号模板。只允许替换第一个字面 %d，不能把语言包内容交给 printf。
std::string DisplayValue(const OptionMenu& options, const OptionText& text,
                         int row) {
  const auto& d = options.Draft();
  auto value = options.Value(row);
  int id = -1;
  if (options.Current() == Panel::kTop) {
    if (row == 3)
      id = d.toon ? 0x10e : 0x10d;
    if (row == 4)
      id = d.system.auto_save ? 0x32 : 0x33;
  } else if (options.Current() == Panel::kSound && !row &&
             d.system.audio_device.empty())
    id = 0xfb;
  else if (options.Current() == Panel::kDisplay) {
    if (row == 1)
      id = 0xef + d.system.window.mode;
    if (!row && d.system.window.display >= 0) {
      auto label = std::string(text.Lookup(0x112, {}));
      if (auto pos = label.find("%d"); pos != std::string::npos)
        return label.replace(pos, 2,
                             std::to_string(d.system.window.display + 1));
    }
  } else if (options.Current() == Panel::kGraphics) {
    if (row == 0)
      id = options.Preset() == 3 ? 0xf8 : 0xf4 + options.Preset();
    if (row == 3)
      id = 0xf3 + d.system.quality.shadow;
    if (row == 4)
      id = 0xf3 + d.system.quality.reflection;
  }
  return id < 0 ? value : std::string(text.Lookup(id, value));
}

// 设备列表只在进入选项时建立。拔出设备后提交由 SDL 再次校验，禁止把旧索引当指针使用。
OptionDevices Enumerate(const WindowChoice& current, bool interactive) {
  OptionDevices devices;
  if (interactive) {
    for (int i = 0; i < SDL_GetNumAudioDevices(0); ++i)
      if (auto name = SDL_GetAudioDeviceName(i, 0))
        devices.audio.emplace_back(name);
    for (int i = 0; i < SDL_GetNumVideoDisplays(); ++i) {
      const char* name = SDL_GetDisplayName(i);
      auto& display = devices.displays.emplace_back();
      display.name = name ? name : "显示器 " + std::to_string(i + 1);
      for (int j = 0; j < SDL_GetNumDisplayModes(i); ++j) {
        SDL_DisplayMode mode{};
        if (!SDL_GetDisplayMode(i, j, &mode) && mode.w >= 920 &&
            mode.h >= 560 && mode.w <= 7680 && mode.h <= 4320)
          display.sizes.emplace_back(mode.w, mode.h);
      }
      if (i == current.display)
        display.sizes.emplace_back(current.width, current.height);
      if (display.sizes.empty())
        display.sizes.emplace_back(1280, 720);
      auto& sizes = display.sizes;
      std::sort(sizes.begin(), sizes.end());
      sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    }
  }
  if (devices.displays.empty())
    devices.displays.push_back({"显示器 1", {{1280, 720}}});
  return devices;
}

// 每个弹窗自带不同的原始标题和占位符，不能只复用手动保存的底板。
std::string DialogLayer(Panel page, Dialog dialog) {
  constexpr int reset[] = {0, 7, 6, 2};
  constexpr int keep[] = {0, 8, 5, 3};
  if (dialog == Dialog::kSaved)
    return "sub_base_bg_03";
  if (dialog == Dialog::kFailed)
    return "sub_base_bg_04";
  int id = dialog == Dialog::kReset     ? reset[int(page)]
           : dialog == Dialog::kKeep    ? keep[int(page)]
           : dialog == Dialog::kDiscard ? 4
                                        : 1;
  return "sub_base_bg_02_" + std::to_string(id);
}
}  // namespace

// 把运行中的设置映射到草稿。进入选项本身不会切换设备、修改偏好或量化音量。
void RomMenu::State::OpenOptions() {
  option_boxes_ = {};
  option_assets_ = false;
  try {
    auto& book = GetBook("nswgam_option");
    option_assets_ = book.Length("option_top_menu_in") > 0;
  } catch (const std::exception&) {
    // 精简 ROM 缺少选项包时保留原版画布，由 DrawOptions 显示明确错误。
    return;
  }
  OptionValues values;
  values.system = library_.system_;
  values.system.window =
      renderer_ ? renderer_->CurrentWindow() : WindowChoice{0, 0, 1280, 720};
  values.volume = {library_.bgm_volume_, library_.button_volume_,
                   library_.se_volume_};
  values.stage_volume = library_.stage_volume_;
  values.theme = library_.selector_theme_;
  values.toon = library_.toon_;
  if (renderer_) {
    const auto& pipeline = renderer_->Graphics().Settings();
    values.aa = pipeline.aa;
    values.system.quality = pipeline.quality;
  }
  options_.Open(
      values,
      Enumerate(values.system.window, renderer_ && !library_.opts_.check),
      Now());
}

void RomMenu::State::OpenExtendedOptions() {
  // Keep the draft alongside the native menu state.  The old implementation
  // opened Library::SettingsUi here, which made the O/Start entry switch to an
  // ImGui modal even though the ROM already contains the option artwork.
  extended_origin_ = page_;
  if (page_ != Page::kOptions)
    GoToPage(Page::kOptions);
  if (!option_assets_) {
    // A stripped installation may omit the option AET. Keep the page on the
    // native canvas so the user sees the resource error instead of an ImGui
    // settings modal.
    extended_options_ = true;
    extended_snapshot_.reset();
    return;
  }
  if (library_.draft_language_.empty()) {
    library_.draft_language_ = library_.menu_language_;
    library_.draft_dlc_ = library_.opts_.assets.dlc;
  }
  const auto& pipeline = renderer_ ? renderer_->Graphics().Settings()
                                   : extended_quality_;
  // 分辨率确认后再改动渲染目标。取消、切页或进入后台时不提交草稿。
  library_.draft_render_percent_ =
      renderer_ ? pipeline.quality.percent : library_.system_.quality.percent;
  extended_snapshot_ = ExtendedSnapshot{
      pipeline,
      renderer_ ? renderer_->CurrentMsaa() : extended_msaa_,
      library_.toon_,
      library_.play_mode_,
      library_.branch_,
      library_.auto_branch_,
      library_.rhythm_display_.lyrics,
      library_.rhythm_display_.hit_sounds,
      library_.offset,
      library_.selector_theme_,
      library_.auto_preview_,
      library_.bgm_volume_,
      library_.se_volume_,
      library_.button_volume_,
      library_.stage_volume_,
      library_.draft_language_,
      library_.draft_dlc_};
  extended_row_ = 0;
  extended_options_ = true;
}

namespace {
// 复用跨平台设置的项目编号。原版扩展页不含窗口开关，音量区顺序也不同。
using enum menu_settings::Setting;

struct ExtendedRow {
  menu_settings::Setting setting;
  const char* label;
};

constexpr ExtendedRow kExtendedRows[] = {
    {kStyle, "渲染风格"},    {kAa, "抗锯齿"},
    {kScale, "超采样"},      {kRenderPercent, "渲染分辨率"},
    {kSamples, "多重采样"},  {kLanguage, "菜单与曲库语言"},
    {kDlc, "加载 DLC"},      {kPlayMode, "演出模式"},
    {kBranch, "演出分支"},   {kLyrics, "显示歌词"},
    {kHitSound, "打击音效"}, {kOffset, "普通全曲校准"},
    {kTheme, "菜单音乐"},    {kPreview, "自动试听"},
    {kBgm, "菜单音量"},      {kSe, "音效音量"},
    {kHit, "打击音量"},      {kStage, "演出音量"}};
static_assert(kExtendedRows[kLanguage - 1].setting == kLanguage);
constexpr float kExtendedTop = 176.f;
constexpr float kExtendedStep = 42.f;
constexpr float kSaveLeft = 1450.f, kBackLeft = 1680.f;
constexpr float kFooterY = 1046.f;

std::string LanguageLabel(std::string_view code) {
  if (code == "base")
    code = "ja";
  for (const auto& language : kMenuLanguages)
    if (language.code == code)
      return std::string(language.label);
  return "默认";
}
}  // namespace

std::string RomMenu::State::ExtendedValue(int row) const {
  const auto& library = library_;
  const auto& quality =
      renderer_ ? renderer_->Graphics().Settings() : extended_quality_;
  switch (kExtendedRows[row].setting) {
    case kStyle:
      return library.toon_ ? "MEGA39's" : "Future Tone";
    case kAa:
      return quality.aa == 0 ? "MLAA" : quality.aa == 1 ? "FXAA" : "关闭";
    case kScale:
      return quality.scale == 0 ? "1x" : quality.scale == 1 ? "1.5x" : "2x";
    case kRenderPercent:
      if (library.draft_render_percent_ == SceneQuality::kMaxPercent &&
          !quality.scale)
        return "100% (1:1)";
      return std::to_string(library.draft_render_percent_) + "%";
    case kSamples:
      return std::to_string(renderer_ ? renderer_->CurrentMsaa()
                                      : extended_msaa_) +
             "x";
    case kLanguage:
      return LanguageLabel(library.draft_language_);
    case kDlc:
      return library.draft_dlc_ ? "开启" : "关闭";
    case kPlayMode:
      return library.play_mode_ == 0 ? "音乐游戏"
             : library.play_mode_ == 1 ? "MV 鉴赏"
                                       : "练习";
    case kBranch:
      return library.auto_branch_
                 ? "自动"
                 : library.branch_ == 2 ? "成功" : "普通";
    case kLyrics:
      return library.rhythm_display_.lyrics ? "开启" : "关闭";
    case kHitSound:
      return library.rhythm_display_.hit_sounds ? "开启" : "关闭";
    case kOffset:
      return (library.ArcadeController() ? "街机 " : "普通 ") +
             std::to_string(library.PlaybackOffset()) + " ms";
    case kTheme:
      return Library::kBgmThemes[library.selector_theme_ + 1];
    case kPreview:
      return library.auto_preview_ ? "开启" : "关闭";
    case kBgm:
      return std::to_string(int(std::lround(library.bgm_volume_ * 100))) +
             "%";
    case kSe:
      return std::to_string(int(std::lround(library.se_volume_ * 100))) + "%";
    case kHit:
      return std::to_string(int(std::lround(library.button_volume_ * 100))) + "%";
    case kStage:
      return std::to_string(int(std::lround(library.stage_volume_ * 100))) + "%";
    default:
      return {};
  }
}

void RomMenu::State::ExtendedKey(SDL_Keycode key) {
  if (key == SDLK_ESCAPE) {
    const auto origin = extended_origin_;
    if (extended_snapshot_) {
      const auto& snapshot = *extended_snapshot_;
      if (renderer_)
        renderer_->Graphics().Settings() = snapshot.quality;
      else
        extended_quality_ = snapshot.quality;
      extended_msaa_ = snapshot.msaa;
      library_.toon_ = snapshot.toon;
      library_.play_mode_ = snapshot.play_mode;
      library_.branch_ = snapshot.branch;
      library_.auto_branch_ = snapshot.auto_branch;
      library_.rhythm_display_.lyrics = snapshot.lyrics;
      library_.rhythm_display_.hit_sounds = snapshot.hit_sounds;
      library_.offset = snapshot.offset;
      library_.selector_theme_ = snapshot.theme;
      library_.auto_preview_ = snapshot.auto_preview;
      library_.bgm_volume_ = snapshot.bgm_volume;
      library_.se_volume_ = snapshot.se_volume;
      library_.button_volume_ = snapshot.button_volume;
      library_.stage_volume_ = snapshot.stage_volume;
      library_.draft_language_ = snapshot.language;
      library_.draft_dlc_ = snapshot.dlc;
      library_.SetTheme(library_.selector_theme_);
      if (library_.menu_audio_)
        library_.menu_audio_->SetVolumes(library_.bgm_volume_,
                                         library_.se_volume_,
                                         library_.button_volume_);
      library_.SchedulePreview();
    }
    extended_options_ = false;
    extended_snapshot_.reset();
    library_.MenuOperation("se_ft_sys_cansel_01");
    if (origin != Page::kOptions)
      GoToPage(origin);
    return;
  }
  if (!extended_snapshot_)
    return;
  if (key == SDLK_UP || key == SDLK_DOWN) {
    const int count = int(std::size(kExtendedRows));
    extended_row_ = (extended_row_ + (key == SDLK_UP ? count - 1 : 1)) % count;
    library_.MenuOperation("se_ft_sys_select_01");
    return;
  }
  const int direction = key == SDLK_LEFT ? -1 : key == SDLK_RIGHT ? 1 : 0;
  if (direction) {
    auto& quality =
        renderer_ ? renderer_->Graphics().Settings() : extended_quality_;
    const auto setting = kExtendedRows[extended_row_].setting;
    switch (setting) {
      case kStyle:
        library_.toon_ = !library_.toon_;
        break;
      case kAa:
        quality.aa = (quality.aa + direction + 3) % 3;
        break;
      case kScale:
        quality.scale = (quality.scale + direction + 3) % 3;
        break;
      case kRenderPercent:
        library_.draft_render_percent_ =
            std::clamp(library_.draft_render_percent_ + direction,
                       SceneQuality::kMinPercent, SceneQuality::kMaxPercent);
        break;
      case kSamples:
        if (renderer_) {
          // Renderer exposes the same forward cycle as the F6 shortcut. Two
          // forward steps are the inverse of one step in the 0/2/4 sequence.
          const int cycles = direction > 0 ? 1 : 2;
          for (int i = 0; i < cycles; ++i)
            renderer_->CycleMsaa();
        } else if (direction > 0)
          extended_msaa_ = extended_msaa_ == 4 ? 0 : extended_msaa_ + 2;
        else
          extended_msaa_ = extended_msaa_ == 0 ? 4 : extended_msaa_ - 2;
        break;
      case kLanguage: {
        int selected = 0;
        for (int i = 0; i < int(kMenuLanguages.size()); ++i)
          if (kMenuLanguages[i].code == library_.draft_language_)
            selected = i;
        selected = (selected + direction + int(kMenuLanguages.size())) %
                   int(kMenuLanguages.size());
        library_.draft_language_ = std::string(kMenuLanguages[selected].code);
        break;
      }
      case kDlc:
        library_.draft_dlc_ = !library_.draft_dlc_;
        break;
      case kPlayMode:
        library_.play_mode_ = (library_.play_mode_ + direction + 3) % 3;
        break;
      case kBranch:
        {
          int branch = library_.auto_branch_ ? 2 : library_.branch_ - 1;
          branch = (branch + direction + 3) % 3;
          library_.auto_branch_ = branch == 2;
          if (!library_.auto_branch_)
            library_.branch_ = branch + 1;
        }
        break;
      case kLyrics:
        library_.rhythm_display_.lyrics = !library_.rhythm_display_.lyrics;
        break;
      case kHitSound:
        library_.rhythm_display_.hit_sounds =
            !library_.rhythm_display_.hit_sounds;
        break;
      case kOffset:
        library_.offset = ClampTimingMs(library_.offset + direction * 5);
        break;
      case kTheme:
        library_.selector_theme_ =
            (library_.selector_theme_ + 1 + direction + 4) % 4 - 1;
        library_.SetTheme(library_.selector_theme_);
        break;
      case kPreview:
        library_.auto_preview_ = !library_.auto_preview_;
        library_.SchedulePreview();
        break;
      case kBgm:
        library_.bgm_volume_ =
            std::clamp(library_.bgm_volume_ + direction * .05f, 0.f, 1.f);
        break;
      case kSe:
        library_.se_volume_ =
            std::clamp(library_.se_volume_ + direction * .05f, 0.f, 1.f);
        break;
      case kHit:
        library_.button_volume_ = std::clamp(
            library_.button_volume_ + direction * .05f, 0.f, 1.f);
        break;
      case kStage:
        library_.stage_volume_ =
            std::clamp(library_.stage_volume_ + direction * .05f, 0.f, 1.f);
        break;
      default:
        return;
    }
    if (library_.menu_audio_ &&
        (setting == kBgm || setting == kSe || setting == kHit))
      library_.menu_audio_->SetVolumes(library_.bgm_volume_,
                                       library_.se_volume_,
                                       library_.button_volume_);
    library_.MenuOperation("se_ft_music_selector_set_change_01");
    return;
  }
  if (key != SDLK_RETURN && key != SDLK_KP_ENTER && key != SDLK_SPACE)
    return;
  // 原版图形页也能编辑分辨率。刷新其基线，防止下一次预览恢复到旧值。
  refresh_options_ = true;
  const bool reload = library_.draft_language_ != library_.menu_language_ ||
                      library_.draft_dlc_ != library_.opts_.assets.dlc;
  extended_options_ = false;
  extended_snapshot_.reset();
  if (reload)
    library_.RequestAssetReload();
  else {
    library_.ApplyRenderPercent(renderer_);
    if (library_.save_options_)
      library_.save_options_();
  }
  library_.MenuOperation("se_ft_sys_enter_01");
}

bool RomMenu::State::ExtendedPointer(float x, float y, float wheel, bool left) {
  if (wheel != 0)
    ExtendedKey(wheel > 0 ? SDLK_UP : SDLK_DOWN);
  if (!left)
    return true;
  if (x >= kSaveLeft && y > 980) {
    ExtendedKey(x >= kBackLeft ? SDLK_ESCAPE : SDLK_RETURN);
    return true;
  }
  const int row = int(std::round((y - kExtendedTop) / kExtendedStep));
  if (row < 0 || row >= int(std::size(kExtendedRows)))
    return true;
  extended_row_ = row;
  ExtendedKey(x < 960 ? SDLK_LEFT : SDLK_RIGHT);
  return true;
}

// 只触碰当前子页的设备。未确认前更改限于运行时，快照仍可恢复原来的完整精度。
bool RomMenu::State::ApplyOptions(const OptionValues& values) {
  const auto page = options_.Current();
  if (page == Panel::kDisplay) {
    if (renderer_ && !library_.opts_.check &&
        !renderer_->ChangeWindow(values.system.window))
      return false;
  } else if (page == Panel::kGraphics && renderer_) {
    auto& pipeline = renderer_->Graphics().Settings();
    pipeline.quality = values.system.quality;
    pipeline.aa = values.aa;
  } else if (page == Panel::kSound) {
    if (library_.menu_audio_) {
      if (values.system.audio_device != library_.system_.audio_device &&
          !library_.opts_.check &&
          !library_.menu_audio_->ChangeOutput(values.system.audio_device)) {
        return false;
      }
      library_.menu_audio_->SetVolumes(values.volume[0], values.volume[2],
                                       values.volume[1]);
    }
    library_.bgm_volume_ = values.volume[0];
    library_.stage_volume_ = values.stage_volume;
    library_.button_volume_ = values.volume[1];
    library_.se_volume_ = values.volume[2];
    library_.SetTheme(values.theme);
    library_.system_.audio_device = values.system.audio_device;
  }
  return true;
}

// 写盘只走正式会话的保存入口，仅读取 ROM 的检查模式不会写入用户偏好。
void RomMenu::State::OptionEffect(Action action) {
  const auto& current = options_.Draft();
  switch (action) {
    case Action::kNone:
      return;
    case Action::kBack:
      GoToPage(Page::kMain);
      return;
    case Action::kExtended:
      OpenExtendedOptions();
      return;
    case Action::kUpdate: {
      bool changed = library_.system_.auto_save != current.system.auto_save;
      library_.toon_ = current.toon;
      library_.system_.auto_save = current.system.auto_save;
      if (changed && library_.save_options_)
        library_.save_options_();
      return;
    }
    case Action::kSave:
      options_.SaveResult(library_.save_options_ && library_.save_options_(),
                          Now());
      return;
    case Action::kPreview:
      library_.preview_options_ = ApplyOptions(current);
      if (!library_.preview_options_)
        options_.PreviewFailed(Now());
      return;
    case Action::kKeep:
      library_.preview_options_ = false;
      if (options_.Current() == Panel::kDisplay)
        library_.system_.window = current.system.window;
      if (options_.Current() == Panel::kGraphics)
        library_.system_.quality = current.system.quality;
      if (library_.system_.auto_save && library_.save_options_)
        library_.save_options_();
      return;
    case Action::kRevert:
      library_.preview_options_ = false;
      if (!ApplyOptions(current)) {
        // 旧设备可能在倒计时内被拔掉。拒绝预览后也必须恢复旧音量和主题，
        // 并把实际可用的输出写回快照，不能让下次保存记录一台已离线的设备。
        auto restored = current;
        if (options_.Current() == Panel::kDisplay && renderer_) {
          library_.system_.window = restored.system.window =
              renderer_->CurrentWindow();
        } else if (options_.Current() == Panel::kSound) {
          restored.system.audio_device.clear();
          if (!ApplyOptions(restored)) {
            restored.system.audio_device = library_.system_.audio_device;
            ApplyOptions(restored);
          }
        }
        options_.RestoreFailed(std::move(restored), Now());
      }
      return;
  }
}

void RomMenu::CancelOptionPreview() {
  if (state_->page_ != State::Page::kOptions ||
      state_->options_.Prompt() != Dialog::kKeep)
    return;
  // 拒绝或恰好超时都会先恢复草稿，再经同一个入口恢复音频、窗口或渲染配置。
  state_->OptionEffect(state_->options_.Key(SDLK_ESCAPE, state_->Now()));
  state_->option_answers_ = {};
}

// 切页后上一次采样的锚点立即失效，下一帧重新向 AET 查询坐标。
void RomMenu::State::OptionKey(SDL_Keycode key) {
  auto before = options_.Prompt();
  const auto page = options_.Current();
  const auto original = options_.Draft();
  const auto action = options_.Key(key, Now());
  OptionEffect(action);
  if (page != options_.Current())
    option_boxes_ = {};
  // 原版的滑动声只在数值确实改变时触发。只有一个设备时左右键不应发声。
  const bool horizontal = key == SDLK_LEFT || key == SDLK_RIGHT;
  if (before == Dialog::kNone && (horizontal || action == Action::kUpdate)) {
    if (original != options_.Draft())
      library_.MenuOperation("se_ft_music_selector_select_01");
  } else if (key == SDLK_ESCAPE) {
    library_.MenuOperation("se_ft_sys_cansel_01");
  } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE) {
    library_.MenuOperation("se_ft_sys_enter_01");
  } else if (key == SDLK_UP || key == SDLK_DOWN || horizontal ||
             (key == SDLK_r && options_.Prompt() == Dialog::kReset)) {
    library_.MenuOperation("se_ft_sys_select_01");
  }
  if (before != options_.Prompt()) {
    option_answers_ = {};
    library_.MenuOperation(options_.Prompt() == Dialog::kNone
                               ? "se_ft_sys_dialog_close"
                               : "se_ft_sys_dialog_open");
  }
}

void RomMenu::State::DrawExtendedOptions(AnimationBook& book, MenuOverlay& ui,
                                         float elapsed) {
  DrawBackground();
  const float frame = UseStaticLayout() ? 150.f : elapsed;
  if (book.Length("option_top_menu_in"))
    book.Draw("option_top_menu_in",
              book.PanelFrame("option_top_menu_in", frame, -1));
  book.Draw("footer_back", std::fmod(elapsed, 1500.f));
  book.Draw("footer_01", std::min(elapsed, 30.f));
  ui.Label("扩展设置", 960, 100, 44, 900, IM_COL32_WHITE);
  for (int i = 0; i < int(std::size(kExtendedRows)); ++i) {
    const bool selected = i == extended_row_;
    const auto color =
        selected ? IM_COL32(255, 255, 255, 255) : rom_menu_internal::kLabelInk;
    const float y = kExtendedTop + kExtendedStep * i;
    if (selected)
      ui.draw_list->AddRectFilled(ui.Position(260, y - kExtendedStep * .5f),
                                  ui.Position(1660, y + kExtendedStep * .5f),
                                  IM_COL32(35, 74, 135, 160), 8);
    ui.Label(kExtendedRows[i].label, 350, y, selected ? 31 : 27, 540, color,
             .5f);
    ui.Label(ExtendedValue(i), 1330, y, selected ? 31 : 27, 480, color, .5f);
  }
  ui.Label("↑↓ 选择    ←→ 调整", 66, kFooterY, 28, 800, IM_COL32_WHITE, 0);
  ui.Label("Enter 保存", (kSaveLeft + kBackLeft) / 2, kFooterY, 28, 210);
  ui.Label("Esc 返回", (kBackLeft + 1920) / 2, kFooterY, 28, 210);
}

// 使用上一帧真正提交到屏幕的锚点判断命中；弹窗出现后屏蔽底层按钮和滚轮。
bool RomMenu::State::OptionPointer(float x, float y, float wheel, bool left) {
  if (options_.Prompt() != Dialog::kNone) {
    if (!left)
      return true;
    if (options_.Prompt() == Dialog::kHelp ||
        options_.Prompt() == Dialog::kSaved ||
        options_.Prompt() == Dialog::kFailed)
      OptionKey(SDLK_RETURN);
    else
      for (int i = 0; i < 2; ++i)
        if (option_answers_[i].w > 0 &&
            option_answers_[i].Hit(x, y, 858, 104)) {
          OptionKey(i ? SDLK_n : SDLK_y);
          break;
        }
    return true;
  }
  if (wheel != 0)
    OptionKey(wheel > 0 ? SDLK_UP : SDLK_DOWN);
  if (!left)
    return true;
  if (y >= 1010) {
    if (x < 400 && options_.Current() == Panel::kTop)
      OptionKey(SDLK_o);
    else if (x >= 1730)
      OptionKey(SDLK_ESCAPE);
    else if (x >= 1590)
      OptionKey(SDLK_RETURN);
    else if (x < 1340)
      OptionKey(options_.Current() == Panel::kTop ? SDLK_F2 : SDLK_r);
    return true;
  }
  for (int i = 0; i < options_.Rows(); ++i) {
    const auto& box = option_boxes_[i];
    if (!box.w || !box.Hit(x, y, 912, 106))
      continue;
    const bool selected = i == options_.Row();
    options_.Focus(i, Now());
    const auto& value = option_values_[i];
    if (value.w && x >= value.x - value.w * .5f - 64)
      OptionKey(x < value.x ? SDLK_LEFT : SDLK_RIGHT);
    else if (selected)
      OptionKey(SDLK_RETURN);
    else
      library_.MenuOperation("se_ft_sys_select_01");
    break;
  }
  return true;
}


// 顶层、三套子页共用同一绘制路径。图层负责静态文字和动效，动态值跟随当前按钮的占位符。
void RomMenu::State::DrawOptions(MenuOverlay& ui, float elapsed) {
  if (!option_assets_) {
    // Keep the failure on the native menu canvas.  A missing option archive
    // must not silently open the ImGui settings panel or leave the page blank.
    DrawBackground();
    ui.Label("原版设置资源缺失", 960, 420, 48, 1100, IM_COL32_WHITE);
    ui.Label("请检查 ROM 的 nswgam_option 图集后重试", 960, 500, 32, 1200,
             IM_COL32(220, 225, 235, 255));
    ui.Label("Esc 返回", 960, 1012, 28, 600, IM_COL32_WHITE);
    return;
  }
  if (extended_options_) {
    auto& book = GetBook("nswgam_option");
    DrawExtendedOptions(book, ui, elapsed);
    return;
  }
  if (refresh_options_ && !library_.show_settings_) {
    refresh_options_ = false;
    int focus = options_.Row();
    OpenOptions();
    options_.Focus(focus, Now());
    if (!option_assets_)
      return DrawBackground();
  }
  if (options_.Tick(Now()) == Action::kRevert) {
    OptionEffect(Action::kRevert);
    library_.MenuOperation("se_ft_sys_dialog_close");
  }
  auto& book = GetBook("nswgam_option");
  DrawBackground();
  const auto page = options_.Current();
  const bool top = page == Panel::kTop;
  const float age =
      UseStaticLayout() ? 150.f : float((Now() - options_.Entered()) * 60);
  const float focus =
      UseStaticLayout() ? 150.f : float((Now() - options_.Moved()) * 60);
  constexpr const char* credit[] = {"result_c_right_first",
                                    "result_c_right_verb", "result_c_right"};
  auto name =
      credit[library_.selector_theme_ < 0 ? 2 : library_.selector_theme_];
  book.Draw(name, book.Loop(name, elapsed));
  std::string layout =
      top ? "option_top_menu_in" : "submenu_anm_" + LayerSuffix(int(page));
  float frame = top ? book.PanelFrame(layout, age, -1) : book.Loop(layout, age);
  book.Draw(layout, frame);
  option_values_ = {};
  for (int n = 0; n < options_.Rows(); ++n) {
    // 焦点层最后绘制，避免两个相邻的发光边缘互相遮盖。
    int i =
        n == options_.Rows() - 1 ? options_.Row() : n + (n >= options_.Row());
    bool selected = i == options_.Row();
    std::string id =
        top ? std::string("option_top_menu_") + kTop[i]
            : "option_submenu_" + LayerSuffix(options_.Layer(i)) + "__f";
    auto& row = option_boxes_[i];
    row = book.Anchor(
        layout,
        (top ? "p_option_menu_" : "p_submenu_") + LayerSuffix(i + 1) + "_c",
        frame);
    if (row.alpha <= 0)
      continue;
    float local =
        selected ? book.Loop(id, focus, false) : book.Marker(id, "ed_in", 29);
    book.Draw(id, local, row);
    auto text = DisplayValue(options_, option_text_, i);
    if (text.empty())
      continue;
    auto& point = option_values_[i];
    point = row.Apply(
        book.Anchor(id,
                    std::string(top ? "p_setting_txt" : "p_setting_txt2") +
                        (selected ? "_sel_c" : "_c"),
                    local));
    // 动态文本最终由 ImGui 合成。弹窗覆盖的区域不能再叠加已被底板遮住的文字。
    if (options_.Prompt() == Dialog::kNone || point.y < 245 || point.y > 835)
      ui.Label(text, point.x, point.y, selected ? 31 : 27, point.w,
               selected ? IM_COL32_WHITE : rom_menu_internal::kLabelInk, .5f,
               point.alpha * (options_.Prompt() == Dialog::kNone ? 1.f : .38f));
  }
  book.Draw("footer_back", std::fmod(elapsed, 1500.f));
  book.Draw("footer_01", std::min(elapsed, 30.f));
  auto hint = option_text_.Lookup(kHelpIds[int(page)][options_.Row()],
                                  kHelp[int(page)][options_.Row()]);
  ui.Label(hint, 66, 962, 32, 1650, IM_COL32_WHITE, 0);
  auto footer = book.Anchor("key_help_anm", "key_help",
                            book.Loop("key_help_anm", elapsed));
  std::string legend = top ? "key_help_pc_01" : "key_help_pc_03";
  book.Draw(legend, 15, footer);
  constexpr const char* keys[] = {"Esc", "Enter", "←→", "↑↓", "F2"};
  for (int i = 0; i < 5; ++i) {
    auto p = footer.Apply(
        book.Anchor(legend, "key_help_pc_icon_" + LayerSuffix(i + 1), 15));
    ui.Label(!top && i == 4 ? "R" : keys[i], p.x, p.y, 24, 64, IM_COL32_WHITE,
             .5f, p.alpha);
  }
  if (top)
    ui.Label("O / Y   扩展设置与 DLC     Ctrl+F3   键位", 50, 1048, 25, 670,
             IM_COL32_WHITE, 0);
  if (options_.Prompt() != Dialog::kNone)
    DrawOptionDialog(book, ui);
}

// 原版 CMN 是/否按钮共用两处布局。15 秒计时使用单调时间，与屏幕帧率无关。
void RomMenu::State::DrawOptionDialog(AnimationBook& book, MenuOverlay& ui) {
  auto prompt = options_.Prompt();
  if (prompt == Dialog::kHelp) {
    ui.draw_list->AddRectFilled(ui.Position(0, 0), ui.Position(1920, 1080),
                                IM_COL32(0, 7, 23, 202));
    ui.Label(
        option_text_.Lookup(kHelpIds[int(options_.Current())][options_.Row()],
                            kHelp[int(options_.Current())][options_.Row()]),
        960, 454, 45, 1700);
    ui.Label("↑↓ 选择    ←→ 调整    Enter 应用    R 恢复本页默认    Esc 返回",
             960, 570, 33, 1670);
    ui.Label("应用后请在 15 秒内确认，超时自动还原", 960, 660, 32, 1420);
    return;
  }
  auto layer = DialogLayer(options_.Current(), prompt);
  float elapsed =
      UseStaticLayout() ? 45.f : float((Now() - options_.PromptTime()) * 60);
  auto clock = book.Loop(layer, elapsed);
  book.Draw(layer, clock);
  if (prompt == Dialog::kSaved || prompt == Dialog::kFailed)
    return;
  if (prompt == Dialog::kKeep) {
    auto counter = book.Anchor(layer, "graphic_settings_num", clock);
    ui.Label(LayerSuffix(options_.Remaining(Now())), counter.x, counter.y, 64,
             counter.w, IM_COL32_WHITE, .5f, counter.alpha);
  }
  for (int i = 0; i < 2; ++i) {
    auto& row = option_answers_[i];
    row = book.Anchor(layer, "p_option_sub_menu_" + LayerSuffix(i + 5) + "_c",
                      clock);
    const char* id = i ? "cmn_menu_no" : "cmn_menu_yes";
    book.Draw(id,
              (options_.Yes() == !i) ? book.Loop(id, elapsed, false)
                                     : book.Marker(id, "ed_in", 29),
              row);
  }
}

}  // namespace anydiva
