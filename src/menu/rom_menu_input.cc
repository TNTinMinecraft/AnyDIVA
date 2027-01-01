#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "menu/library.h"
#include "menu/library_catalog.h"
#include "menu/rom_menu_state.h"
#include "menu/selector_groups.h"
#include "resources/dsc.h"

namespace anydiva {
using rom_menu_internal::LayerSuffix;

// 切换时清空按键确认和滚轮余量。只有真正离开选曲页才重置封面与列表的计时。
void RomMenu::State::GoToPage(Page target) {
  if (page_ == Page::kCustom && custom_.step == CustomStep::kSound)
    StopHitPreview();
  if (page_ == Page::kCustom && target != Page::kCustom)
    clear_custom_previews_ = true;
  bool returning = page_ == Page::kStart && target == Page::kSongs;
  bool reopening = target == Page::kStart && window_closing_ >= 0;
  bool from_title = page_ == Page::kTitle;
  const bool from_subpage = page_ == Page::kOptions || page_ == Page::kCustom;
  page_ = target;
  page_opened_ = selection_moved_ = Now();
  scroll_direction_ = 0;
  confirmation_started_ = -1;
  wheel_remainder_ = 0;
  if (from_title)
    background_opened_ = page_opened_;
  selector_closing_ = -1;
  previous_main_item_ = artwork_index_ = outgoing_artwork_ = main_item_;
  artwork_start_frame_ = 0;
  setting_focus_ = 0;
  focus_changed_ = page_opened_;
  if (target == Page::kStart) {
    vocal_tracks_.clear();
    success_chart_ = nullptr;
    has_success_ = false;
    has_video_ = library_.CanChangeVideo();
    // 从设置或选人返回仍在编辑同一首歌。退回选曲后再打开才重读已确认的登记。
    if (registering_ && library_.song_ && !from_subpage) {
      registration_ = library_.Selection(Mode::kMovie, true);
      if (SettingAt(3) == Setting::kDifficulty)
        registration_.level = registration_.level == 2 ? 2 : 1;
      else
        registration_.level = library_.level_;
      if (!has_video_)
        registration_.alternate = false;
    }
  }
  if (target == Page::kOptions)
    OpenOptions();
  window_closing_ =
      returning && !library_.result_ && !UseStaticLayout() && window_alpha_ > 0
          ? page_opened_
          : -1;
  // 入场、退场曲线不同，快速折返时从相反曲线中寻找最接近当前透明度的帧。
  if (reopening || (window_closing_ >= 0 && window_alpha_ < 1)) {
    auto& book = GetBook("nswgam_songselector");
    auto name = book.Prefix() + "startsetting_window";
    float first = reopening ? 0 : book.Marker(name, "st_out", 50);
    float last = reopening ? book.Marker(name, "ed_in", 10)
                           : book.Marker(name, "ed_out", 59);
    float best = 2;
    for (int i = 0; i <= last - first && i < 60; ++i) {
      auto p = book.Anchor(name, "p_startsetting_selector_01", first + i);
      float distance = std::abs(p.alpha - window_alpha_);
      if (distance < best) {
        best = distance;
        if (reopening)
          page_opened_ = selection_moved_ - i / 60.;
        else
          window_closing_ = selection_moved_ - i / 60.;
      }
    }
  }
  if (target != Page::kStart && window_closing_ < 0)
    window_alpha_ = 0;
  if (target == Page::kSongs && !returning) {
    selector_opened_ = page_opened_;
    focused_song_ = shown_song_ = previous_song_ = nullptr;
    shown_level_ = -1;
  }
  if (page_ == Page::kMain) {
    registering_ = false;
    filter_tab_ = library_.category_ = library_.sort_ = library_.filter_ =
        library_.kana_group_ = library_.chart_group_ = 0;
    library_.descending_ = false;
    library_.Refresh();
  }
  if (page_ == Page::kGalleryTop)
    gallery_section_ = 0;
  if (page_ == Page::kTheater)
    film_index_ = 0;
  if (page_ == Page::kPlaylist) {
    registering_ = false;
    queue_index_ = 0;
    follow_queue_ = true;
  }
  notice_.clear();
}

// 列表每次平移一个槽。鼠标跨多项选中时直接定位，但仍让前后两张角色图独立进退场。
void RomMenu::State::SelectMainItem(int target) {
  if (target == main_item_)
    return;
  previous_main_item_ = main_item_;
  scroll_direction_ = target == (main_item_ + 1) % 6   ? 1
                      : target == (main_item_ + 5) % 6 ? -1
                                                       : 0;
  main_item_ = target;
  selection_moved_ = Now();
}

// 角色表和五十音表的末项都是收藏。KAITO 与 MEIKO 在原始图集中的顺序与曲库相反。
int RomMenu::State::FavoriteTab() const {
  if (library_.sort_ == selector::kByStars)
    return selector::Stars(library_.level_).count + 1;
  if (library_.sort_ == selector::kByGrade)
    return 6;
  return library_.sort_ == selector::kByName ? 11 : 7;
}

// 难度切换会改变星级槽数。用当前分组反查 AET 槽，防止使用上一难度的定位点。
void RomMenu::State::SyncChartTab() {
  if (library_.sort_ != selector::kByStars &&
      library_.sort_ != selector::kByGrade)
    return;
  if (library_.category_ == catalog::kFavorites)
    filter_tab_ = FavoriteTab();
  else if (!library_.chart_group_)
    filter_tab_ = 0;
  else
    filter_tab_ = library_.sort_ == selector::kByGrade
                      ? library_.chart_group_
                      : library_.chart_group_ -
                            selector::Stars(library_.level_).first + 1;
}

// 原始分组槽号从 1 开始，0 代表全部。收藏页独立于星级、成绩页。
int RomMenu::State::ChartKey(int tab) const {
  if (tab <= 0 || tab >= FavoriteTab())
    return 0;
  if (library_.sort_ == selector::kByStars)
    return selector::Stars(library_.level_).first + tab - 1;
  return library_.sort_ == selector::kByGrade ? tab : 0;
}

// 只跳过收藏和缺谱分组。常规页签由曲库刷新统一决定是否回退。
bool RomMenu::State::IsTabEmpty(int tab) const {
  if (tab == FavoriteTab())
    return library_.favorites_.empty();
  const int key = ChartKey(tab);
  return key && !library_.chart_groups_.test(key);
}

// 按当前排序解释 AET 槽位。空分组回到全部曲目，避免光标指向已过滤的歌曲。
void RomMenu::State::SetFilter(int tab) {
  bool star = tab == FavoriteTab();
  if (star && library_.favorites_.empty()) {
    ShowHint("收藏为空，按 F1 收藏曲目");
    return;
  }
  if (tab && IsTabEmpty(tab)) {
    ShowHint("此分组暂无曲目");
    return;
  }
  filter_tab_ = tab;
  library_.kana_group_ = library_.sort_ == selector::kByName && !star ? tab : 0;
  bool chart = library_.sort_ == selector::kByStars ||
               library_.sort_ == selector::kByGrade;
  library_.filter_ = library_.sort_ == selector::kByName || star || chart ? 0
                     : tab == 5                                           ? 6
                     : tab == 6                                           ? 5
                                                                          : tab;
  library_.chart_group_ = ChartKey(tab);
  library_.category_ = star ? catalog::kFavorites : catalog::kAll;
  library_.Refresh();
  scroll_direction_ = 0;
  if (!library_.song_) {
    filter_tab_ = library_.category_ = library_.filter_ = library_.kana_group_ =
        library_.chart_group_ = 0;
    library_.Refresh();
    ShowHint("所选范围内没有已安装曲目");
  }
}

// 每套 AET 先排分组，再排全部和收藏。空成绩组可能连续出现，至少有「全部」可选。
void RomMenu::State::StepFilter(int step) {
  SyncChartTab();
  const int last = FavoriteTab();
  const int count = last + 1;
  int k = filter_tab_ == 0      ? last - 1
          : filter_tab_ == last ? last
                                : filter_tab_ - 1;
  for (int i = 0; i < count; ++i) {
    k = (k + count + step) % count;
    const int tab = k == last ? last : k == last - 1 ? 0 : k + 1;
    if (!IsTabEmpty(tab)) {
      SetFilter(tab);
      return;
    }
  }
}

// 从播放列表进入选曲，登记时使用当前阵容和音轨，返回后仍选中刚登记的曲目。
void RomMenu::State::StartRegistration() {
  registering_ = true;
  GoToPage(Page::kSongs);
  SetFilter(0);
  ShowHint("选择歌曲后确认登记，Esc 返回播放列表");
}

// 已有歌曲仅定位到原位置，登记不改变队列中其他曲目的顺序。
void RomMenu::State::RegisterSong() {
  if (!library_.song_)
    return;
  auto found = std::find(library_.queue_.begin(), library_.queue_.end(),
                         library_.song_->id);
  const bool append = found == library_.queue_.end();
  int index = int(found - library_.queue_.begin());
  if (append)
    library_.ToggleQueue();
  if (!SettingEnabled(Setting::kSuccess))
    registration_.branch = 1;
  library_.registrations_[library_.song_->id] = registration_;
  GoToPage(Page::kPlaylist);
  queue_index_ = index;
  ShowHint(append ? "已加入播放列表" : "该歌曲已在播放列表中");
}

// 移动已选行，越界时保留原顺序。下次连播从新光标开始。
void RomMenu::State::MoveQueueItem(int direction) {
  int target = queue_index_ + direction;
  if (queue_index_ < 0 || queue_index_ >= int(library_.queue_.size()) ||
      target < 0 || target >= int(library_.queue_.size()))
    return;
  std::swap(library_.queue_[queue_index_], library_.queue_[target]);
  queue_index_ = target;
  library_.queue_position_ = 0;
  follow_queue_ = true;
  library_.MenuOperation("se_ft_music_selector_set_change_01");
}

// n 是过滤后列表中的下标。鼠标直接点击时 direction 为零，跳过逐行滑动动画。
void RomMenu::State::SelectSong(int n, int direction) {
  if (n == library_.index_)
    return;
  library_.Select(n);
  scroll_direction_ = direction;
  selection_moved_ = Now();
}

// 确认完成后统一执行跳转。演出请求失败则停留在启动页，保留当前选项。
void RomMenu::State::Accept() {
  if (page_ == Page::kTitle)
    GoToPage(Page::kMain);
  else if (page_ == Page::kMain) {
    switch (main_item_) {
      case 0:
        GoToPage(Page::kSongs);
        break;
      case 1:
        if (!library_.song_ || library_.song_->MusicOnly()) {
          GoToPage(Page::kSongs);
          ShowHint("请选择 3D MV，再按 R 设置阵容");
        } else
          OpenCustom();
        break;
      case 2:
        GoToPage(Page::kPlaylist);
        break;
      case 3:
        GoToPage(Page::kGalleryTop);
        break;
      case 4:
        GoToPage(Page::kContent);
        break;
      case 5:
        GoToPage(Page::kOptions);
        break;
    }
  } else if (page_ == Page::kSongs)
    GoToPage(Page::kStart);
  else if (page_ == Page::kStart) {
    if (registering_) {
      RegisterSong();
      return;
    }
    library_.Launch(StartMode());
    if (library_.result_)
      GoToPage(Page::kSongs);
  } else if (page_ == Page::kGalleryTop) {
    constexpr Gallery::Page gallery_pages[]{
        Gallery::Page::kRecords,  Gallery::Page::kRanking,
        Gallery::Page::kTutorial, Gallery::Page::kTheater,
        Gallery::Page::kStaff,    Gallery::Page::kLicense};
    if (gallery_section_ == 3)
      GoToPage(Page::kTheater);
    else
      library_.OpenGallery(gallery_pages[gallery_section_]);
  } else if (page_ == Page::kTheater) {
    library_.OpenGallery(Gallery::Page::kTheater);
    library_.gallery_.Play(Gallery::Page::kTheater, film_index_);
  } else if (page_ == Page::kPlaylist) {
    if (library_.queue_.empty())
      StartRegistration();
    else
      library_.BeginPlaylist(std::size_t(queue_index_));
  } else if (page_ == Page::kContent)
    GoToPage(Page::kSongs);
  else if (page_ == Page::kOptions)
    OpenExtendedOptions();
}

// 标题、主菜单和开始设置需等待确认动画，离线交互测试可立即执行。
void RomMenu::State::Press() {
  if (confirmation_started_ >= 0)
    return;
  library_.MenuOperation(page_ == Page::kTitle ? "se_ft_main_enter_01"
                         : page_ == Page::kStart
                             ? "se_ft_music_selector_enter_01"
                             : "se_ft_sys_enter_01");
  bool fast = UseStaticLayout() && library_.opts_.action != "--check-flow";
  if (fast ||
      (page_ != Page::kTitle && page_ != Page::kStart && page_ != Page::kMain))
    Accept();
  else
    confirmation_started_ = Now();
}

// 原唱使用空路径作为首项，后续按 ROM 编号保留可用音轨。只缓存本次窗口的目录结果。
const RomMenu::State::VocalList& RomMenu::State::VocalTracks() {
  if (!vocal_tracks_.empty())
    return vocal_tracks_;
  const auto& labels = locale_.Labels();
  auto& rows = vocal_tracks_;
  rows.emplace_back(std::filesystem::path{}, labels.original);
  auto& s = *library_.song_;
  for (auto& [id, path] : s.vocal_files) {
    if (!catalog::AvailableFile(path))
      continue;
    if (auto label = s.vocal_names.find(id); label != s.vocal_names.end())
      rows.emplace_back(path, label->second);
    else
      rows.emplace_back(path, s.vocal_characters.contains(id)
                                  ? s.vocal_characters.at(id)
                                  : "Vocal " + std::to_string(id + 1));
  }
  for (auto& [id, path] : s.alternate_files) {
    if (!catalog::AvailableFile(path))
      continue;
    auto label = s.alternate_names.find(id);
    rows.emplace_back(
        path, label == s.alternate_names.end()
                  ? std::string(labels.alternate) + " " + std::to_string(id + 1)
                  : label->second);
  }
  return rows;
}

// direction 为零时只读取标签，正负值分别向后、向前切换音轨。
std::string RomMenu::State::SelectVocal(int direction) {
  const auto& rows = VocalTracks();
  if (rows.size() == 1)
    return {};
  auto id = library_.song_->id;
  std::size_t n = 0;
  if (auto i = library_.tracks_.find(id); i != library_.tracks_.end())
    for (std::size_t j = 1; j < rows.size(); ++j)
      if (rows[j].first == i->second)
        n = j;
  if (direction) {
    n = direction > 0 ? (n + 1) % rows.size()
                      : (n + rows.size() - 1) % rows.size();
    if (n)
      library_.tracks_[id] = rows[n].first;
    else
      library_.tracks_.erase(id);
    library_.SchedulePreview();
  }
  return rows[n].second;
}

Mode RomMenu::State::StartMode() const {
  return play_mode_ == 1   ? Mode::kMovie
         : play_mode_ == 2 ? Mode::kPractice
                           : Mode::kRhythm;
}

// 6F802F、6F812F、6F81E5、6F82C0 的三行顺序。演奏第三行优先显示
// 更换 PV，练习固定为歌者。登记仅在没有替代场景的 401–405 上切换谱面。
RomMenu::State::Setting RomMenu::State::SettingAt(int row) const {
  if (row == 0)
    return Setting::kMode;
  if (registering_ || StartMode() == Mode::kMovie) {
    if (row == 1)
      return Setting::kSuccess;
    if (row == 2)
      return Setting::kVocal;
    const int pv = library_.song_ ? library_.song_->id : 0;
    if (registering_ && pv >= 401 && pv <= 405 && !has_video_)
      return Setting::kDifficulty;
    return Setting::kVideo;
  }
  if (row == 1)
    return StartMode() == Mode::kRhythm ? Setting::kNoFail
                                        : Setting::kPracticeStart;
  if (row == 2)
    return Setting::kModifier;
  return StartMode() == Mode::kRhythm && has_video_ ? Setting::kVideo
                                                   : Setting::kVocal;
}

// 按当前谱面的实际 DSC 选择分支开关。读取失败仍能退出弹窗或切换模式，
// 播放提交时由统一检查返回资源错误。替代音轨不等于另一首 PV。
bool RomMenu::State::SettingEnabled(Setting item) {
  if (item == Setting::kDifficulty)
    return catalog::FindChart(library_.song_, 1) &&
           catalog::FindChart(library_.song_, 2);
  if (item == Setting::kVideo)
    return has_video_;
  if (item == Setting::kVocal)
    return VocalTracks().size() > 1;
  if (item != Setting::kSuccess)
    return true;

  const auto* chart = catalog::FindChart(
      library_.song_, registering_ ? registration_.level : library_.level_);
  if (!chart)
    return false;
  if (chart != success_chart_) {
    success_chart_ = chart;
    try {
      has_success_ = DscScript::Load(chart->path).has_alternates;
    } catch (const std::exception&) {
      has_success_ = false;
    }
  }
  return has_success_;
}

// 设置行从上至下编号 1、2、3，开始按钮为 0。三行都不可用时，焦点停留在开始按钮。
void RomMenu::State::MoveSettingFocus(int step) {
  int next = setting_focus_;
  do {
    next = (next + step + 4) % 4;
  } while (!SettingEnabled(SettingAt(next)));
  if (setting_focus_ != next) {
    setting_focus_ = next;
    focus_changed_ = Now();
    library_.MenuOperation("se_ft_sys_select_01");
  }
}

// 键盘、手柄与鼠标走同一分派。MV 成功效果是播放请求的固定分支，
// 保留普通演奏独立的自动判定偏好。登记只更改即将写入歌单的版本。
void RomMenu::State::ChangeSetting(int id, int step) {
  const auto item = SettingAt(id);
  if (!SettingEnabled(item))
    return;
  switch (item) {
    case Setting::kMode:
      if (registering_)
        return;
      play_mode_ = (play_mode_ + step + 3) % 3;
      focus_changed_ = Now();
      break;
    case Setting::kNoFail:
      library_.no_fail_ = !library_.no_fail_;
      break;
    case Setting::kModifier: {
      int& modifier = library_.rhythm_display_.modifier;
      modifier = (modifier + step + 4) % 4;
      break;
    }
    case Setting::kPracticeStart: {
      // 6F8AF4 以整秒调整并给结尾留 30 秒。单步回绕，快速调整停在边界。
      int& start = library_.practice_start_;
      const double last = library_.PracticeLimit();
      const double next = double(start) + step;
      if (step == 1 && next > last)
        start = 0;
      else if (step == -1 && next < 0)
        start = int(last);
      else
        start = int(std::clamp(next, 0., last));
      break;
    }
    case Setting::kDifficulty:
      registration_.level = registration_.level == 2 ? 1 : 2;
      break;
    case Setting::kVocal:
      SelectVocal(step);
      break;
    case Setting::kSuccess: {
      int& branch = registering_ ? registration_.branch : library_.branch_;
      branch = branch == 2 ? 1 : 2;
      break;
    }
    case Setting::kVideo:
      if (!registering_)
        return library_.ToggleVideo(StartMode() == Mode::kRhythm);
      registration_.alternate = !registration_.alternate;
      break;
  }
  library_.MenuOperation("se_ft_music_selector_set_change_01");
}

// 按页面解释逻辑按键。确认动画期间只接受取消，以免改动正在提交的选项。
void RomMenu::State::HandleKey(SDL_Keycode key) {
  if (page_ == Page::kCustom)
    return CustomKey(key);
  if (selector_closing_ >= 0)
    return;
  if (page_ == Page::kOptions) {
    if (extended_options_) {
      ExtendedKey(key);
      return;
    }
    if (!option_assets_) {
      if (key == SDLK_ESCAPE)
        GoToPage(Page::kMain);
      return;
    }
    if (key == SDLK_ESCAPE && !library_.error.empty() &&
        options_.Prompt() == OptionMenu::Dialog::kNone)
      library_.error.clear();
    else
      OptionKey(key);
    return;
  }
  // 6F846D 的备用方向键只在开始设置生效。G 保留在选曲页作为快速演奏。
  if (page_ == Page::kStart) {
    if (key == SDLK_w || key == SDLK_y)
      key = SDLK_UP;
    else if (key == SDLK_s || key == SDLK_h)
      key = SDLK_DOWN;
    else if (key == SDLK_a || (key == SDLK_g && setting_focus_))
      key = SDLK_LEFT;
    else if (key == SDLK_d || key == SDLK_j)
      key = SDLK_RIGHT;
  }
  if (key == SDLK_ESCAPE) {
    if (confirmation_started_ >= 0) {
      confirmation_started_ = -1;
      return;
    }
    if (!library_.error.empty()) {
      library_.error.clear();
      return;
    }
    if (page_ == Page::kSongs && !UseStaticLayout())
      selector_closing_ = Now();
    else if (page_ == Page::kTitle || page_ == Page::kMain)
      library_.Close();
    else if (page_ == Page::kSongs && registering_)
      GoToPage(Page::kPlaylist);
    else if (page_ == Page::kTheater) {
      GoToPage(Page::kGalleryTop);
      gallery_section_ = 3;
    } else
      GoToPage(page_ == Page::kStart ? Page::kSongs : Page::kMain);
    return;
  }
  if (confirmation_started_ >= 0)
    return;
  if (key == SDLK_F5) {
    library_.OpenGallery(Gallery::Page::kTheater);
    return;
  }
  if (page_ == Page::kStart && setting_focus_ &&
      (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE)) {
    ChangeSetting(setting_focus_, 1);
    return;
  }
  if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE ||
      (page_ == Page::kTitle && key >= 32 && key <= 126)) {
    Press();
    return;
  }
  int d = key == SDLK_UP || key == SDLK_LEFT      ? -1
          : key == SDLK_DOWN || key == SDLK_RIGHT ? 1
                                                  : 0;
  bool vertical = key == SDLK_UP || key == SDLK_DOWN;
  if (page_ == Page::kPlaylist && (key == SDLK_INSERT || key == SDLK_n)) {
    StartRegistration();
    return;
  }
  if (page_ == Page::kMain && d)
    SelectMainItem((main_item_ + d + 6) % 6);
  else if (page_ == Page::kGalleryTop && d) {
    gallery_section_ = (gallery_section_ + d + 6) % 6;
    selection_moved_ = Now();
  } else if (page_ == Page::kTheater && d) {
    film_index_ = (film_index_ + d + 5) % 5;
    selection_moved_ = Now();
  } else if (page_ == Page::kPlaylist && !library_.queue_.empty()) {
    int n = int(library_.queue_.size());
    if (key == SDLK_q || key == SDLK_e)
      MoveQueueItem(key == SDLK_q ? -1 : 1);
    else if (d) {
      queue_index_ = (queue_index_ + n + d) % n;
      follow_queue_ = true;
    } else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN || key == SDLK_HOME ||
               key == SDLK_END) {
      queue_index_ =
          key == SDLK_HOME ? 0
          : key == SDLK_END
              ? n - 1
              : std::clamp(queue_index_ + (key == SDLK_PAGEUP ? -8 : 8), 0,
                           n - 1);
      follow_queue_ = true;
    } else if (key == SDLK_DELETE || key == SDLK_a) {
      library_.registrations_.erase(library_.queue_[queue_index_]);
      library_.queue_.erase(library_.queue_.begin() + queue_index_);
      queue_index_ = std::clamp(queue_index_, 0, std::max(0, n - 2));
      library_.queue_position_ = 0;
      follow_queue_ = true;
      library_.MenuOperation("se_ft_music_selector_set_change_01");
    }
  } else if (page_ == Page::kStart) {
    if (vertical)
      MoveSettingFocus(d);
    else if (d)
      ChangeSetting(setting_focus_, d);
    else if ((key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) &&
             SettingAt(setting_focus_) == Setting::kPracticeStart)
      ChangeSetting(setting_focus_, key == SDLK_PAGEUP ? -10 : 10);
    else if ((key == SDLK_g || key == SDLK_v || key == SDLK_t) &&
             !registering_) {
      setting_focus_ = 0;
      play_mode_ = key == SDLK_g ? 0 : key == SDLK_v ? 1 : 2;
      focus_changed_ = Now();
    } else if (key == SDLK_o)
      OpenExtendedOptions();
    else if (key == SDLK_r)
      OpenCustom();
    else if (key == SDLK_SLASH)
      ShowHint(
          "↑↓ 选择    ←→ 切换    R 选人    F3 画风    F4 服装    O 设置    F7 菜单");
    else if (key == SDLK_c)
      SelectVocal(1);
  } else if (page_ == Page::kSongs) {
    int n = int(library_.view_.size());
    if (!n)
      return;
    if (vertical)
      SelectSong((library_.index_ + n + d) % n, d);
    else if (d)
      library_.ChangeLevel(d);
    else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN)
      SelectSong(library_.index_ + (key == SDLK_PAGEUP ? -8 : 8));
    else if (key == SDLK_HOME || key == SDLK_END)
      SelectSong(key == SDLK_HOME ? 0 : n - 1);
    else if (key == SDLK_q || key == SDLK_e)
      StepFilter(key == SDLK_e ? 1 : -1);
    else if (key == SDLK_f || key == SDLK_t) {
      library_.sort_ = (library_.sort_ + 1) % selector::kSortCount;
      SetFilter(0);
      static constexpr const char* kSortLabels[]{
          "按角色排序",  "按五十音排序",       "按作者排序",
          "按 BPM 排序", "按当前难度星级排序", "按当前难度成绩排序"};
      ShowHint(kSortLabels[library_.sort_]);
    } else if (key == SDLK_p) {
      if (!library_.song_ || library_.song_->preview_length <= 0)
        ShowHint("此曲没有副歌试听片段");
      else
        library_.TogglePreview();
    } else if (key == SDLK_b) {
      if (library_.category_ == catalog::kPlaylist)
        SetFilter(0);
      else if (library_.queue_.empty())
        ShowHint("播放列表为空，按 A 加入曲目");
      else {
        SetFilter(0);
        library_.category_ = catalog::kPlaylist;
        library_.sort_ = 0;
        library_.Refresh();
        ShowHint("播放列表顺序    B 返回全部歌曲");
      }
    } else if (key == SDLK_F1) {
      int id = library_.song_->id;
      library_.ToggleFavorite();
      if (filter_tab_ == FavoriteTab() &&
          library_.category_ != catalog::kFavorites)
        filter_tab_ = 0;
      ShowHint(library_.favorites_.contains(id) ? "已收藏" : "已取消收藏");
    } else if (key == SDLK_a) {
      library_.ToggleQueue();
      ShowHint("歌单    " + std::to_string(library_.queue_.size()) + " 首");
    } else if (key == SDLK_r)
      OpenCustom();
    else if (key == SDLK_SLASH)
      ShowHint(
          "P 试听    F1 收藏    A 歌单    T 排序    R 选人    F3 画风    F4 服装    F7 菜单    Ctrl+F 搜索");
    else if (key == SDLK_o)
      OpenExtendedOptions();
    else if (key == SDLK_g || key == SDLK_v) {
      GoToPage(Page::kStart);
      HandleKey(key);
    }
  }
}

