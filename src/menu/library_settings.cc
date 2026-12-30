#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>

#include "menu/library.h"
#include "menu/library_catalog.h"
#include "menu/menu_language.h"
#include "pipeline/pipeline.h"
#include "platform/native_window.h"

namespace anydiva {
namespace {

// 左右键可以在同一帧累积多个步长，负向越过首项时也要循环。
int Cycle(int value, int steps, int count) {
  return (value + steps % count + count) % count;
}

// 用实际帧缓冲的 16:9 内容区标注基础分辨率，超采样倍率由上一行独立控制。
std::string ResolutionFormat(int percent, int scale) {
  const auto& io = ImGui::GetIO();
  const auto area = platform::ContentViewport(
      int(std::lround(io.DisplaySize.x * io.DisplayFramebufferScale.x)),
      int(std::lround(io.DisplaySize.y * io.DisplayFramebufferScale.y)));
  const SceneQuality quality{percent};
  std::string text = "%d%%   " +
                     std::to_string(quality.RenderPixels(area.width)) + " × " +
                     std::to_string(quality.RenderPixels(area.height));
  if (percent == SceneQuality::kMaxPercent && !scale)
    text += "  (1:1)";
  return text;
}

// 目录代码 base 对应日文。提示使用资源的语言自称，不把下次启动语言当成本次挂载。
const char* ResourceLanguage(std::string_view code) {
  if (code == "base")
    code = "ja";
  for (const auto& language : kMenuLanguages)
    if (language.code == code)
      return language.label.data();
  return "默认";
}

// 仅读取挂载时记录的包数量，滑动选项不扫描目录或替换后台任务正在使用的文件。
void ResourceStatus(const Rom& rom, const AssetOptions& active, bool cpk,
                    const MenuLanguage& selected, bool dlc) {
  using enum menu_settings::DlcStatus;
  const auto installed = rom.mount ? rom.mount->InstalledDlcCount() : 0;
  const auto loaded = rom.mount ? rom.mount->DlcCount() : 0;
  std::string status;
  switch (menu_settings::CurrentDlc(cpk, installed, loaded, active.dlc)) {
    case kLoose:
      status = "解包资源不拆分 DLC";
      break;
    case kAbsent:
      status = "未安装 DLC";
      break;
    case kDisabled:
      status = "已安装 DLC，本次未启用";
      break;
    case kNotMounted:
      status = "已安装 DLC，未能挂载";
      break;
    case kLoaded:
      status = "DLC 已加载 " + std::to_string(loaded) + " / " +
               std::to_string(installed) + " 包";
      break;
  }
  if (!rom.filtered_songs.empty())
    status += "，已隐藏 " + std::to_string(rom.filtered_songs.size()) +
              " 首缺少资源的曲目";
  ImGui::TextWrapped("当前曲库    %s    %s", ResourceLanguage(active.language),
                     status.c_str());
  const std::string_view language =
      active.language == "base" ? "ja" : std::string_view(active.language);
  if (language != selected.code || active.dlc != dlc) {
    ImGui::TextColored({.98f, .8f, .35f, 1.f}, "载入成功后保存    %s    %s",
                       selected.label.data(),
                       dlc ? "加载已安装 DLC" : "不加载 DLC");
  } else {
    ImGui::TextDisabled("确认后载入并保存曲库设置。Esc 取消语言和 DLC 的更改");
  }
}

// 可选难度直接取当前挂载的谱面。精度与结算页一致，显示到截断后的百分位。
void ChartSummary(const Song* song, int level, const Scores& scores) {
  const auto* chart = catalog::FindChart(song, level);
  if (!chart) {
    ImGui::TextDisabled("此曲目没有可用谱面");
    return;
  }
  if (const auto* best = scores.Get(song->id, level)) {
    const int accuracy = best->PackedAccuracy();
    ImGui::Text("等级 %s    最高分 %d    %d.%02d%%    %s", chart->level.c_str(),
                best->score, accuracy / 100, accuracy % 100,
                best->grade.c_str());
  } else {
    ImGui::TextDisabled("等级 %s    暂无成绩", chart->level.c_str());
  }
}

// 设置弹窗同时接收 SDL 的键盘、手柄事件和 ImGui 鼠标输入。此处只绘制一行，不持有运行时对象。
struct SettingRows {
  int& selected;
  bool follow;
  float scale;

