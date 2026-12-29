#include "menu/library_catalog.h"

#include <algorithm>
#include <cstdio>
#include <utility>

#include "menu/kana.h"
#include "menu/library.h"
#include "menu/selector_groups.h"
#include "resources/asset_io.h"

namespace anydiva {
namespace catalog {
std::string Pv(int id) {
  char b[32];
  std::snprintf(b, sizeof(b), "PV%03d", id);
  return b;
}

// 7344 与 10220 均显示 250 首。这是与两批录帧一致的列表推断，不作为 ROM 挂载条件。
// 不能按音频或日文读音去重，共用音源的不同编舞也可能拥有独立的正式谱面。
bool StandardSelection(const Song& song) {
  if (song.tutorial)
    return false;
  // 追加表也可能把正式谱面标成 version=0。只有本体表使用旧版隐藏规则。
  // 没有音轨和谱面的残缺定义仍可在 ImGui 资源页检查。
  if (song.mod_definition)
    return !song.audio_path.empty() &&
           (song.Choose() || song.HasMovie() || song.AnimationOnly());
  bool has_chart = false;
  for (const auto& chart : song.charts) {
    if (!chart.exists)
      continue;
    has_chart = true;
    if (chart.version != 0)
      return true;
  }
  return !has_chart;
}

const Chart* FindChart(const Song* song, int level) {
  if (!song || level < 0 || level >= kLevelCount)
    return nullptr;
  for (const auto& entry : song->charts)
    if (entry.exists && entry.label == kLevels[level])
      return &entry;
  return nullptr;
}

std::string Performers(const Song& song) {
  std::string names;
  for (auto& [slot, name] : song.cast) {
    if (!names.empty())
      names += "  /  ";
    names += name;
  }
  return names;
}

bool AvailableFile(const std::filesystem::path& path) {
  return AssetAvailable(path);
}
}  // namespace catalog

namespace {
// 只折叠 ASCII 大小写，保留 UTF-8 中的曲名和作者原字节。
std::string Upper(std::string s) {
  for (char& c : s)
    if (c >= 'a' && c <= 'z')
      c -= 32;
  return s;
}

// 角色页按演出第一槽分组。先用固定的六个标签顺序，未列明角色与教学内容保留在末组。
int LeadPerformer(const Song& song) {
  constexpr std::string_view kOrder[]{"MIK", "RIN", "LEN", "LUK", "KAI", "MEI"};
  const auto slot = song.cast.find(0);
  if (slot == song.cast.end())
    return std::size(kOrder);
  return int(std::find(std::begin(kOrder), std::end(kOrder), slot->second) -
             std::begin(kOrder));
}

// 偏好编号从 1 开始，按两张原始表顺序连续排列。保留缺失的槽，避免后一首音轨顶替前一首。
std::vector<fs::path> AlternateTracks(const Song& s) {
  std::vector<fs::path> rows;
  rows.reserve(s.vocal_files.size() + s.alternate_files.size());
  for (auto list : {&s.vocal_files, &s.alternate_files})
    for (const auto& [id, path] : *list)
      rows.push_back(path);
  return rows;
}
}  // namespace

void Library::ClearFilters(bool reset_order) {
  category_ = catalog::kAll;
  filter_ = 0;
  kana_group_ = chart_group_ = 0;
  search_[0] = 0;
  if (reset_order) {
    sort_ = 0;
    descending_ = false;
    sort_pending_ = true;
  }
}

// 结果只保存 ROM 借用的曲目指针。重排后尽量定位到选中的原曲，避免重新提交试听。
void Library::Refresh(int fallback) {
  view_.clear();
  // ROM 的起始标签是角色，ImGui 的第一列仍按编号。歌单始终保留手动次序。
  // 录屏 224 s 与 230 s 中，HARD 为 250/250，NORMAL 为 243/243。两项都
  // 先按已安装谱面过滤，再把角色、读音和收藏分组应用到分子。歌单、显式
  // 指定的曲目和无谱面的 MV 仍可进入，切换界面时不会丢失当前选择。
  auto visible = [&](const Song& s) {
    if (!game_ || &s == song_ || category_ == catalog::kPlaylist)
      return true;
    if (!catalog::StandardSelection(s) &&
        !(category_ == catalog::kFavorites && favorites_.contains(s.id)))
      return false;
    return catalog::FindChart(&s, level_) ||
           std::none_of(s.charts.begin(), s.charts.end(),
                        [](const Chart& chart) { return chart.exists; });
  };
  selector_total_ =
      int(std::count_if(rom_.songs.begin(), rom_.songs.end(), visible));
  const bool by_character =
      game_ && sort_ == selector::kById && category_ != catalog::kPlaylist;
  const bool by_reading = game_ && sort_ == selector::kByName;
  chart_groups_.reset();
  const bool chart_sort =
      sort_ == selector::kByStars || sort_ == selector::kByGrade;
  // 一次刷新只解析每个谱面一次。分组从全部已安装曲目生成，不能取当前过滤后的子集。
  std::unordered_map<const Song*, int> groups;
  if (chart_sort) {
    groups.reserve(rom_.songs.size());
    for (const auto& item : rom_.songs) {
      const auto* chart = catalog::FindChart(&item, level_);
      int group = 0;
      // 教程的占位星级不参与原版难度分组和成绩排名，仍保留在「全部」列表。
      if (chart && !item.tutorial && visible(item)) {
        group = sort_ == selector::kByStars
                    ? selector::HalfStars(chart)
                    : selector::Grade(scores_.Get(item.id, level_));
        if (group)
          chart_groups_.set(group);
      }
      groups.emplace(&item, group);
    }
    if (!chart_groups_.test(chart_group_))
      chart_group_ = 0;
  }
  const auto text = Upper(search_);
  auto include = [&](const Song& s) {
    if (!visible(s))
      return;
    if (chart_sort && chart_group_ && groups.at(&s) != chart_group_)
      return;
    if (by_reading && kana_group_ && kana::Group(s.reading) != kana_group_)
      return;
    if (category_ == catalog::kStage && s.MusicOnly())
      return;
    if (category_ == catalog::kFavorites && !favorites_.contains(s.id))
      return;
    if (category_ == catalog::kVideo && (!s.MusicOnly() || !s.HasMovie()))
      return;
    if (category_ == catalog::kAnimation && (!s.MusicOnly() || s.HasMovie()))
      return;
    if (filter_ || !text.empty()) {
      auto names = catalog::Performers(s);
      if (filter_ && names.find(kCastFilters[filter_]) == std::string::npos)
        return;
      if (!text.empty()) {
        auto fields = catalog::Pv(s.id) + " " + s.title + " " + s.english +
                      " " + s.reading + " " + s.artist + " " +
                      s.search_aliases + " " + names;
        if (Upper(std::move(fields)).find(text) == std::string::npos)
          return;
      }
    }
    view_.push_back(&s);
  };
  if (category_ == catalog::kPlaylist) {
    // 未排序的歌单与实际播放保持相同的插入顺序。
    for (int id : queue_)
      if (auto* entry = rom_.Find(id))
        include(*entry);
  } else
    for (auto& s : rom_.songs)
      include(s);
  if (by_character || sort_ || descending_)
    std::stable_sort(
        view_.begin(), view_.end(),
        [this, by_character, by_reading, chart_sort, &groups](auto a, auto b) {
          if (descending_)
            std::swap(a, b);
          if (by_character) {
            const int left = LeadPerformer(*a), right = LeadPerformer(*b);
            if (left != right)
              return left < right;
          }
          if (by_character || by_reading)
            return kana::Less(a->reading.empty() ? a->title : a->reading,
                              b->reading.empty() ? b->title : b->reading);
          if (sort_ == 0)
            return a->id < b->id;
          if (sort_ == 1)
            return a->title < b->title;
          if (sort_ == 2)
            return a->artist < b->artist;
          if (chart_sort) {
            const int x = groups.at(a), y = groups.at(b);
            return x &&
                   (!y ||
                    x < y);  // 无该难度的曲目排在末尾，保留进入 MV 的入口。
          }
          return a->bpm < b->bpm;
        });
  auto it = std::find(view_.begin(), view_.end(), song_);
  first_ = 0;
  Select(it == view_.end() ? fallback : int(it - view_.begin()));
}

void Library::Select(int pos) {
  reveal_ = true;
  index_ = std::clamp(pos, 0, std::max(0, int(view_.size()) - 1));
  const Song* next_song = view_.empty() ? nullptr : view_[index_];
  if (next_song != song_ || !duration_) {
    if (next_song != song_)
      MenuOperation("se_ft_music_selector_select_01");
    song_ = next_song;
    duration_ = 0;
    if (song_) {
      try {
        duration_ = OggDuration(song_->audio_path);
      } catch (const std::exception&) {
        // 时长仅供菜单显示。资源失效时保留选择，正式提交前由 launch 报告失败。
      }
    }
    SchedulePreview();
  }
  // 选中无该难度的歌曲时，星级/成绩视图必须保留排序所依据的难度。
  if (sort_ != selector::kByStars && sort_ != selector::kByGrade &&
      !catalog::FindChart(song_, level_))
    ChangeLevel(-1);
}

void Library::ChangeLevel(int step) {
  for (int i = 1; i <= catalog::kLevelCount; ++i) {
    int n = (level_ + step * i + catalog::kLevelCount) % catalog::kLevelCount;
    if (catalog::FindChart(song_, n)) {
      level_ = n;
      // 选曲页的所有分类都依赖难度。先确认有谱面，再刷新列表与分组，
      // 保证 Select 在回退到有效难度时不会递归刷新同一个缺谱条目。
      if (game_ || sort_ == selector::kByStars || sort_ == selector::kByGrade) {
        chart_group_ = 0;
        Refresh();
      }
      MenuOperation("se_ft_music_selector_difficulty_change_01");
      return;
    }
  }
}

void Library::ToggleQueue() {
  if (!song_)
    return;
  queue_position_ = 0;
  auto it = std::find(queue_.begin(), queue_.end(), song_->id);
  if (it == queue_.end())
    queue_.push_back(song_->id);
  else
    queue_.erase(it);
  MenuOperation("se_ft_music_selector_set_change_01");
  if (category_ == catalog::kPlaylist) {
    if (queue_.empty())
      category_ = catalog::kAll;
    Refresh(index_);
  }
}

void Library::ToggleFavorite() {
  if (!song_)
    return;
  if (!favorites_.erase(song_->id))
    favorites_.insert(song_->id);
  MenuOperation("se_ft_music_selector_set_change_01");
  if (category_ != catalog::kFavorites)
    return;
  // 暂未挂载的 DLC 仍在收藏存档中，但不能使可见列表停在空页。
  const auto* previous = song_;
  Refresh(index_);
  if (view_.empty()) {
    category_ = catalog::kAll;
    song_ = previous;
    Refresh();
  }
}

void Library::BeginPlaylist(size_t first_song) {
  queue_position_ = first_song;
  Next();
}

void Library::Next() {
  // 请求未被取走时连续确认不应跳过一首歌，也不能删除原来的歌单条目。
  if (result_)
    return;
  if (queue_position_ >= queue_.size()) {
    queue_position_ = 0;
    ResumeMenu();
    return;
  }
  int id = queue_[queue_position_++];
  ClearFilters(true);
  song_ = rom_.Find(id);
  duration_ = 0;
  Refresh();
  Launch(Mode::kMovie, true);
}

// 逐曲恢复时不使用当前界面光标。命令行可选择另一曲，旧存档中的单曲字段仍属于原来的 PV。
void Library::RestoreSongs(const Preferences& p) {
  started_charts_ = p.started_charts;
  custom_scope_ = std::clamp(p.custom_scope, 0, 3);
  cast_presets_ = p.cast_presets;
  hit_presets_ = p.hit_presets;
  hits_by_pv_ = p.hits_by_pv;
  offsets_by_pv_ = p.offsets_by_pv;
  custom_vp_ = std::clamp(p.custom_vp, 0, 9999999);
  owned_modules_ = p.owned_modules;
  owned_items_ = p.owned_items;
  for (const auto& item : rom_.songs) {
    if (auto cast = p.cast_by_pv.find(item.id); cast != p.cast_by_pv.end())
      choices_[item.id] = cast->second;
    else if (item.id == p.pv && !p.cast.empty())
      choices_[item.id] = p.cast;
    int track = item.id == p.pv ? p.alternate_track : 0;
    if (auto saved = p.track_by_pv.find(item.id); saved != p.track_by_pv.end())
      track = saved->second;
    if (track <= 0)
      continue;
    auto rows = AlternateTracks(item);
    if (size_t(track) > rows.size() || !catalog::AvailableFile(rows[track - 1]))
      continue;
    tracks_[item.id] = std::move(rows[track - 1]);
    resolved_track_pvs_.insert(item.id);
  }
  for (int id : p.playlist)
    if (rom_.Find(id))
      queue_.push_back(id);
}

// 用已提交的造型更新存档。临时预览和缺资源时的播放回退都不会写入 choices。
void Library::StorePreferences() {
  if (!opts_.prefs)
    return;
  auto& p = *opts_.prefs;
  // 升级旧格式时，即使上次游玩的 DLC 未挂载，也保留该曲的阵容和音轨。
  if (p.pv && !p.cast.empty())
    p.cast_by_pv.try_emplace(p.pv, p.cast);
  if (p.pv && p.alternate_track)
    p.track_by_pv.try_emplace(p.pv, p.alternate_track);
  if (song_)
    p.pv = song_->id;
  p.level = std::clamp(level_, 0, catalog::kLevelCount - 1);
  p.branch = std::clamp(branch_, 1, 2);
  p.auto_branch = auto_branch_;
  if (song_)
    p.cast =
        choices_.contains(song_->id) ? choices_.at(song_->id) : std::string{};
  for (auto& [id, value] : choices_)
    p.cast_by_pv[id] = value;
  p.menu = preferred_menu_;
  p.auto_preview = auto_preview_;
  p.system = system_;
  p.selector_theme = selector_theme_;
  p.menu_language = menu_language_;
  if (dlc_edited_)
    p.dlc_enabled = dlc_enabled_;
  p.play_mode = play_mode_;
  p.rhythm_display = rhythm_display_;
  p.offsets_by_pv = offsets_by_pv_;
  p.custom_scope = custom_scope_;
  p.cast_presets = cast_presets_;
  p.hit_presets = hit_presets_;
  p.hits_by_pv = hits_by_pv_;
  p.custom_vp = custom_vp_;
  p.owned_modules = owned_modules_;
  p.owned_items = owned_items_;
  p.no_fail = no_fail_;
  p.favorites.assign(favorites_.begin(), favorites_.end());
  p.started_charts = started_charts_;
  p.view = cover_grid_ ? "grid" : "list";
  p.style = toon_ ? "mm" : "ft";
  p.offset = ClampTimingMs(offset);
  p.music_volume = std::clamp(bgm_volume_, 0.f, 1.f);
  p.sfx_volume = std::clamp(se_volume_, 0.f, 1.f);
  p.voice_volume = std::clamp(button_volume_, 0.f, 1.f);
  p.stage_volume = std::clamp(stage_volume_, 0.f, 1.f);
  StorePlaylist(p);
  StoreTracks(p);
}

void Library::StorePlaylist(Preferences& p) const {
  std::vector<int> merged;
  merged.reserve(std::max(p.playlist.size(), queue_.size()));
  auto next = queue_.begin();
  for (int id : p.playlist) {
    if (!rom_.Find(id))
      merged.push_back(id);
    else if (next != queue_.end() && id == *next) {
      merged.push_back(id);
      ++next;
    }
  }
  merged.insert(merged.end(), next, queue_.end());
  p.playlist = std::move(merged);
}

void Library::StoreTracks(Preferences& p) {
  p.alternate_track = 0;
  // 仅清除已显式重置的音轨。未挂载的曲目及缺失文件沿用原有槽位。
  for (int id : resolved_track_pvs_)
    if (!tracks_.contains(id))
      p.track_by_pv.erase(id);
  for (auto& [id, path] : tracks_) {
    auto* item = rom_.Find(id);
    if (!item)
      continue;
    auto rows = AlternateTracks(*item);
    auto pos = std::find(rows.begin(), rows.end(), path);
    if (pos != rows.end()) {
      p.track_by_pv[id] = 1 + int(pos - rows.begin());
      resolved_track_pvs_.insert(id);
    }
  }
  if (auto it = p.track_by_pv.find(p.pv); it != p.track_by_pv.end())
    p.alternate_track = it->second;
}

// 试听和正式演出共用资源回退。临时缺失时仅改用原唱，不覆盖用户保存的选择。
const fs::path& Library::PlaybackTrack(const Song& item) const {
  auto chosen = tracks_.find(item.id);
  if (chosen != tracks_.end() && catalog::AvailableFile(chosen->second))
    return chosen->second;
  return item.audio_path;
}

// 仅修复从偏好恢复的阵容。命令行明确指定的造型仍交由加载器完整校验。
std::string Library::PlaybackCast(const Song& item) {
  auto cast = ScopedCast(item);
  if (cast.empty())
    return {};
  if (!opts_.cast.empty() && opts_.cast == cast &&
      (!opts_.pv || opts_.pv == item.id))
    return cast;
  if (item.MusicOnly())
    return {};
  if (outfits_.empty())
    outfits_ = LoadWardrobe(rom_);
  return CastEditor::AvailableSelection(item, outfits_, cast);
}

int Library::SongOffset(int pv) const {
  const auto it = offsets_by_pv_.find(pv);
  return it == offsets_by_pv_.end() ? 0 : it->second;
}

void Library::ApplyRhythm(int pv, int song_offset, bool assist) {
  rhythm_display_.assist = assist;
  if (pv < 0 || pv > 999999)
    return;
  if (song_offset)
    offsets_by_pv_[pv] = ClampTimingMs(song_offset);
  else
    offsets_by_pv_.erase(pv);
}

void Library::ApplyPlayback(bool style_toon, int selected_branch,
                            int input_offset) {
  toon_ = style_toon;
  // 自动判定只影响本场演出，不能以结算时的分支覆盖用户为 MV 选择的固定路径。
  if (!auto_branch_)
    branch_ = std::clamp(selected_branch, 1, 2);
  auto& target = ArcadeController() ? rhythm_display_.arcade_offset : offset;
  target = ClampTimingMs(input_offset);
}
}  // namespace anydiva