// 开始设置页仍显示乐曲专属阵容卡。先消费卡片点击，避免误触窗外返回。
// 每十帧是一种演出人数布局。头像顶部高于底板，会与封面重叠，须优先接收点击。
RomMenu::State::CastHit RomMenu::State::HitCastCard(const Song& song, float x,
                                                    float y) {
  auto it = books_.find("nswgam_songselector");
  // 首帧尚未载入布局时，保留原始底板位置，输入路径不主动解包资源。
  if (it == books_.end()) {
    if (LayoutAnchor{1866, 888}.Hit(x, y, 66, 60))
      return CastHit::kWardrobe;
    return LayoutAnchor{1677, 827}.Hit(x, y, 448, 138) ? CastHit::kActor
                                                       : CastHit::kNone;
  }
  auto& book = it->second;
  auto count = portrait_pv_ == song.id ? portraits_.size() : song.cast.size();
  if (!count)
    return CastHit::kNone;
  int slots = int(std::min<std::size_t>(count, 6));
  float frame = 10 * slots - 1;
  auto layer = book.Prefix() + "module_setting";
  // F4 键帽位于底板之上。优先命中键帽，照片和其余底板保留选人操作。
  if (book.Anchor(layer + "_rs", "key_help_lv_tab_01", 0).Hit(x, y, 66, 60))
    return CastHit::kWardrobe;
  if (book.Anchor(layer, book.Prefix() + "setting_base.pic", frame).Hit(x, y) ||
      book.Anchor(layer, book.Prefix() + "setting_base2.pic", frame).Hit(x, y))
    return CastHit::kActor;
  for (int slot = 1; slot <= slots; ++slot)
    if (book.Anchor(layer,
                    book.Prefix() + "setting_chara_" + LayerSuffix(slot) +
                        "_dummy.pic",
                    frame)
            .Hit(x, y))
      return CastHit::kActor;
  return CastHit::kNone;
}

