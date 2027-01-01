#include "menu/library.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

#include "media/audio_output.h"
#include "menu/library_catalog.h"
#include "menu/selector_groups.h"

namespace anydiva {
// 先销毁编辑器及其工作线程，再销毁编辑器引用的服装目录。
Library::~Library() = default;

// 还原每首歌的偏好和命令行覆盖后，再按当前曲目预热角色卡片。
Library::Library(const Rom& r, const Options& o, Scores& s)
    : rom_(r),
      opts_(o),
      scores_(s),
      covers_(r),
      gallery_(r, o, s),
      toon_(o.toon),
      branch_(o.branch),
      auto_branch_(o.auto_branch),
      cast_editor_(r, outfits_),
      offset(ClampTimingMs(o.offset)) {
  if (o.prefs)
    system_ = o.prefs->system;
  if (!o.check)
    SetAudioOutput(system_.audio_device);
  menu_audio_ = std::make_unique<MenuAudio>(rom_.root, o.muted || o.check);
  song_ = o.pv ? r.Find(o.pv) : &r.songs.front();
  auto mode = o.menu;
  if (o.prefs) {
    const auto& p = *o.prefs;
    if (mode.empty())
      mode = p.menu;
    if (!o.pv && p.pv && r.Find(p.pv))
      song_ = r.Find(p.pv);
    level_ = std::clamp(p.level, 0, catalog::kLevelCount - 1);
    play_mode_ = std::clamp(p.play_mode, 0, 2);
    rhythm_display_ = p.rhythm_display;
    rhythm_display_.arcade_offset =
        ClampTimingMs(rhythm_display_.arcade_offset);
    no_fail_ = p.no_fail;
    favorites_.insert(p.favorites.begin(), p.favorites.end());
    auto_preview_ = p.auto_preview;
    selector_theme_ = std::clamp(p.selector_theme, -1, 2);
    RestoreSongs(p);
    bgm_volume_ = std::clamp(p.music_volume, 0.f, 1.f);
    se_volume_ = std::clamp(p.sfx_volume, 0.f, 1.f);
    button_volume_ = std::clamp(p.voice_volume, 0.f, 1.f);
    stage_volume_ = std::clamp(p.stage_volume, 0.f, 1.f);
    cover_grid_ = p.view == "grid";
  }
  menu_audio_->SetVolumes(bgm_volume_, se_volume_, button_volume_);
  const bool check_rom_menu = o.action == "--check-menu" ||
                              o.action == "--check-flow" ||
                              o.action == "--check-fullscreen-menu";
  if (check_rom_menu)
    mode = "rom";
  else if (o.check && (mode.empty() || o.action == "--check-controls"))
    mode = "imgui";
  preferred_menu_ = mode == "imgui" ? "imgui" : "rom";
  // 无命令行覆盖时沿用保存的 ROM 语言。默认日文，保留旧版配置文件的显示方式。
  if (!o.menu_language.empty())
    menu_language_ = o.menu_language;
  else if (o.prefs)
    menu_language_ = o.prefs->menu_language;
  cpk_source_ = r.mount && (o.open_assets || AssetIsFile(r.source / "diva_main.cpk"));
  dlc_enabled_ = o.prefs ? o.prefs->dlc_enabled : o.assets.dlc;
  if (mode != "imgui") {
    game_ = std::make_unique<RomMenu>(*this,
                                      (o.pv || o.mode != Mode::kLibrary) &&
                                          !check_rom_menu,
                                      menu_language_);
    if (o.mode == Mode::kLibrary && !o.prefs)
      level_ = 1;
  }
  Refresh();
  if (!o.difficulty.empty()) {
    int i = 0;
    for (; i < catalog::kLevelCount && catalog::kLevels[i] != o.difficulty;
         ++i) {
    }
    if (i >= catalog::kLevelCount || !catalog::FindChart(song_, i))
      throw std::invalid_argument(catalog::Pv(song_->id) + " has no " +
                                  o.difficulty + " chart");
    if (level_ != i) {
      level_ = i;
      // 初次 Refresh 使用偏好难度，命令行覆盖后也要刷新 ROM 的曲目数与分组。
      if (game_)
        Refresh();
    }
  }
  if (o.standard_cast || !o.cast.empty()) {
    // 开始后台载入前会先自动保存。命令行若显式指定了缺件或非法的造型，
    // 必须先拒绝整次覆盖，避免把坏键写入该曲的旧阵容。存档恢复仍逐槽回退。
    if (outfits_.empty())
      outfits_ = LoadWardrobe(rom_);
    const auto selection = o.standard_cast ? StandardCast(*song_) : o.cast;
    ResolveCast(*song_, outfits_, selection);
    choices_[song_->id] = selection;
  }
  if (o.alternate_pv) {
    if (o.mode != Mode::kMovie && o.mode != Mode::kLibrary)
      throw std::invalid_argument("--alternate-pv 仅用于 MV 鉴赏");
    if (!o.pv || !CanChangeVideo())
      throw std::invalid_argument(
          "--alternate-pv 需要指定有替代演出的 PV 和难度");
    alternate_videos_.insert(song_->id);
  }
  if (o.mode != Mode::kLibrary) {
    Launch(o.mode);
    if (result_ && o.mode == Mode::kMovie)
      result_->start = o.start;
  }
  if (!o.check && o.mode == Mode::kLibrary && song_)
    cast_editor_.WarmUp(*song_, ScopedCast(*song_));
}

bool Library::DrawLoading(Renderer& renderer, int pv, int background,
                          double elapsed) {
  if (!game_ && !loading_menu_)
    loading_menu_ = std::make_unique<RomMenu>(*this, true, menu_language_);
  auto& menu = game_ ? game_ : loading_menu_;
  return menu->DrawLoading(renderer, pv, background, elapsed);
}

std::string_view Library::MenuPage() const {
  if (confirm_exit_)
    return "exit";
  if (gallery_.Active())
    return "gallery";
  return game_ ? game_->Page() : "imgui";
}

// 单调测试时钟只影响菜单 AET。未显式接入时仍按导航测试约定采样静帧。
void Library::SetMenuFrame(double frame) {
  if (!opts_.check)
    return;
  if (!std::isfinite(frame) || frame < 0 || frame < menu_animation_frame_)
    throw std::invalid_argument(
        "Menu frame must be finite, nonnegative and monotonic");
  menu_animation_frame_ = frame;
}

void Library::SwitchMenu(bool persist) {
  loading_menu_.reset();
  if (game_)
    game_->CancelOptionPreview();
  StopPreview();
  editing_ = focus_ = false;
  if (game_)
    game_.reset();
  else
    game_ = std::make_unique<RomMenu>(*this, true, menu_language_);
  ClearFilters(true);
  Refresh();
  if (persist) {
    preferred_menu_ = game_ ? "rom" : "imgui";
    if (opts_.prefs)
      opts_.prefs->menu = preferred_menu_;
  }
  SchedulePreview();
}

void Library::TogglePreview() {
  if (!song_ || song_->preview_length <= 0)
    return;
  MenuOperation("sel_button");
  if (menu_preview_)
    StopPreview();
  else
    StartPreview();
}

void Library::StopPreview(bool restore_theme) {
  preview_pending_ = false;
  if (menu_preview_ && menu_audio_)
    menu_audio_->StopPreview(restore_theme);
  menu_preview_ = false;
}

void Library::SchedulePreview() {
  StopPreview();
  preview_pending_ = auto_preview_ && !opts_.check && !opts_.muted && song_ &&
                     song_->preview_length > 0;
  preview_after_ = Clock::now() + std::chrono::milliseconds(420);
}

void Library::StartPreview() {
  preview_pending_ = false;
  if (!song_ || song_->preview_length <= 0)
    return;
  const auto& path = PlaybackTrack(*song_);
  menu_preview_ =
      menu_audio_ && menu_audio_->RequestPreview(path, song_->preview_start,
                                                 song_->preview_length);
  if (!menu_preview_)
    error = "无法试听  " + catalog::Pv(song_->id);
}

void Library::RequestAssetReload() {
  if (reload_request_ || applying_assets_)
    return;
  AssetReload request;
  request.menu_language = draft_language_;
  request.render_percent = draft_render_percent_;
  request.dlc = draft_dlc_;
  request.dlc_changed = draft_dlc_ != opts_.assets.dlc;
  request.pv = song_ ? song_->id : 0;
  request.page = MenuPage();
  request.level = level_;
  request.category = category_;
  request.sort = sort_;
  request.filter = filter_;
  request.index = index_;
  request.kana_group = kana_group_;
  request.chart_group = chart_group_;
  request.descending = descending_;
  request.search = search_;
  request.alternate_videos = alternate_videos_;
  request.rhythm_videos = rhythm_videos_;
  request.registrations = registrations_;
  request.practice_start = practice_start_;
  if (game_)
    game_->CapturePage(request);
  cancel_reload_ = false;
  error.clear();
  reload_request_ = std::move(request);
}

std::optional<AssetReload> Library::TakeAssetReload() {
  if (!reload_request_)
    return {};
  applying_assets_ = true;
  SuspendMenu();
  return std::exchange(reload_request_, std::nullopt);
}

void Library::RejectAssetReload(std::string message) {
  reload_request_.reset();
  applying_assets_ = cancel_reload_ = false;
  draft_language_.clear();
  error = std::move(message);
  ResumeMenu();
}

void Library::RestoreAssetReload(const AssetReload& request) {
  // 分辨率与资源一起提交，失败或取消时旧菜单和渲染目标均保持原值。
  system_.quality.percent = request.render_percent;
  // 不复用旧表的曲目指针。即使切换语言或禁用 DLC 后曲目移除，也保留偏好中的逐曲数据。
  if (bool(game_) != (request.page != "imgui"))
    SwitchMenu(false);
  dlc_edited_ = request.dlc_changed;
  if (dlc_edited_)
    dlc_enabled_ = request.dlc;
  alternate_videos_ = request.alternate_videos;
  rhythm_videos_ = request.rhythm_videos;
  registrations_ = request.registrations;
  level_ = request.level;
  category_ = request.category;
  sort_ = request.sort;
  filter_ = request.filter;
  kana_group_ = request.kana_group;
  chart_group_ = request.chart_group;
  descending_ = request.descending;
  request.search.copy(search_, sizeof(search_) - 1);
  search_[std::min(request.search.size(), sizeof(search_) - 1)] = 0;
  song_ = rom_.Find(request.pv);
  duration_ = 0;
  Refresh(request.index);
  // 语言改变后旧标题查询或原来的收藏分组可能不再有结果。只有此时清除筛选。
  if (!song_ && !rom_.songs.empty()) {
    ClearFilters(false);
    song_ = rom_.Find(request.pv);
    Refresh(request.index);
  }
  const bool selected = song_ && song_->id == request.pv;
  if (selected) {
    practice_start_ = std::max(0, request.practice_start);
    practice_start_ = std::min(practice_start_, PracticeLimit());
  }
  if (game_)
    game_->RestorePage(request, selected);
}

void Library::SetTheme(int theme) {
  if (selector_theme_ == theme)
    return;
  StopPreview(false);
  selector_theme_ = theme;
  menu_theme_ = -1;
}

// 退出菜单页面时同时取消已提交的解码和尚在防抖期的试听，避免返回页面补播旧请求。
void Library::SuspendMenu() {
  cast_editor_.CancelPortraits();
  StopPreview(false);
  if (menu_audio_) {
    menu_audio_->Stop();
    menu_audio_->Suspend();
  }
  menu_theme_ = -1;
  on_selector_ = false;
}

void Library::UpdateMenuAudio() {
  if (!menu_audio_ || gallery_.Active() || result_ || confirm_exit_)
    return;
  const bool loading_theme =
      menu_audio_->GetThemeStatus() == MenuAudio::ThemeStatus::kLoading;
  menu_audio_->Update();
  if (menu_preview_ &&
      menu_audio_->GetPreviewStatus() == MenuAudio::PreviewStatus::kFailed) {
    StopPreview();
    if (song_)
      error = "无法试听  " + catalog::Pv(song_->id);
  }
  auto page = MenuPage();
  int theme = selector_theme_ >= 0 ? selector_theme_
              : page == "title"    ? 0
              : page == "main"     ? 1
                                   : 2;
  bool selecting = (page == "songs" || page == "imgui") && !show_cast_;
  if (on_selector_ != selecting) {
    on_selector_ = selecting;
    if (selecting) {
      if (!menu_preview_)
        SchedulePreview();
    } else
      StopPreview(theme == menu_theme_);
  }
  if (theme != menu_theme_) {
    menu_theme_ = theme;
    // P 可能早于第一帧按下。异步主题只更新恢复目标，不会覆盖主动申请的副歌。
    if (!opts_.muted && !opts_.check && !menu_audio_->RequestTheme(theme) &&
        error.empty())
      error = "无法载入菜单音乐  " + std::string(kBgmThemes[theme + 1]);
  } else if (loading_theme &&
             menu_audio_->GetThemeStatus() == MenuAudio::ThemeStatus::kFailed &&
             error.empty()) {
    error = "无法载入菜单音乐  " + std::string(kBgmThemes[theme + 1]);
  }
  if (selecting && preview_pending_ && !show_settings_ && !confirm_clear_ &&
      Clock::now() >= preview_after_)
    StartPreview();
}

void Library::MenuOperation(std::string_view name) {
  if (menu_audio_ && !opts_.check && !opts_.muted)
    menu_audio_->Operation(name);
}

// 请求中的曲目和阵容均为快照。完成快照构造后才允许停止菜单音频。
void Library::StageRequest(Request request) {
  request.menu_language = menu_language_;
  request.rhythm_display = rhythm_display_;
  request.song_offset = SongOffset(request.song.id);
  request.rhythm_display.hit_selection = ScopedHits(request.song.id);
  request.no_fail = request.mode == Mode::kRhythm && no_fail_;
  request.auto_branch = auto_branch_ && request.mode != Mode::kMovie;
  if (request.auto_branch)
    request.branch = 1;
  result_ = std::move(request);
  SuspendMenu();
  error.clear();
}

// 6EE176 读当前谱面的场次变体标志，和成功分支、歌者选项相互独立。
bool Library::CanChangeVideo() const {
  const auto* chart = catalog::FindChart(song_, level_);
  // 按星级或成绩排序时可能保留缺谱的难度。鉴赏沿用播放端的默认谱面。
  if (!chart && song_)
    chart = song_->Choose();
  return chart && song_->HasAlternateVideo(*chart);
}

// ROM 菜单和 ImGui 只改本曲选择。进入加载线程前才展开场次，取消不污染曲库。
void Library::ToggleVideo(bool rhythm) {
  if (!CanChangeVideo())
    return;
  auto& selected = rhythm ? rhythm_videos_ : alternate_videos_;
  if (!selected.erase(song_->id))
    selected.insert(song_->id);
  MenuOperation("se_ft_music_selector_set_change_01");
}

// 6F8AF4 通常给结尾保留 30 秒。同曲可保留更靠后的标记，
// 重新挂载导致标记已越过整首曲目时才回落到默认上限。
int Library::PracticeLimit() const {
  if (!(duration_ >= 30.))
    return 0;
  const int last =
      int(std::min(duration_ - 30., double(std::numeric_limits<int>::max())));
  return practice_start_ < duration_ ? std::max(last, practice_start_) : last;
}

// 普通加入歌单的曲目沿用鉴赏选项。通过登记面板确认过的曲目优先取自己的记录。
PlaylistSelection Library::Selection(Mode mode, bool playlist) const {
  if (playlist) {
    if (auto it = registrations_.find(song_->id); it != registrations_.end())
      return it->second;
  }
  const bool alternate =
      (mode == Mode::kMovie && alternate_videos_.contains(song_->id)) ||
      (mode == Mode::kRhythm && rhythm_videos_.contains(song_->id));
  return {level_, branch_, alternate};
}

// 先检查音频、谱面和已保存阵容，资源失败时保留菜单音频和当前选择。
void Library::Launch(Mode mode, bool playlist) {
  if (!song_ || result_)
    return;
  const auto choice = Selection(mode, playlist);
  auto selected = catalog::FindChart(song_, choice.level);
  if (!selected && mode != Mode::kMovie) {
    error = "此曲没有可用谱面";
    return;
  }
  const auto& audio_path = PlaybackTrack(*song_);
  if (!catalog::AvailableFile(audio_path)) {
    auto utf8 = audio_path.u8string();
    error =
        "缺少歌曲音频  " +
        std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    return;
  }
  if (mode != Mode::kMovie &&
      (!selected || !catalog::AvailableFile(selected->path))) {
    error = "缺少当前难度谱面";
    return;
  }
  if (mode == Mode::kMovie && song_->MusicOnly() && !song_->AnimationOnly() &&
      !catalog::AvailableFile(song_->movie_path) &&
      !catalog::AvailableFile(song_->second_movie_path)) {
    error = "缺少视频 MV 资源";
    return;
  }
  std::string cast;
  try {
    cast = PlaybackCast(*song_);
  } catch (const std::exception& e) {
    error = std::string("无法读取演出阵容  ") + e.what();
    return;
  }
  if (choice.alternate && !selected)
    selected = song_->Choose();
  const bool alternate =
      choice.alternate && selected && song_->HasAlternateVideo(*selected);
  Request request{selected ? song_->ForChart(*selected, alternate) : *song_,
                  mode,
                  std::move(cast),
                  choice.level,
                  playlist,
                  toon_,
                  choice.branch};
  if (mode == Mode::kPractice)
    request.start = practice_start_;
  request.song.audio_path = audio_path;
  // 6F2CCD 到 6F2DB9 只在普通节奏游戏确认后清除当前谱面的 NEW。
  // 试听、MV、练习和歌单登记不影响其他难度。资源校验失败时保留标志。
  if (mode == Mode::kRhythm && selected && !playlist)
    started_charts_[song_->id] |= (1 << level_);
  if (!playlist)
    play_mode_ = mode == Mode::kMovie ? 1 : mode == Mode::kPractice ? 2 : 0;
  StageRequest(std::move(request));
}

// 加载取消、失败和正常返回共用此入口。保留失败原因、光标和歌单，下一帧重新选择页面主题。
void Library::ResumeMenu() {
  // 播放期间异常退出也要撤销未完成的试穿，不能把舞台草稿留给选曲页。
  if (show_cast_)
    EndLivePreview();
  result_.reset();
  StopPreview(false);
  on_selector_ = false;
  // 结算可能改变当前谱面的成绩分组。先清除不再匹配的筛选，再按已提交
  // 的最高分刷新可选组和顺序。取消、失败或未破纪录时保留原来所在的组。
  if (sort_ == selector::kByGrade) {
    if (song_ && chart_group_ &&
        selector::Grade(scores_.Get(song_->id, level_)) != chart_group_)
      chart_group_ = 0;
    Refresh(index_);
  }
  if (menu_audio_ && !gallery_.Active()) {
    menu_audio_->Update();
    menu_theme_ = -1;
  }
}

std::optional<Request> Library::Take() {
  auto r = std::move(result_);
  result_.reset();
  return r;
}

void Library::OpenGallery(Gallery::Page page) {
  SuspendMenu();
  editing_ = focus_ = false;
  gallery_.Open(page, stage_volume_, menu_language_);
}

void Library::GallerySelection() {
  auto action = gallery_.Take();
  if (!action) {
    // Esc 和下一次试听可能来自同一批 SDL 事件，不能等到绘制下一帧才恢复菜单设备。
    if (!gallery_.Active())
      ResumeMenu();
    return;
  }
  auto item = rom_.Find(action->pv);
  auto selected = catalog::FindChart(item, action->level);
  if (!selected) {
    error = "未找到对应谱面";
    return;
  }
  if (action->tutorial) {
    // PV700 教程使用练习模式。返回时保留当前歌曲、筛选、难度和歌单。
    StageRequest({item->ForChart(*selected),
                  Mode::kPractice,
                  {},
                  action->level,
                  false,
                  toon_,
                  branch_});
  } else {
    gallery_.Close();
    ResumeMenu();
    ClearFilters();
    song_ = item;
    duration_ = 0;
    level_ = action->level;
    Refresh();
    if (game_)
      game_->Selection(true);
  }
}

// 弹窗优先消费按键，关闭动作延迟到该帧弹窗完成后，防止输入穿透。
void Library::Key(SDL_Keycode key, bool ctrl) {
  if (reload_request_ || applying_assets_) {
    if (key == SDLK_ESCAPE)
      cancel_reload_ = true;
    return;
  }
  // 同一帧里，确认播放之后到达的 Esc 应取消请求，其余按键不能修改已提交的演出或曲库光标。
  if (result_) {
    if (key == SDLK_ESCAPE)
      ResumeMenu();
    return;
  }
  if (confirm_exit_ || confirm_clear_)
    return PromptKey(key);
  if (gallery_.Active()) {
    gallery_.Key(key);
    GallerySelection();
    return;
  }
  if (show_settings_)
    return SettingsKey(key);
  if (show_cast_) {
    if (!dismiss_)
      dismiss_ = cast_editor_.Key(key, ctrl);
    return;
  }
  if (show_about_) {
    if (key == SDLK_ESCAPE)
      dismiss_ = true;
    return;
  }
  if (game_ && game_->ShirtEditorActive()) {
    game_->Key(key);
    return;
  }
  if (game_ && game_->Page() == "options" &&
      (preview_options_ || (key != SDLK_F7 && !(ctrl && key == SDLK_f)))) {
    game_->Key(key);
    return;
  }
  if (key == SDLK_F7) {
    MenuOperation("se_ft_sys_cansel_01");
    SwitchMenu();
    return;
  }
  if (ctrl && key == SDLK_f) {
    if (game_)
      SwitchMenu(false);
    focus_ = true;
    return;
  }
  if (game_ && game_->Page() == "custom") {
    game_->Key(key);
    return;
  }
  // 选曲和开始设置共用页眉 F3、角色卡 F4。演出、主菜单与 ImGui 保留各自的快捷键。
  if (game_ && (game_->Page() == "songs" || game_->Page() == "start")) {
    if (key == SDLK_F2) {
      game_->Key(SDLK_SLASH);
      return;
    }
    if (key == SDLK_F3) {
      toon_ = !toon_;
      MenuOperation("se_ft_music_selector_select_01");
      return;
    }
  }
  if (key == SDLK_F3 || key == SDLK_F4) {
    if (!game_ || game_->Page() == "main" || game_->Page() == "songs" ||
        game_->Page() == "start")
      OpenCast(key == SDLK_F4);
    return;
  }
  if (ctrl && key == SDLK_DELETE &&
      ((game_ && game_->Page() == "playlist") ||
       (!game_ && !editing_ && category_ == catalog::kPlaylist))) {
    AskClearQueue();
    return;
  }
  if (game_) {
    if (key == SDLK_F2)
      toon_ = !toon_;
    else {
      if (key == SDLK_ESCAPE)
        MenuOperation("se_ft_sys_cansel_01");
      else if (game_->Page() != "songs" && game_->Page() != "start" &&
               (key == SDLK_UP || key == SDLK_DOWN || key == SDLK_LEFT ||
                key == SDLK_RIGHT))
        MenuOperation("se_ft_sys_select_01");
      else if (game_->Page() == "songs" && (key == SDLK_q || key == SDLK_e ||
                                            key == SDLK_f || key == SDLK_t))
        MenuOperation("se_ft_music_selector_sortfilter_change_01");
      game_->Key(key);
    }
    return;
  }
  ImguiKey(key);
}

void Library::Draw(Renderer& renderer) {
  if (reload_request_ || applying_assets_) {
    DrawAssetReload();
    return;
  }
  UpdateMenuAudio();
  if (gallery_.Active()) {
    gallery_.Draw(error);
    GallerySelection();
    return;
  }
  if (game_) {
    try {
      if (game_->Draw(renderer))
        SwitchMenu();
      if (!game_ || !game_->DrawsExitPrompt())
        Dialogs(&renderer);
      return;
    } catch (const std::exception& e) {
      if (opts_.check)
        throw;
      SwitchMenu(false);
      error = std::string("原始菜单不可用，已切换到 ImGui    ") + e.what();
    }
  }
  DrawImGui(&renderer);
}
}  // namespace anydiva