  // 可滚动的小屏幕中只跟随键盘光标，普通滚轮浏览不抢回焦点。
  void Label(int id, const char* name) const {
    ImGui::AlignTextToFramePadding();
    if (id == selected) {
      ImGui::TextColored({.34f, .88f, .9f, 1.f}, ">  %s", name);
      if (follow && !ImGui::IsItemVisible())
        ImGui::SetScrollHereY(.5f);
    } else {
      ImGui::TextUnformatted(name);
    }
    ImGui::SameLine(std::min(185.f * scale, ImGui::GetWindowWidth() * .43f));
  }

  // 返回本次点击的方向。枚举可循环，谱面由曲库跳过缺失难度。
  int Arrows(int id, const char* name, const char* value) const {
    ImGui::PushID(id);
    Label(id, name);
    int direction = 0;
    const float side = ImGui::GetFrameHeight() + 6.f;
    if (ImGui::Button("<", {side, 0}))
      direction = -1;
    ImGui::SameLine();
    const float width = std::max(1.f, ImGui::GetContentRegionAvail().x - side -
                                          ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::Button(value, {width, 0}))
      direction = 1;
    ImGui::SameLine();
    if (ImGui::Button(">", {side, 0}))
      direction = 1;
    if (direction)
      selected = id;
    ImGui::PopID();
    return direction;
  }

  // 传入固定长度选项表，避免维护额外的取值上限。
  template <class Choices>
  void Choice(int id, const char* name, int& value,
              const Choices& names) const {
    const int count = int(std::size(names));
    value = Cycle(value, Arrows(id, name, names[value]), count);
  }

  // 开关只改变布尔状态，静音时保留百分比和选中的主题。
  void Toggle(int id, const char* name, bool& value) const {
    if (Arrows(id, name, value ? "开启" : "关闭"))
      value = !value;
  }