// 先处理弹窗、返回、角色卡和底栏，未消费的点击再交给当前帧的图层。滚轮按整行累加。
bool RomMenu::State::HandlePointer(float x, float y, float wheel, bool left,
                                   bool right) {
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(wheel) ||
      x < 0 || x >= 1920 || y < 0 || y >= 1080 || library_.confirm_exit_ ||
      library_.confirm_clear_ || library_.show_cast_ ||
      library_.show_settings_ || library_.show_about_) {
    wheel_remainder_ = 0;
    return true;
  }
  if (page_ == Page::kOptions) {
    if (extended_options_) {
      if (right)
        ExtendedKey(SDLK_ESCAPE);
      else
        ExtendedPointer(x, y, wheel, left);
    } else if (!option_assets_) {
      if (right)
        HandleKey(SDLK_ESCAPE);
    } else if (right)
      OptionKey(SDLK_ESCAPE);
    else
      OptionPointer(x, y, wheel, left);
    return true;
  }
  // 编辑器直接从 ImGuiIO 取画布笔迹，不让右键、滚轮穿透到外层衣橱。
  if (page_ == Page::kCustom && custom_.step == CustomStep::kShirtEditor)
    return true;
  if (right) {
    library_.MenuOperation("se_ft_sys_cansel_01");
    HandleKey(SDLK_ESCAPE);
    return true;
  }
  if (confirmation_started_ >= 0 || selector_closing_ >= 0)
    return true;
  if (page_ == Page::kCustom && wheel != 0 && !left) {
    wheel_remainder_ = std::clamp(wheel_remainder_ - wheel, -12.f, 12.f);
    int step = int(wheel_remainder_);
    wheel_remainder_ -= step;
    bool list = custom_.step == CustomStep::kList;
    if (step)
      CustomKey(list ? (step > 0 ? SDLK_RIGHT : SDLK_LEFT)
                     : (step > 0 ? SDLK_DOWN : SDLK_UP));
    return true;
  }
  if (left && (page_ == Page::kTitle || page_ == Page::kMain) && y >= 1015 &&
      (page_ == Page::kTitle ? x >= 1695 : x < 210)) {
    // 提交本帧借用的纹理后才能销毁 RomMenu。
    library_.MenuOperation("se_ft_sys_cansel_01");
    switch_menu_ = true;
    return true;
  }
  if (left && (page_ == Page::kSongs || page_ == Page::kStart) &&
      window_closing_ < 0 && library_.song_ && !library_.song_->MusicOnly()) {
    const CastHit card = HitCastCard(*library_.song_, x, y);
    if (card == CastHit::kActor || card == CastHit::kWardrobe) {
      if (card == CastHit::kWardrobe)
        library_.OpenCast(true);
      else
        OpenCustom();
      return true;
    }
  }
  if (!left && wheel != 0 && (page_ == Page::kMain || page_ == Page::kSongs) &&
      window_closing_ < 0) {
    wheel_remainder_ = std::clamp(wheel_remainder_ - wheel, -1024.f, 1024.f);
    int step = int(wheel_remainder_);
    wheel_remainder_ -= step;
    if (!step)
      return true;
    int n = page_ == Page::kMain ? 6 : int(library_.view_.size());
    if (!n || step % n == 0)
      return true;
    int target =
        ((page_ == Page::kMain ? main_item_ : library_.index_) + n + step % n) %
        n;
    int direction = step > 0 ? 1 : -1;
    if (page_ == Page::kMain) {
      SelectMainItem(target);
      library_.MenuOperation("se_ft_sys_select_01");
    } else
      SelectSong(target, std::abs(step) == 1 ? direction : 0);
    return true;
  }
  return false;
}

}  // namespace anydiva