  // 百分比与毫秒都按整数刻度编辑。滑块禁用文本输入，避免和 SDL 的按键导航冲突。
  bool Slider(int id, const char* name, int& value, int lo, int hi,
              const char* format) const {
    Label(id, name);
    ImGui::PushID(id);
    ImGui::SetNextItemWidth(-1);
    const bool edited = ImGui::SliderInt(
        "##value", &value, lo, hi, format,
        ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
    if (ImGui::IsItemActive())
      selected = id;
    ImGui::PopID();
    return edited;
  }
};
}  // namespace

// 两个设置入口都在确认后同步偏好与管线，取消时丢弃草稿。
bool Library::ApplyRenderPercent(Renderer* renderer) {
  const bool changed = system_.quality.percent != draft_render_percent_;
  system_.quality.percent = draft_render_percent_;
  if (renderer)
    renderer->Graphics().Settings().quality.percent = draft_render_percent_;
  return changed;
}

// 同帧收到多个按键也按顺序更新光标，每一行的变更独立排队。F11 已由播放器统一接管。
void Library::SettingsKey(SDL_Keycode key) {
  using enum menu_settings::Setting;
  if (dismiss_)
    return;
  auto shortcut = [&](menu_settings::Setting id) {
    selected_setting_ = id;
    ++setting_steps_[id];
  };
  if (key == SDLK_ESCAPE || key == SDLK_RETURN || key == SDLK_KP_ENTER) {
    submit_settings_ = key != SDLK_ESCAPE;
    dismiss_ = true;
    MenuOperation(key == SDLK_ESCAPE ? "se_ft_sys_cansel_01"
                                     : "se_ft_sys_enter_01");
    return;
  }
  if (key == SDLK_UP || key == SDLK_DOWN || key == SDLK_TAB) {
    const int step = key == SDLK_UP ? -1 : 1;
    selected_setting_ = Cycle(selected_setting_, step, kSettingCount);
    if (opts_.touch_scale && selected_setting_ == kFullscreen)
      selected_setting_ = Cycle(selected_setting_, step, kSettingCount);
  } else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
    const int page = menu_settings::SectionForRow(selected_setting_);
    const auto& tabs = menu_settings::kTabs;
    selected_setting_ =
        tabs[Cycle(page, key == SDLK_PAGEUP ? -1 : 1, int(tabs.size()))].first;
  } else if (key == SDLK_LEFT || key == SDLK_RIGHT)
    setting_steps_[selected_setting_] += key == SDLK_LEFT ? -1 : 1;
  else if (key == SDLK_F2)
    shortcut(kStyle);
  else if (key == SDLK_F5)
    shortcut(kScale);
  else if (key == SDLK_F6)
    shortcut(kAa);
  else
    return;
  follow_setting_ = true;
  MenuOperation("se_ft_sys_select_01");
}

// 先应用所有已收到的按键，再绘制当前分区。切换分区或立即按确认时不丢弃同帧其他行的改动。
void Library::SettingsUi(Renderer& renderer) {
  using menu_settings::kTabs;
  using menu_settings::Setting;
  using enum menu_settings::Setting;
  using enum menu_settings::Section;
  if (ImGui::IsWindowAppearing() && !follow_setting_)
    selected_setting_ = game_ && game_->Page() == "start" ? kPlayMode : kStyle;
  constexpr const char* styles[]{"Mega Mix", "Future Tone"};
  constexpr const char* branches[]{"普通", "成功", "自动（演奏判定）"};
  constexpr const char* modes[]{"音乐游戏", "MV 鉴赏", "练习"};
  constexpr const char* aa[]{"MLAA", "FXAA", "关闭"};
  constexpr const char* scale[]{"1x", "1.5x", "2x"};
  constexpr const char* samples[]{"关闭", "2x", "4x"};
  auto& pipeline = renderer.Graphics().Settings();
  auto step = [&](Setting id, int value, const auto& labels) {
    return Cycle(value, setting_steps_[id], int(std::size(labels)));
  };
  int style = step(kStyle, toon_ ? 0 : 1, styles);
  int path = step(kBranch, auto_branch_ ? 2 : branch_ - 1, branches);
  int msaa = step(kSamples, renderer.CurrentMsaa() / 2, samples);
  int music = step(kTheme, selector_theme_ + 1, kBgmThemes);
  bool fullscreen = setting_steps_[kFullscreen] % 2 != 0;
  bool automatic = auto_preview_ != (setting_steps_[kPreview] % 2 != 0);
  pipeline.aa = step(kAa, pipeline.aa, aa);
  pipeline.scale = step(kScale, pipeline.scale, scale);
  play_mode_ = step(kPlayMode, play_mode_, modes);
  if (setting_steps_[kLyrics] % 2)
    rhythm_display_.lyrics = !rhythm_display_.lyrics;
  if (setting_steps_[kHitSound] % 2)
    rhythm_display_.hit_sounds = !rhythm_display_.hit_sounds;
  offset = ClampTimingMs(offset + setting_steps_[kOffset]);
  int& arcade_offset = rhythm_display_.arcade_offset;
  arcade_offset = ClampTimingMs(arcade_offset + setting_steps_[kArcadeOffset]);
  int song_offset =
      song_ ? ClampTimingMs(SongOffset(song_->id) + setting_steps_[kSongOffset])
            : 0;
  if (setting_steps_[kAssist] % 2)
    rhythm_display_.assist = !rhythm_display_.assist;
  for (int i = 0; i < std::abs(setting_steps_[kDifficulty]); ++i)
    ChangeLevel(setting_steps_[kDifficulty] > 0 ? 1 : -1);

  // 命令行临时禁用 DLC 时，只改变语言必须保留这次挂载的开关，不写回临时值。
  if (draft_language_.empty()) {
    draft_language_ = menu_language_;
    draft_dlc_ = opts_.assets.dlc;
  }
  if (ImGui::IsWindowAppearing())
    draft_render_percent_ = pipeline.quality.percent;
  draft_render_percent_ =
      std::clamp(draft_render_percent_ + setting_steps_[kRenderPercent],
                 SceneQuality::kMinPercent, SceneQuality::kMaxPercent);
  std::array<const char*, kMenuLanguages.size()> labels{};
  int language = 0;
  for (size_t i = 0; i < kMenuLanguages.size(); ++i) {
    labels[i] = kMenuLanguages[i].label.data();
    if (kMenuLanguages[i].code == draft_language_)
      language = int(i);
  }
  language = step(kLanguage, language, labels);
  bool dlc = draft_dlc_ != (setting_steps_[kDlc] % 2 != 0);
  // 对应设备使用浮点增益。未操作的滑块不应把旧存档的细分数值量化为百分比。
  const auto old_volumes = std::array{bgm_volume_, se_volume_, button_volume_};
  auto adjust = [&](Setting id, float& value) {
    if (setting_steps_[id])
      value = std::clamp(std::round(value * 100.f) + 5.f * setting_steps_[id],
                         0.f, 100.f) /
              100.f;
  };
  adjust(kBgm, bgm_volume_);
  adjust(kSe, se_volume_);
  adjust(kHit, button_volume_);
  adjust(kStage, stage_volume_);
  adjust(kDim, rhythm_display_.dim);
  std::fill_n(setting_steps_, kSettingCount, 0);

  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float tab_width =
      std::floor((ImGui::GetContentRegionAvail().x - 2 * gap) / 3.f);
  ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, {.5f, .5f});
  for (int i = 0; i < int(std::size(kTabs)); ++i) {
    if (i)
      ImGui::SameLine();
    if (ImGui::Selectable(kTabs[i].name,
                          menu_settings::SectionForRow(selected_setting_) == i,
                          ImGuiSelectableFlags_NoAutoClosePopups,
                          {tab_width, ImGui::GetFrameHeight()})) {
      selected_setting_ = kTabs[i].first;
      follow_setting_ = true;
      MenuOperation("se_ft_sys_select_01");
    }
  }
  ImGui::PopStyleVar();
  const auto active = menu_settings::SectionForRow(selected_setting_);
  const SettingRows rows{selected_setting_, follow_setting_,
                         std::max(1.f, opts_.touch_scale)};
  auto percent = [&](Setting id, const char* label, float& value) {
    int n = int(std::round(value * 100.f));
    if (rows.Slider(id, label, n, 0, 100, "%d%%"))
      value = n / 100.f;
  };
  // 小窗口仅滚动选项，保留分页与确认按钮。分区各自保留滚动位置。
  const float line = ImGui::GetFrameHeightWithSpacing();
  const float reserved = opts_.touch_scale ? 4.f : 6.f;
  const float panel =
      std::clamp(ImGui::GetIO().DisplaySize.y - reserved * line - 55.f,
                 3.f * line, 10.4f * line);
  ImGui::PushID("options-body");
  if (ImGui::BeginChild(kTabs[active].name, {0, panel},
                        ImGuiChildFlags_Borders)) {
    if (active == kGraphics) {
      rows.Choice(kStyle, "渲染风格  F2", style, styles);
      rows.Choice(kAa, "抗锯齿  F6", pipeline.aa, aa);
      rows.Choice(kScale, "超采样  F5", pipeline.scale, scale);
      rows.Slider(
          kRenderPercent, "渲染分辨率", draft_render_percent_,
          SceneQuality::kMinPercent, SceneQuality::kMaxPercent,
          ResolutionFormat(draft_render_percent_, pipeline.scale).c_str());
      ImGui::SetItemTooltip(
          "3D 场景的基础分辨率。超采样为 1x 时，100%% 对应原始像素。");
      rows.Choice(kSamples, "多重采样", msaa, samples);
      if (!opts_.touch_scale) {
        rows.Label(kFullscreen, "窗口模式  F11");
        if (ImGui::Button("切换全屏 / 窗口", {-1, 0})) {
          selected_setting_ = kFullscreen;
          fullscreen = !fullscreen;
        }
      }
      ImGui::Separator();
      rows.Choice(kLanguage, "菜单与曲库语言", language, labels);
      rows.Toggle(kDlc, "加载 DLC", dlc);
      ResourceStatus(rom_, opts_.assets, cpk_source_, kMenuLanguages[language],
                     dlc);
      if (game_ && game_->Language() != menu_language_)
        ImGui::TextDisabled("缺少语言资源的图层沿用日文");
    } else if (active == kRhythm) {
      if (song_)
        ImGui::Text("%s    %s", catalog::Pv(song_->id).c_str(),
                    song_->title.c_str());
      rows.Choice(kPlayMode, "演出模式", play_mode_, modes);
      const auto* chart = catalog::FindChart(song_, level_);
      ImGui::BeginDisabled(!chart);
      if (int direction = rows.Arrows(kDifficulty, "难度",
                                      chart ? chart->label.c_str() : "不可用"))
        ChangeLevel(direction);
      ImGui::EndDisabled();
      ChartSummary(song_, level_, scores_);
      rows.Choice(kBranch, "演出分支", path, branches);
      rows.Toggle(kLyrics, "显示歌词  L", rhythm_display_.lyrics);
      rows.Toggle(kHitSound, "打击音效", rhythm_display_.hit_sounds);
      percent(kDim, "演奏背景压暗", rhythm_display_.dim);
      rows.Slider(kOffset, "普通全曲校准", offset, -kTimingLimitMs,
                  kTimingLimitMs, "%+d ms");
      rows.Slider(kArcadeOffset, "街机全曲校准", arcade_offset, -kTimingLimitMs,
                  kTimingLimitMs, "%+d ms");
      ImGui::BeginDisabled(!song_);
      rows.Slider(kSongOffset, "当前单曲校准", song_offset, -kTimingLimitMs,
                  kTimingLimitMs, "%+d ms");
      ImGui::EndDisabled();
      rows.Toggle(kAssist, "同押辅助", rhythm_display_.assist);
      ImGui::TextDisabled("%s + 单曲    %+d ms    正值使判定点提前",
                          ArcadeController() ? "街机" : "普通",
                          PlaybackOffset() + song_offset);
    } else {
      percent(kBgm, "菜单音乐与试听", bgm_volume_);
      percent(kSe, "菜单音效", se_volume_);
      percent(kHit, "打击音量", button_volume_);
      percent(kStage, "演出音量", stage_volume_);
      ImGui::Separator();
      rows.Choice(kTheme, "菜单背景音乐", music, kBgmThemes);
      rows.Toggle(kPreview, "自动试听副歌", automatic);
      if (!rhythm_display_.hit_sounds)
        ImGui::TextDisabled("打击音效已关闭，可在节奏与演出页重新开启");
    }
  }
  ImGui::EndChild();
  ImGui::PopID();
  follow_setting_ = false;
  if (!opts_.touch_scale)
    ImGui::TextDisabled(
        "↑ ↓ 选择    ← → 调整    PgUp / PgDn 翻页    关闭后 Ctrl+F3 改键");
  // 仅复位当前分区。保留当前曲目的模式、难度，以及手动切换的窗口状态。
  if (ImGui::Button("恢复本页默认值")) {
    if (active == kGraphics) {
      style = msaa = pipeline.aa = pipeline.scale = language = 0;
      draft_render_percent_ = SceneQuality::kMaxPercent;
      dlc = true;
    } else if (active == kRhythm) {
      rhythm_display_ = {};
      offset = song_offset = path = 0;
    } else {
      bgm_volume_ = se_volume_ = button_volume_ = stage_volume_ = 1.f;
      music = 0;
      automatic = true;
    }
  }
  if (active == kRhythm) {
    ImGui::SameLine();
    if (ImGui::Button("当前校准归零")) {
      (ArcadeController() ? arcade_offset : offset) = 0;
      song_offset = 0;
    }
  }
  ImGui::SameLine();
  draft_language_ = kMenuLanguages[language].code;
  draft_dlc_ = dlc;
  const bool changed =
      dlc != opts_.assets.dlc || draft_language_ != menu_language_;
  if (ImGui::Button(changed ? "载入并保存    Enter" : "完成    Enter",
                    {-1, 0})) {
    submit_settings_ = true;
    show_settings_ = false;
  }

  toon_ = style == 0;
  // 连续按键可能在绘制前已切换到其他分区，仍须提交当前曲目的最后一次修改。
  if (song_ && SongOffset(song_->id) != song_offset)
    ApplyRhythm(song_->id, song_offset, rhythm_display_.assist);
  auto_branch_ = path == 2;
  if (!auto_branch_)
    branch_ = path + 1;
  for (int n = 0; n < 2 && renderer.CurrentMsaa() != 2 * msaa; ++n)
    renderer.CycleMsaa();
  if (fullscreen)
    renderer.ToggleFullscreen();
  if (menu_audio_ &&
      old_volumes != std::array{bgm_volume_, se_volume_, button_volume_})
    menu_audio_->SetVolumes(bgm_volume_, se_volume_, button_volume_);
  SetTheme(music - 1);
  if (auto_preview_ != automatic) {
    auto_preview_ = automatic;
    SchedulePreview();
  }
  if (std::exchange(submit_settings_, false)) {
    // 重挂会在成功后统一保存。只改分辨率时无须重读曲库。
    if (changed)
      RequestAssetReload();
    else if (ApplyRenderPercent(&renderer) && save_options_)
      save_options_();
  }
}

void Library::DrawAssetReload() {
  // 过渡帧不访问旧 AET、封面和试听。使用不确定时长的进度条，不假设当前读到了哪个包。
  const auto size = ImGui::GetIO().DisplaySize;
  ImGui::GetBackgroundDrawList()->AddRectFilled({0, 0}, size,
                                                IM_COL32(9, 15, 25, 255));
  ImGui::SetNextWindowPos({size.x * .5f, size.y * .5f}, ImGuiCond_Always,
                          {.5f, .5f});
  const float width = 410.f * std::max(1.f, opts_.touch_scale);
  ImGui::SetNextWindowSize({std::clamp(size.x - 32.f, 160.f, width), 0});
  constexpr auto flags =
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
  if (ImGui::Begin("###AssetReload", nullptr, flags)) {
    ImGui::TextUnformatted(cancel_reload_ ? "正在取消曲库载入…"
                                          : "正在重新载入曲库…");
    ImGui::ProgressBar(-float(ImGui::GetTime()), {-1, 0}, "");
    ImGui::BeginDisabled(cancel_reload_);
    if (ImGui::Button("取消    Esc / B", {-1, 0}))
      cancel_reload_ = true;
    ImGui::EndDisabled();
  }
  ImGui::End();
}
}  // namespace anydiva
