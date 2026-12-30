#include "resources/rom.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

#if ANYDIVA_HAS_ZLIB
#include <zlib.h>
#endif

#include "platform/number.h"
#include "platform/resource_path.h"
#include "resources/asset_io.h"
#include "resources/edit_effect.h"
#include "resources/song_availability.h"

namespace anydiva {
namespace {
namespace fs = std::filesystem;
using std::runtime_error;
using std::string;
using std::string_view;

string Utf8(const fs::path& path) {
  auto u = path.generic_u8string();
  return string(reinterpret_cast<const char*>(u.data()), u.size());
}

string Upper(string_view value) {
  string result(value);
  for (auto& c : result)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  return result;
}

string Lower(string_view value) {
  string result(value);
  for (auto& c : result)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return result;
}

string_view Trim(string_view text) {
  constexpr auto spaces = " \t\r\n";
  const auto first = text.find_first_not_of(spaces);
  if (first == text.npos)
    return {};
  return text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

// 只取当前键的一段，保留场次标签中尚未解析的完整后缀。
string_view Take(string_view& value, char separator = '.') {
  const auto pos = value.find(separator);
  auto head = value.substr(0, pos);
  value.remove_prefix(pos == value.npos ? value.size() : pos + 1);
  return head;
}

template <class T = int>
std::optional<T> Number(string_view value) {
  value = Trim(value);
  if (value.empty())
    return {};
  T result;
  const auto end = value.data() + value.size();
  const auto parsed = platform::FromChars(value.data(), end, result);
  if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result))
    return {};
  return result;
}

template <class Map, class Key>
const auto* Lookup(const Map& data, const Key& key) {
  auto it = data.find(key);
  return it == data.end() ? nullptr : &it->second;
}

bool SafeStem(string_view value) {
  return !value.empty() && value.size() <= 255 &&
         value.find_first_not_of(
             "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
             value.npos;
}

// 舞台参数表只允许同目录下的碰撞文本，场次索引和 osage_init 使用相同规则。
bool CollisionName(string_view file) {
  const auto key = Lower(file);
  return key.size() > 9 && key.starts_with("coli_") && key.ends_with(".txt") &&
         SafeStem(string_view(key).substr(5, key.size() - 9));
}

bool ValidLeaf(string_view leaf) {
  if (leaf.empty() || leaf.size() > 255 || leaf.back() == '.' ||
      leaf.back() == ' ' || leaf.find_first_of("<>:\"/\\|?*") != leaf.npos ||
      std::any_of(leaf.begin(), leaf.end(),
                  [](unsigned char c) { return c < 32; }))
    return false;
  const string stem = Upper(Trim(leaf.substr(0, leaf.find('.'))));
  return stem != "CON" && stem != "PRN" && stem != "AUX" && stem != "NUL" &&
         !((stem.starts_with("COM") || stem.starts_with("LPT")) &&
           stem.size() == 4 && stem[3] >= '0' && stem[3] <= '9');
}

void RejectLink(const fs::path& path) {
  const auto state = platform::InspectResourcePath(path);
  if (state == platform::ResourcePathState::kInaccessible)
    throw runtime_error("Cannot access ROM path: " + Utf8(path));
  if (state == platform::ResourcePathState::kRedirected)
    throw runtime_error("Redirected ROM path: " + Utf8(path));
}

template <class Fn>
void Lines(const fs::path& path, Fn entry) {
  if (AssetSize(path) > 64 * 1024 * 1024)
    throw runtime_error("ROM table too large: " + Utf8(path));
  AssetInput input(path, std::ios::binary);
  if (!input)
    throw runtime_error("Cannot open ROM table: " + Utf8(path));
  string line;
  bool first = true;
  while (std::getline(input, line)) {
    if (first && line.starts_with("\xef\xbb\xbf"))
      line.erase(0, 3);
    first = false;
    if (line.empty() || line.front() == '#')
      continue;
    if (line.back() == '\r')
      line.pop_back();
    const auto eq = line.find('=');
    if (eq == 0 || eq == line.npos)
      continue;
    entry(Trim(string_view(line).substr(0, eq)), line.substr(eq + 1));
  }
  if (input.bad())
    throw runtime_error("Failed reading ROM table: " + Utf8(path));
}

constexpr const char* kPrefixes[] = {
    "",       "mdata_", "end_",   "patch_", "patch2_",    "dlc1_", "dlc2A_",
    "dlc2B_", "dlc3A_", "dlc3B_", "dlc4_",  "privilege_", "dlc7_", "dlc8_",
    "dlc9_",  "dlc10_", "dlc11_", "dlc12_", "dlc13_",     "dlc14_"};
}  // namespace

// 普通表先在各前缀上查找一次。mod_ 是追加队列，同名文件也必须逐根读取。
std::vector<fs::path> TablePaths(const Rom& rom, std::string_view relative) {
  const auto start = relative.rfind('/') + 1;
  std::vector<fs::path> paths;
  for (auto prefix : kPrefixes) {
    auto path = rom.Local(string(relative.substr(0, start)) + prefix +
                          string(relative.substr(start)));
    if (AssetIsFile(path))
      paths.push_back(std::move(path));
  }
  auto extra = AssetTables(rom.Local(relative));
  paths.insert(paths.end(), extra.begin(), extra.end());
  return paths;
}

namespace {
string FormatLevel(string value) {
  if (!value.starts_with("PV_LV_"))
    return value;
  string level = value.substr(6);
  std::replace(level.begin(), level.end(), '_', '.');
  if (auto parsed = Number<double>(level);
      parsed && *parsed >= 0 && *parsed < 1000) {
    char text[16];
    auto end = std::to_chars(text, text + sizeof(text), *parsed,
                             std::chars_format::fixed, 2)
                   .ptr;
    while (end > text && end[-1] == '0')
      --end;
    if (end > text && end[-1] == '.')
      --end;
    return string(text, end);
  }
  return value;
}

auto DifficultyRank(string_view label) {
  static constexpr string_view kLabels[]{"EASY",    "NORMAL",     "HARD",
                                         "EXTREME", "EX EXTREME", "ENCORE"};
  return std::find(std::begin(kLabels), std::end(kLabels), label) -
         std::begin(kLabels);
}

// 两种表均以十进制编码。edit_effect_low_field 的值引用效果槽，键仅标记列表顺序。
// 保留超出已知文件范围的数值，交由 DSC 绑定时报告缺项，不拼接未经验证的文件名。
template <class Owner>
void ParseEditEffect(Owner& owner, string_view tag, string_view key,
                     string_view value) {
  auto index = Number(key), id = Number(value);
  if (!index || *index < 0 || !id)
    return;
  if (tag == "edit_effect")
    owner.edit_effects[*index] = *id;
  else if (*id >= 0)
    owner.edit_effect_low.insert(*id);
}

// 将难度分组和同难度变体分别保留。场表长度可能排在数据行之后，读完再选表。
void ParseChart(const Rom& rom, Song& song, string_view key,
                const string& value) {
  // 曲目公共标志没有难度与变体号。先处理它，避免把 attribute 当成难度。
  if (key == "attribute.slide") {
    song.slide = Number(Trim(value)).value_or(0) != 0;
    return;
  }
  auto difficulty = Take(key);
  auto variant = Number(Take(key));
  auto tag = Take(key);
  const bool edit = tag == "edit_effect" || tag == "edit_effect_low_field";
  const bool slide = tag == "attribute" && key == "slide";
  if (difficulty.empty() || !variant || *variant < 0 ||
      (!edit && !slide && tag != "version" && tag != "edition" &&
       tag != "level" && tag != "script_file_name" && tag != "motion" &&
       tag != "field" && tag != "hand_item"))
    return;
  auto& charts = song.charts;
  auto it = std::find_if(charts.begin(), charts.end(), [&](const Chart& c) {
    return c.difficulty == difficulty && c.slot == *variant;
  });
  if (it == charts.end()) {
    auto& chart = charts.emplace_back();
    chart.difficulty = difficulty;
    chart.slot = *variant;
    it = charts.end() - 1;
  }
  if (edit)
    ParseEditEffect(*it, tag, key, value);
  else if (slide)
    it->slide = Number(Trim(value)).value_or(0) != 0;
  else if (tag == "version")
    it->version = Number(Trim(value)).value_or(-1);
  else if (tag == "edition")
    it->edition = Number(Trim(value)).value_or(-1);
  else if (tag == "level")
    it->level = FormatLevel(value);
  else if (tag == "field" && key == "length") {
    if (auto last = Number(value); last && *last >= 0)
      it->field_length = *last;
  } else if (tag == "script_file_name") {
    it->path = rom.Local(value);
    it->exists =
        Lower(Utf8(it->path.extension())) == ".dsc" && AssetIsFile(it->path);
  } else if (auto slot = Number(Take(key)); slot && *slot >= 0) {
    if (tag == "motion" && key.empty()) {
      it->motion_overrides[*slot] = value;
      song.motions.insert(value);
    } else if (tag == "hand_item" && key.empty() && *slot < 20) {
      it->hand_items[*slot] = value;
    } else if (tag == "field" && !key.empty() && !Trim(value).empty()) {
      it->field_overrides[*slot][string(key)] = Trim(value);
      if (key == "stage" || key == "ex_stage")
        song.stages.emplace(Trim(value));
    }
  }
}

// 读取完同一难度组才可确定标签。下标决定选择顺序，版号决定 EX 显示。
// 旧的无版号散装补表按位置显示，重复版号另加槽号，避免 UI 和存档键冲突。
void FinalizeCharts(std::vector<Chart>& charts) {
  std::erase_if(charts, [](const Chart& chart) { return chart.path.empty(); });
  std::stable_sort(
      charts.begin(), charts.end(),
      [](const Chart& a, const Chart& b) { return a.slot < b.slot; });
  std::set<string> labels;
  for (auto& chart : charts) {
    chart.label = Upper(chart.difficulty);
    int edition = chart.edition < 0 ? chart.slot : chart.edition;
    if (chart.label == "EXTREME" && edition == 1)
      chart.label = "EX EXTREME";
    else if (edition > 0)
      chart.label += " " + std::to_string(edition);
    if (!labels.insert(chart.label).second)
      chart.label += " #" + std::to_string(chart.slot);
  }
  std::stable_sort(charts.begin(), charts.end(),
                   [](const Chart& a, const Chart& b) {
                     return DifficultyRank(a.label) < DifficultyRank(b.label);
                   });
}

// 只处理曲目级标量。无效 BPM 和亮度保留原值，缺失的试听时长取零。
bool ParseSongInfo(Song& s, string_view field, const string& value) {
  if (field == "edit")
    s.edit = Number(Trim(value)).value_or(0);
  else if (field == "tutorial")
    s.tutorial = Number(Trim(value)).value_or(0) != 0;
  else if (field == "is_old_pv")
    s.old_pv = true;  // 4B3762 仅测试查表是否命中，不转换字段内容。
  else if (field == "eyes_base_adjust_type") {
    // 4B3837 查表失败与未设置时均采用 DIRECTION。允许 DLC 覆盖本体的值。
    auto mode = Trim(value);
    if (mode == "CLEARANCE")
      s.eye_adjustment = EyeAdjustment::kClearance;
    else if (mode == "OFF")
      s.eye_adjustment = EyeAdjustment::kOff;
    else
      s.eye_adjustment = EyeAdjustment::kDirection;
  } else if (field == "bpm") {
    if (auto bpm = Number<double>(value); bpm && *bpm >= 0 && *bpm < 10000)
      s.bpm = static_cast<int>(std::nearbyint(*bpm));
  } else if (field == "npr.chara_lightness") {
    if (auto light = Number<float>(value); light && *light >= 0 && *light <= 4)
      s.npr_lightness = *light;
  } else if (field == "sabi.start_time")
    s.preview_start = Number<double>(value).value_or(0);
  else if (field == "sabi.play_time")
    s.preview_length = Number<double>(value).value_or(0);
  else
    return false;
  return true;
}

// 跟随 pv_db 的相对路径。只有声明的 MP4 不存在时才尝试同名 USM。
fs::path MovieFile(const Rom& rom, const string& value) {
  auto movie = rom.Local(value);
  if (!AssetIsFile(movie) && Lower(Utf8(movie.extension())) == ".mp4")
    movie = rom.Local(value.substr(0, value.size() - 4) + ".usm");
  return AssetIsFile(movie) ? movie : fs::path{};
}

// 4B65BD–4B66F9 先按 .movie_list.length 查询 .%d.name。只有结果为空时查单文件。
// 先合并补表再裁剪，保留物理槽号，绝不把缺失的槽一折叠到槽零。
struct MovieList {
  int count{};
  std::array<string, 2> names;

  // 区分原表没有视频和已声明视频但当前挂载不可见。
  bool Declared() const {
    return count >= 1 &&
           (!names[0].empty() || (count >= 2 && !names[1].empty()));
  }

  void Resolve(const Rom& rom, Song& song) const {
    if (!Declared())
      return;
    song.direct.erase("movie_file_name");
    song.movie_path = names[0].empty() ? fs::path{} : MovieFile(rom, names[0]);
    if (count >= 2 && !names[1].empty())
      song.second_movie_path = MovieFile(rom, names[1]);
  }
};

// frame_texture_a…e 绑定拍照槽 0…4，无后缀的 frame_texture 绑定监视器槽 5。
bool ParseMedia(const Rom& rom, Song& s, string_view field,
                const string& value) {
  if (field == "song_file_name") {
    auto audio = rom.Local(value);
    s.audio_path = AssetIsFile(audio) ? audio : fs::path{};
  } else if (field == "movie_file_name") {
    s.movie_path = MovieFile(rom, value);
  } else if (field == "movie_surface")
    s.movie_surface = value;
  else if (field == "frame_texture")
    s.frame_textures[5] = Trim(value);
  else if (field.starts_with("frame_texture_") && field.size() == 15 &&
           field.back() >= 'a' && field.back() <= 'e')
    s.frame_textures[field.back() - 'a'] = Trim(value);
  else if (field == "effect_se_file_name")
    s.effect_sound = rom.Local(value);
  else
    return false;
  return true;
}

// 0x4B712D 读取动作、局部帧号及舞台。逐字段合并补表，保留缺项供上层判断。
// 不按帧号去重或补齐稀疏行，未知字段也不能凭空创建准备记录。
void ParseOsageInit(Song& song, string_view key, const string& value) {
  const auto index = Number(Take(key));
  if (!index || *index < 0)
    return;
  if (key == "motion")
    song.osage_init[*index].motion = Trim(value);
  else if (key == "stage")
    song.osage_init[*index].stage = Trim(value);
  else if (key == "frame") {
    const auto frame = Number(value);
    song.osage_init[*index].frame = frame && *frame >= 0 ? *frame : -1;
  }
}

// 每行只交给一个字段处理器。直接引用的原始路径另存，供缺失审计使用。
void ParseSong(const Rom& rom, Song& s, string_view field,
               const string& value) {
  if (Upper(string_view(value).substr(0, 4)) == "ROM/") {
    // 附属资源与主文件使用同一套路径检查。
    rom.Local(value);
    s.direct[string(field)] = value;
  }

  auto rest = field;
  auto group = Take(rest);
  if (ParseSongInfo(s, field, value) || ParseMedia(rom, s, field, value))
    return;
  if (group == "edit_effect" || group == "edit_effect_low_field") {
    ParseEditEffect(s, group, rest, value);
  } else if (group == "osage_init") {
    ParseOsageInit(s, rest, value);
  } else if (group == "effect_se_name_list") {
    if (auto slot = Number(rest); slot && *slot >= 0)
      s.effect_sound_names[*slot] = Trim(value);
  } else if (group == "field" && rest == "length") {
    if (auto last = Number(value); last && *last >= 0)
      s.field_length = *last;
  } else if (group == "field") {
    if (auto no = Number(Take(rest));
        no && *no >= 0 && !rest.empty() && !Trim(value).empty()) {
      s.field_data[*no][string(rest)] = Trim(value);
      if (rest == "stage" || rest == "ex_stage")
        s.stages.emplace(Trim(value));
    }
  } else if (group == "ex_song" || group == "another_song") {
    if (auto no = Number(Take(rest)); no && *no >= 0) {
      if (rest == "file")
        s.vocal_files[*no] = rom.Local(value);
      else if (rest == "chara")
        s.vocal_characters[*no] = value;
      else if (rest == "song_file_name")
        s.alternate_files[*no] = rom.Local(value);
      else if (rest.starts_with("ex_auth.")) {
        s.chreff[string(field)] = value;
        if (rest.ends_with(".name"))
          s.effects.insert(value);
      }
    }
  } else if (group == "disp2d")
    s.display[string(rest)] = Trim(value);
  // 曲名动画直接挂在 PV 上，与各个 field 的 AET 起止时间无关。
  else if (group == "title_image" && (rest == "aet_name" || rest == "time"))
    s.display[string(field)] = Trim(value);
  else if (group == "chreff")
    s.chreff[string(field)] = value;
  else if (group == "chrcam") {
    s.camera_overrides[string(field)] = value;
    if (rest.ends_with(".name"))
      s.effects.insert(value);
  } else if (group == "hand_item") {
    if (auto slot = Number(rest); slot && *slot >= 0 && *slot < 20)
      s.hand_items[*slot] = value;
  } else if (group == "pv_item") {
    if (auto slot = Number(rest); slot && *slot > 0)
      s.pv_items[*slot] = value;
  } else if (group == "performer" || group == "stage_param") {
    const int slot = Number(Take(rest)).value_or(-1);
    if (slot < 0)
      return;
    if (group == "performer") {
      if (rest == "chara")
        s.cast[slot] = value;
      else if (rest == "size")
        s.performer_sizes[slot] = value;
      else if (rest == "type")
        s.performer_types[slot] = value;
      else if (rest == "pseudo_same_id")
        s.pseudo_same_ids[slot] = Number(value).value_or(-1);
      else if (rest == "pv_costume") {
        if (auto costume = Number(value); costume && *costume > 0)
          s.costumes[slot] = *costume - 1;
      }
    } else if (rest == "stage")
      s.parameter_stages[slot] = value;
    else if (rest == "wind_file")
      s.wind_files[slot] = value;
    else if (rest == "collision_file")
      s.collision_files[slot] = value;
    else if (rest == "mhd_id") {
      if (auto id = Number(value); id && *id >= 0 && *id < 255)
        s.collision_ids[slot] = *id;
    }
  } else if (group == "difficulty")
    ParseChart(rom, s, rest, value);
  else if (group.starts_with("motion")) {
    if (auto slot = Number(rest)) {
      int actor = group.size() == 8 && group[7] == 'P' && group[6] >= '2' &&
                          group[6] <= '6'
                      ? group[6] - '1'
                      : 0;
      s.parts[actor][*slot] = value;
      s.motions.insert(value);
    }
  } else if (field.find(".auth_3d_list.") != field.npos &&
             !field.ends_with(".length"))
    s.effects.insert(value);
}

// 按演出类型和角色别名补全默认阵容，保留重复角色的独立位置。
void ResolveCast(Song& s) {
  for (const auto& [slot, type] : s.performer_types) {
    if (s.cast.contains(slot))
      continue;
    int source = slot;
    // 限制角色别名链长度，阻止损坏表中的循环引用。
    for (size_t hops = 0; hops < s.performer_types.size(); ++hops) {
      auto kind = Lookup(s.performer_types, source);
      if (!kind || !kind->starts_with("PSEUDO_"))
        break;
      auto target = Lookup(s.pseudo_same_ids, source);
      source = target ? *target : 0;
      if (auto name = Lookup(s.cast, source)) {
        s.cast[slot] = *name;
        break;
      }
    }
  }
}

// 纯视频也可能声明角色动作和占位舞台。挂载筛选时要用原始视频声明判断，
// 否则缺失视频反而会让同一条定义被误识别成三维演出。
bool StandalonePresentation(const Song& song, bool video) {
  return song.parts.empty() ||
         (video &&
          std::all_of(song.fields.begin(), song.fields.end(),
                      [](const auto& kv) { return kv.second == "STGTST"; }));
}
}  // namespace

const Chart* Song::Choose() const {
  const Chart* result = nullptr;
  for (const Chart& c : charts) {
    if (!c.exists)
      continue;
    if (c.label == "EXTREME")
      return &c;
    if (!result || c.label == "NORMAL")
      result = &c;
  }
  return result;
}

const Chart* Song::Choose(string_view difficulty, int edition) const {
  const string group = Lower(difficulty);
  const Chart* match = nullptr;
  for (const auto& chart : charts)
    if (chart.difficulty == group && chart.edition == edition &&
        (!match || chart.slot < match->slot))
      match = &chart;
  return match && match->exists ? match : nullptr;
}

bool Song::MusicOnly() const {
  return StandalonePresentation(*this, HasMovie());
}

// 播放模式与前后景属性相互独立。未定义的显示模式一律隐藏。
VideoLayer Song::GetVideoLayer(int display) const {
  if (!HasMovie() || !display)
    return VideoLayer::kHidden;
  // MOVIE_DISP(2) 只更新舞台纹理，不提交全屏精灵。
  if (display == 2)
    return VideoLayer::kTextureOnly;
  if (display != 1)
    return VideoLayer::kHidden;
  if (MusicOnly())
    return VideoLayer::kFull;
  // 原始表缺省值为 BACK。只有显式 FRONT 才将精灵叠在场景之上。
  return movie_surface == "FRONT" ? VideoLayer::kFront : VideoLayer::kBack;
}

bool Song::SpriteBackdrop(int field) const {
  const auto it = field_data.find(field);
  if (field <= 0 || it == field_data.end() || fields.contains(field))
    return false;
  const auto& row = it->second;
  const auto stage = row.find("stage");
  const auto back = row.find("spr_set_back");
  return (stage == row.end() || stage->second.empty()) && back != row.end() &&
         !back->second.empty();
}

bool Song::AnimationOnly() const {
  if (!MusicOnly() || HasMovie())
    return false;
  for (const auto& [_, row] : field_data)
    if (row.contains("aet_front") || row.contains("aet_front_low") ||
        row.contains("aet_back") || row.contains("spr_set_back"))
      return true;
  return false;
}

string Song::Motion(int performer, int slot, const Chart* chart) const {
  if (!chart)
    chart = Choose();
  if (performer == 0 && chart)
    if (auto name = Lookup(chart->motion_overrides, slot))
      return *name;
  if (auto part = Lookup(parts, performer))
    if (auto name = Lookup(*part, slot))
      return *name;
  return {};
}

string Song::CollisionFile(int field, int motion_id) const {
  if (auto path = Lookup(motion_collisions_, motion_id))
    return *path;
  if (auto path = Lookup(field_collisions_, field))
    return *path;
  return {};
}

string Song::StageCollisionFile(string_view stage) const {
  const auto wanted = Upper(stage);
  for (const auto& [id, name] : fields)
    if (Upper(name) == wanted)
      return CollisionFile(id, -1);
  // 没有 DSC 场次时仍可由 pv_db 的独立参数表指定资源名。
  string file;
  for (const auto& [id, name] : parameter_stages) {
    if (Upper(name) != wanted)
      continue;
    if (const auto* path = Lookup(collision_files, id);
        path && CollisionName(*path))
      file = *path;
  }
  if (file.empty() && SafeStem(stage))
    file = "coli_" + Lower(stage) + ".txt";
  return file;
}

// 4B865A–4B87BC 按难度和变体查长度。命中即选专用整表，空槽也不能继承通用表。
void Song::ResolveFields(const Chart* chart) {
  fields.clear();
  stage_lighting.clear();
  stage_light_frames.clear();
  field_auth.clear();
  field_auth_frames.clear();
  field_collisions_.clear();
  motion_collisions_.clear();
  if (chart && chart->field_length >= 0) {
    field_length = chart->field_length;
    field_data = chart->field_overrides;
  }
  // field.length 是末号，索引从 0 起。只保留已有键，不按声明长度填充稀疏表。
  if (field_length >= 0)
    field_data.erase(field_data.upper_bound(field_length), field_data.end());
  for (const auto& [id, row] : field_data) {
    for (const auto& [tag, val] : row) {
      if (tag == "stage")
        fields[id] = val;
      else if (tag == "light")
        stage_lighting[id] = val;
      else if (tag == "light_frame") {
        if (auto frame = Number(val))
          stage_light_frames[id] = *frame;
      } else if (tag == "auth_3d" || tag.starts_with("auth_3d_list.")) {
        auto slot = tag == "auth_3d" ? std::optional<int>(0)
                                     : Number(string_view(tag).substr(13));
        if (slot) {
          field_auth[id][*slot] = val;
          effects.insert(val);
        }
      } else if (tag.starts_with("auth_3d_frame_list.")) {
        auto slot = Number(string_view(tag).substr(19)), frame = Number(val);
        if (slot && frame)
          field_auth_frames[id][*slot] = *frame;
      }
    }
  }
  TableRow by_stage;
  for (const auto& [id, file] : collision_files) {
    if (!CollisionName(file))
      continue;
    if (auto stage = Lookup(parameter_stages, id))
      by_stage[Upper(*stage)] = file;
    if (auto motion_id = Lookup(collision_ids, id))
      motion_collisions_[*motion_id] = file;
  }
  for (const auto& [id, stage] : fields) {
    if (auto path = Lookup(by_stage, Upper(stage)))
      field_collisions_[id] = *path;
    else if (SafeStem(stage))
      field_collisions_[id] = "coli_" + Lower(stage) + ".txt";
  }
}

namespace {

// 4B8D77 与 4B93D3 分别由替代舞台和替代动画置位。长度声明本身不生成动画。
bool AlternateAnimation(string_view key) {
  constexpr string_view prefix = "ex_auth_3d_list.";
  return key == "ex_auth_3d" ||
         (key.starts_with(prefix) &&
          Number(key.substr(prefix.size())).value_or(-1) >= 0);
}

// 保留没有替代项的场次及其余场次字段。替代动画是一套独立的槽位，
// 不能把普通版多出的槽叠上去。帧起点仍沿用该场次的 auth_3d_frame_list。
void SelectAlternateFields(FieldTable& fields) {
  for (auto& [_, row] : fields) {
    if (auto stage = Lookup(row, "ex_stage"); stage && !stage->empty())
      row["stage"] = *stage;
    TableRow animations;
    for (const auto& [key, value] : row)
      if (!value.empty() && AlternateAnimation(key))
        animations.emplace(key.substr(3), value);
    if (!animations.empty()) {
      std::erase_if(row, [](const auto& entry) {
        return entry.first == "auth_3d" ||
               entry.first.starts_with("auth_3d_list.");
      });
      row.merge(animations);
    }
  }
}

}  // namespace

bool Song::HasAlternateVideo(const Chart& chart) const {
  const bool override_table = chart.field_length >= 0;
  const auto* selected = Choose();
  const bool use_base = selected && selected->field_length >= 0;
  const auto& rows = override_table ? chart.field_overrides
                     : use_base     ? base_fields_
                                    : field_data;
  const int last = override_table ? chart.field_length
                   : use_base     ? base_field_length_
                                  : field_length;
  for (const auto& [id, row] : rows) {
    if (last >= 0 && id > last)
      break;
    for (const auto& [key, value] : row)
      if (!value.empty() && (key == "ex_stage" || AlternateAnimation(key)))
        return true;
  }
  return false;
}

Song Song::ForChart(const Chart& chart, bool alternate_video) const {
  auto match =
      std::find_if(charts.begin(), charts.end(), [&](const Chart& candidate) {
        return candidate.exists && candidate.path == chart.path &&
               candidate.label == chart.label &&
               candidate.difficulty == chart.difficulty &&
               candidate.slot == chart.slot;
      });
  if (match == charts.end())
    throw std::invalid_argument("Chart unavailable for this song");
  Song result = *this;
  result.charts = {*match};
  result.hand_items = match->hand_items;
  result.edit_effects = match->edit_effects;
  result.edit_effect_low = match->edit_effect_low;
  if (const auto* selected = Choose();
      selected != &*match &&
      (match->field_length >= 0 || (selected && selected->field_length >= 0))) {
    result.field_length = base_field_length_;
    result.field_data = base_fields_;
    result.ResolveFields(&*match);
  }
  if (alternate_video) {
    if (!HasAlternateVideo(*match))
      throw std::invalid_argument("当前谱面没有可更换的 PV");
    SelectAlternateFields(result.field_data);
    result.ResolveFields(nullptr);
    result.stages.clear();
    for (const auto& [_, name] : result.fields)
      result.stages.insert(name);
  }
  return result;
}

// 路径允许 ROM/ 前缀或直接相对路径，逐层检查路径分量和重定向。
fs::path Rom::Local(string_view relative) const {
  string name(relative);
  std::replace(name.begin(), name.end(), '\\', '/');
  string_view rest(name);
  if (Upper(rest.substr(0, 4)) == "ROM/")
    rest.remove_prefix(4);
  if (rest.empty() || rest.ends_with('/'))
    throw runtime_error("Invalid ROM path: " + name);
  fs::path path = root;
  while (!rest.empty()) {
    auto part = Take(rest, '/');
    if (!ValidLeaf(part))
      throw runtime_error("Invalid ROM path: " + name);
    path /= std::u8string(part.begin(), part.end());
    if (!mount)
      RejectLink(path);
  }
  return path;
}

namespace {

// 4BBEC3、4BC2DE、4BC412 按前缀成对排队，最后还要重读普通场次表。
// mod_ 由挂载层提供物理路径；重新通过普通查找会丢掉同名的低优先级表。
std::vector<fs::path> PvInputs(const Rom& rom,
                               const std::vector<fs::path>& mods) {
  std::vector<fs::path> paths;
  auto append = [&](string name) {
    auto file = rom.Local(name);
    if (AssetIsFile(file))
      paths.push_back(std::move(file));
  };
  for (string prefix : kPrefixes) {
    append(prefix + "pv_db.txt");
    append(prefix + "pv_field.txt");
  }
  paths.insert(paths.end(), mods.begin(), mods.end());
  append("pv_field.txt");
  return paths;
}

// 只给数字和文件名去行尾注释，歌词和标题里的 #、分号仍是正文。
bool TableComment(string_view text) {
  return text.starts_with('#') || text.starts_with(';') ||
         text.starts_with("//");
}

string_view UnquotedValue(string_view text) {
  text = Trim(text);
  for (auto i = text.find_first_of(" \t"); i != text.npos;
       i = text.find_first_of(" \t", i + 1))
    if (TableComment(text.substr(i + 1)))
      return Trim(text.substr(0, i));
  return text;
}

// 严格定义使用逻辑 ROM 路径。允许引号、反斜杠和空的分隔段，但绝不折叠上级目录。
string ScriptPath(string_view value) {
  value = Trim(value);
  if (value.starts_with('"') || value.starts_with('\'')) {
    auto end = value.find(value.front(), 1);
    if (end == value.npos)
      return {};
    auto tail = Trim(value.substr(end + 1));
    if (!tail.empty() && !TableComment(tail))
      return {};
    value = value.substr(1, end - 1);
  } else {
    value = UnquotedValue(value);
  }
  string name(value);
  std::replace(name.begin(), name.end(), '\\', '/');
  if (!Lower(name).ends_with(".dsc") || name.starts_with('/'))
    return {};
  string result;
  string_view rest(name);
  while (!rest.empty()) {
    auto part = Take(rest, '/');
    if (part.empty() || part == ".")
      continue;
    if (part != Trim(part) || !ValidLeaf(part))
      return {};
    if (result.empty()) {
      if (Lower(part) != "rom")
        return {};
      result = "rom";
    } else {
      result += '/';
      result += part;
    }
  }
  return result;
}

// 4B1020 必须在同一张表内找到五个键，不能拿上一个包的字段拼出一条有效定义。
int DefinitionDate(const TableRow& fields) {
  for (auto key : {"song_name", "song_name_reading", "song_file_name"})
    if (!fields.contains(key) || Trim(fields.at(key)).empty())
      return -1;
  auto integer = [&](const char* key) {
    auto value = Lookup(fields, key);
    return value ? Number(UnquotedValue(*value)).value_or(-1) : -1;
  };
  return integer("bpm") < 0 ? -1 : integer("date");
}

struct PvDefinition {
  TableRow values;
  int date{-1};
  bool mod_definition{};
};

// 4B3BEF 只枚举五个难度组各自 length 范围内的槽。按已有的脚本键查找，
// 不按申报长度分配空间。4B43A5 查不到脚本时，整槽的动作和资源也要跳过。
std::map<string_view, string> ActiveScripts(const TableRow& fields) {
  std::map<string_view, string> scripts;
  for (auto it = fields.lower_bound("difficulty."); it != fields.end(); ++it) {
    const string_view key = it->first;
    if (!key.starts_with("difficulty."))
      break;
    if (!key.ends_with(".script_file_name"))
      continue;
    auto rest = key;
    Take(rest);
    auto group = Take(rest);
    if (group != "easy" && group != "normal" && group != "hard" &&
        group != "extreme" && group != "encore")
      continue;
    auto slot = Number(Take(rest));
    auto length = Lookup(fields, "difficulty." + string(group) + ".length");
    if (!slot || *slot < 0 || !length || rest != "script_file_name" ||
        *slot >= Number(UnquotedValue(*length)).value_or(0))
      continue;
    auto path = ScriptPath(it->second);
    if (!path.empty())
      scripts.emplace(key.substr(0, key.size() - rest.size()), std::move(path));
  }
  return scripts;
}

// 4B872A–4B87E7 先查专用场次，再查通用场次。有长度才替换对应的整张场次表。
void MergeFields(TableRow& values, TableRow& row) {
  std::set<string_view> prefixes;
  for (const auto& [key, value] : row)
    if ((key == "field.length" ||
         (key.starts_with("difficulty.") && key.ends_with(".field.length"))) &&
        Number(value).value_or(-1) >= 0)
      prefixes.insert(string_view(key).substr(0, key.size() - 6));
  if (prefixes.empty())
    return;
  auto prefix = [](string_view key) -> string_view {
    if (key.starts_with("field."))
      return "field.";
    auto pos = key.find(".field.");
    if (!key.starts_with("difficulty.") || pos == key.npos)
      return {};
    return key.substr(0, pos + 7);
  };
  const bool common = prefixes.contains("field.");
  std::erase_if(values, [&](const auto& kv) {
    auto field = prefix(kv.first);
    return !field.empty() && (common || prefixes.contains(field));
  });
  for (auto& [key, value] : row)
    if (prefixes.contains(prefix(key)))
      values.insert_or_assign(key, std::move(value));
}

// 新的完整定义整体替换，不保留旧的难度、媒体、预演及演员槽。
// 4B1529 的日期比较仅适用于原版；启用追加表时按 DML 规则允许日期回退。
void MergePvInput(const fs::path& path, bool mods, bool legacy,
                  std::map<int, PvDefinition>& catalog) {
  const auto file = Lower(Utf8(path.filename()));
  const bool field = file.ends_with("pv_field.txt");
  std::map<int, TableRow> pending;
  Lines(path, [&](string_view key, const string& value) {
    if (!key.starts_with("pv_"))
      return;
    key.remove_prefix(3);
    auto digits = Take(key);
    auto id = Number(digits);
    if (!id || *id <= 0 || key.empty() || digits != Trim(digits))
      return;
    pending[*id][string(key)] = value;
  });
  for (auto& [id, row] : pending) {
    auto previous = catalog.find(id);
    const int date = DefinitionDate(row);
    if (date >= 0) {
      if (!mods && previous != catalog.end() && previous->second.date >= date)
        continue;
      catalog[id] = {std::move(row), date, file == "mod_pv_db.txt"};
      continue;
    }
    // 只有旧式散装表可逐键补齐，而且不能覆盖有效的正式定义。
    const bool loose = legacy && !row.contains("date") &&
                       (previous == catalog.end() || previous->second.date < 0);
    if (previous == catalog.end() &&
        (!loose || field || !row.contains("song_name")))
      continue;
    auto& values = catalog[id].values;
    if (loose) {
      for (auto& [key, value] : row)
        values.insert_or_assign(key, std::move(value));
    } else if (field) {
      MergeFields(values, row);
    }
  }
}

// 保留字段的独立长度语义，避免脚本缺失时把过期槽上的动作、效果和路径计入审计。
// 返回有效的视频声明，不以查找物理文件的成败改变声明类型。
bool ReadSong(const Rom& rom, const PvDefinition& definition, Song& song) {
  MovieList movies;
  int osage_length = -1;
  const auto scripts = ActiveScripts(definition.values);
  for (const auto& [key, value] : definition.values) {
    if (value.empty())
      continue;
    if (definition.date >= 0 && key.starts_with("difficulty.") &&
        key != "difficulty.attribute.slide") {
      // 版号、难度、场次均绑定到已选脚本；公用 slide 不受脚本槽过滤。
      string_view rest = key;
      Take(rest);
      Take(rest);
      Take(rest);
      auto script =
          Lookup(scripts, string_view(key).substr(0, key.size() - rest.size()));
      if (!script)
        continue;
      if (rest == "script_file_name") {
        ParseSong(rom, song, key, *script);
        continue;
      }
    }
    if (key == "osage_init.length")
      osage_length = Number(value).value_or(-1);
    else if (key == "movie_list.length")
      movies.count = Number(value).value_or(0);
    else if (key == "movie_list.0.name" || key == "movie_list.1.name")
      movies.names[key == "movie_list.1.name" ? 1 : 0] = value;
    else if (key == "bpm" || key.ends_with(".edition")) {
      ParseSong(rom, song, key, string(UnquotedValue(value)));
    } else {
      ParseSong(rom, song, key, value);
    }
  }
  movies.Resolve(rom, song);
  if (osage_length >= 0)
    song.osage_init.erase(song.osage_init.lower_bound(osage_length),
                          song.osage_init.end());
  const auto file = Lookup(definition.values, "movie_file_name");
  return movies.Declared() || (file && !file->empty());
}

// 与实际播放入口一致，主轨不可用时不擅自改唱者。只要还有一个能播放的模式
// 就保留条目。三维舞台的可选视频、封面和某个难度缺失都不能单独淘汰整曲。
std::optional<FilteredSong> MissingPlayback(const Song& song, bool video) {
  const bool standalone = StandalonePresentation(song, video);
  const bool animation = !video && song.AnimationOnly();
  const auto& movie =
      song.movie_path.empty() ? song.second_movie_path : song.movie_path;
  const bool missing_movie = standalone && !animation && !AssetAvailable(movie);
  const bool missing_chart = !song.Choose() && (!standalone || missing_movie);
  const bool missing_audio = !AssetAvailable(song.audio_path);
  if (!missing_audio && !missing_chart && !missing_movie)
    return std::nullopt;
  return FilteredSong{song.id, song.title, missing_audio, missing_chart,
                      missing_movie};
}

}  // namespace

// 先完成整张曲库的定义替换，再落实文件遮挡与默认难度，避免已淘汰的记录触发 I/O。
void Rom::IndexSongs(std::string_view language, bool filter_unplayable) {
  float default_lightness = 1;
  for (const auto& game : TablePaths(*this, "game_db.txt"))
    Lines(game, [&](string_view key, const string& val) {
      if (key == "game.npr_chara_lightness")
        if (auto v = Number<float>(val); v && *v >= 0 && *v <= 4)
          default_lightness = *v;
    });

  std::map<int, PvDefinition> catalog;
  const auto mods = AssetPvTables(root);
  for (const auto& table : PvInputs(*this, mods))
    MergePvInput(table, !mods.empty(), !mount, catalog);
  songs.reserve(catalog.size());
  for (const auto& [id, definition] : catalog) {
    Song song;
    song.id = id;
    song.mod_definition = definition.mod_definition;
    song.npr_lightness = default_lightness;
    const bool video = ReadSong(*this, definition, song);
    song.SelectText(definition.values, language);
    if (song.title.empty())
      continue;
    ResolveCast(song);
    FinalizeCharts(song.charts);
    // 0x4B5333–0x4B5621 先选整套难度表，若缺失则两张表一起退回曲目级。
    // 先为每张谱面落实回退，再切换默认难度，避免 ForChart 串用其他谱面的效果槽。
    for (auto& chart : song.charts) {
      // 空的外部脚本不能抢占其它难度的有效默认谱面。
      if (filter_unplayable && chart.exists)
        chart.exists = AssetAvailable(chart.path);
      // 4B51AB–4B532D 从 00 到 19 查找。难度表非空时不再逐槽回退。
      if (chart.hand_items.empty())
        chart.hand_items = song.hand_items;
      if (!chart.edit_effects.empty())
        continue;
      chart.edit_effects = song.edit_effects;
      chart.edit_effect_low = song.edit_effect_low;
    }
    auto selected = song.Choose();
    if (selected) {
      // 只有默认谱面要替换通用表时才需另存一份，供后续 ForChart 切回。
      if (selected->field_length >= 0) {
        song.base_field_length_ = song.field_length;
        song.base_fields_ = std::move(song.field_data);
      }
      song.edit_effects = selected->edit_effects;
      song.hand_items = selected->hand_items;
      song.edit_effect_low = selected->edit_effect_low;
    }
    song.ResolveFields(selected);
    if (filter_unplayable) {
      if (auto missing = MissingPlayback(song, video)) {
        filtered_songs.push_back(std::move(*missing));
        continue;
      }
    }
    songs.push_back(std::move(song));
  }
  if (songs.empty() && !filtered_songs.empty())
    throw runtime_error(
        "No playable songs with DLC disabled. Check the base "
        "files and mod dependencies, or enable DLC.");
  if (songs.empty())
    throw runtime_error("No named songs in " + Utf8(root / "pv_db.txt"));
}

namespace {
using Bytes = std::vector<std::uint8_t>;

std::uint32_t Le32(const std::uint8_t* p) {
  return p[0] | p[1] << 8 | p[2] << 16 | std::uint32_t(p[3]) << 24;
}

std::uint32_t Be32(const std::uint8_t* p) {
  return std::uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

// 原始索引表的有界小端视图。表项偏移来自文件，访问字段前校验整段范围。
struct Index {
  Bytes data;

  explicit Index(const fs::path& path) {
    auto size = AssetSize(path);
    if (size < 20 || size > 32 * 1024 * 1024)
      throw runtime_error("Invalid index length");
    data.resize(static_cast<size_t>(size));
    if (!AssetInput(path, std::ios::binary)
             .read(reinterpret_cast<char*>(data.data()), data.size()))
      throw runtime_error("Short ROM index");
  }

  int size() const { return static_cast<int>(data.size()); }

  void Bounds(int start, int count, int stride) const {
    if (start < 0 || start > size() || count < 0 ||
        count > (size() - start) / stride)
      throw runtime_error("Index outside input");
  }

  int Word(int offset) const {
    Bounds(offset, 1, 4);
    return static_cast<int>(Le32(data.data() + offset));
  }

  // 112 字节舞台行末尾是六个小端单精度数。零宽度和零高度均有实际记录，
  // 不能把它们改成默认矩形。只在数据损坏时关闭该舞台的基础地面。
  Stage::Ring ReadRing(int row) const {
    std::array<float, 6> values;
    for (int i = 0; i < 6; ++i) {
      values[i] = std::bit_cast<float>(Word(row + 0x58 + 4 * i));
      if (!std::isfinite(values[i]))
        return {};
    }
    const auto [x, z, width, height, inside, outside] = values;
    if (width < 0 || height < 0)
      return {};
    return {x, z, width, height, inside, outside};
  }

  string Text(int offset) const {
    int start = Word(offset);
    if (start <= 0 || start >= size())
      throw runtime_error("Bad string offset");
    auto p = reinterpret_cast<const char*>(data.data() + start);
    auto end = static_cast<const char*>(
        std::memchr(p, 0, std::min(1024, size() - start)));
    if (!end)
      throw runtime_error("Unterminated ROM string");
    return string(p, end);
  }

  void ExtractMotionDb() {
    auto magic = string_view(reinterpret_cast<const char*>(data.data()), 4);
    bool compressed = magic == "FArC";
    if (!compressed && magic != "FArc")
      throw runtime_error("Unsupported motion archive");
    auto length = Be32(data.data() + 4);
    if (length < 4 || length > 65536 || length + 8 > data.size())
      throw runtime_error("Invalid motion directory");
    auto end = length + 8;
    const auto stride = compressed ? 12u : 8u;
    for (std::size_t i = 12; i < end;) {
      auto name = reinterpret_cast<const char*>(data.data() + i);
      auto stop = static_cast<const char*>(std::memchr(name, 0, end - i));
      if (!stop || stop == name)
        break;
      i += stop - name + 1;
      if (i + stride > end)
        throw runtime_error("Truncated motion directory");
      auto entry = data.data() + i;
      i += stride;
      if (Lower(string_view(name, stop)) != "mot_db.bin")
        continue;
      const auto start = Be32(entry), stored = Be32(entry + 4);
      const auto raw = compressed ? Be32(entry + 8) : 0u;
      if (start < end || start >= data.size() || stored == 0 ||
          stored > data.size() - start ||
          (raw ? raw : stored) > 16 * 1024 * 1024)
        throw runtime_error("Invalid motion member");
      if (raw == 0) {
        data = Bytes(data.begin() + start, data.begin() + start + stored);
        return;
      }
#if ANYDIVA_HAS_ZLIB
      Bytes result(raw);
      z_stream stream{};
      stream.next_in = data.data() + start;
      stream.avail_in = stored;
      stream.next_out = result.data();
      stream.avail_out = raw;
      if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK)
        throw runtime_error("Cannot open gzip stream");
      auto status = inflate(&stream, Z_FINISH);
      inflateEnd(&stream);
      if (status != Z_STREAM_END || stream.total_out != raw)
        throw runtime_error("Invalid gzip motion index");
      data = std::move(result);
      return;
#else
      throw runtime_error("Compressed motion index requires zlib");
#endif
    }
    throw runtime_error("Missing mot_db.bin");
  }
};

string LightKey(string_view name) {
  auto pos = name.rfind("_EFF_LT_");
  if (pos == name.npos)
    return {};
  auto suffix = name.substr(pos + 8);
  if (suffix.empty() || suffix.find_first_not_of("0123456789") != name.npos)
    return {};
  while (suffix.size() > 1 && suffix.front() == '0')
    suffix.remove_prefix(1);
  return string(name.substr(0, pos + 8)) + string(suffix);
}

// 仅去掉 PV 或 NS 编号后的 S<n> 场景后缀。STGNS 自身包含的 S 属于舞台名。
string EffectCategory(string_view name) {
  auto rest = name;
  auto digits = [&] {
    auto n = rest.find_first_not_of("0123456789");
    if (n == 0 || rest.empty())
      return false;
    rest.remove_prefix(std::min(n, rest.size()));
    return true;
  };
  auto take_prefix = [&](string_view prefix) {
    if (!rest.starts_with(prefix))
      return false;
    rest.remove_prefix(prefix.size());
    return true;
  };
  if (take_prefix("STG") && (!take_prefix("D") || digits()) &&
      (take_prefix("PV") || take_prefix("NS")) && digits()) {
    auto base = name.substr(0, name.size() - rest.size());
    if (take_prefix("S") && digits() && rest.empty())
      return "EFF" + string(base);
  }
  return "EFF" + string(name);
}

fs::path BankPath(const Rom& rom, const string& set) {
  string stem = "rob/mot_" + set;
  auto path = rom.Local(stem + ".farc");
  if (!AssetIsFile(path))
    path = rom.Local(stem + ".bin");
  if (AssetIsFile(path)) {
    auto size = AssetSize(path);
    if (size >= 16 && size <= 192 * 1024 * 1024)
      return path;
  }
  return {};
}
}  // namespace

// stage_data.bin 每条 112 字节。+0x38 是舞台回放，+0x3C 是视频目标，负值表示无目标。
void Rom::IndexStages(const fs::path& path) {
  Index b(path);
  int count = b.Word(0), table = b.Word(4), counts = b.Word(12),
      lists = b.Word(16);
  b.Bounds(table, count, 112);
  b.Bounds(counts, count, 4);
  b.Bounds(lists, count, 8);
  std::map<string, Stage> parsed;
  int total = 0;
  for (int i = 0; i < count; ++i) {
    int row = table + i * 112;
    auto& stage = parsed[Upper(b.Text(row))];
    stage.row_index = i;
    stage.object_id = b.Word(row + 8);
    stage.effect = b.Text(row + 4);
    auto reflect = b.Word(row + 28), config = b.Word(row + 76);
    stage.reflect_object = reflect == -1 ? -1 : reflect & 0xffff;
    stage.has_reflect = config > 0 && config <= b.size() - 12;
    // +0x44 是独立于反射配置指针和灯光的模式。仅模式 0 且有代理的记录能
    // 确认为纯舞台倒影。模式 1、2 及缺配置的水面继续保留角色反射能力。
    stage.stage_only_reflection =
        stage.has_reflect && stage.reflect_object >= 0 && b.Word(row + 68) == 0;
    stage.lens = {b.Word(row + 36), b.Word(row + 40), b.Word(row + 44)};
    stage.monitor_texture_id = b.Word(row + 56);
    stage.movie_texture_id = b.Word(row + 60);
    stage.ring = b.ReadRing(row);
    auto n = b.Word(counts + i * 4), start = b.Word(lists + i * 8 + 4);
    if (n == 0)
      continue;
    if (n > 65536 || n > b.size() / 4 - total)
      throw runtime_error("Too many stage UID entries");
    b.Bounds(start, n, 4);
    total += n;
    for (int j = 0; j < n; ++j) {
      int uid = b.Word(start + 4 * j);
      if (uid < 0)
        break;
      stage.auth_ids.push_back(uid);
    }
  }
  for (auto& [name, entry] : parsed)
    stages_[name] = std::move(entry);
  stage_count = static_cast<int>(stages_.size());
}

// 物件归属由物件库编码的集合 ID 决定，不能仅根据物件名称前缀推断。
void Rom::IndexObjects(const fs::path& path) {
  Index b(path);
  int n = b.Word(0), table = b.Word(8), count = b.Word(12), list = b.Word(16);
  b.Bounds(table, n, 36);
  b.Bounds(list, count, 8);
  std::vector<ObjectSet> entries;
  std::map<string, ObjectKey> by_item;
  entries.reserve(n);
  for (int i = 0; i < n; ++i) {
    int row = table + 36 * i;
    auto file = b.Text(row + 16);
    if (!ValidLeaf(file))
      throw runtime_error("Invalid object archive name");
    entries.push_back({b.Word(row + 4), b.Text(row), file, b.Text(row + 8),
                       b.Text(row + 12)});
  }
  for (int i = 0; i < count; ++i) {
    int row = list + i * 8;
    // 高低半字来自同一行，不能分别合并。高位集合号也可能超过有符号 16 位。
    const auto packed = static_cast<std::uint32_t>(b.Word(row));
    by_item[Upper(b.Text(row + 4))] = {static_cast<std::uint16_t>(packed >> 16),
                                       static_cast<std::uint16_t>(packed)};
  }
  // 465E00–465E29 按 setID 整行替换。新表已删除的物件不能继续指向同号新集合。
  std::set<int> replaced;
  for (const auto& entry : entries)
    if (objects_.contains(entry.id))
      replaced.insert(entry.id);
  if (!replaced.empty())
    std::erase_if(owners_, [&](const auto& pair) {
      return replaced.contains(pair.second.set);
    });
  for (auto& entry : entries) {
    if (auto old = FindObjectSet(entry.id)) {
      auto name = object_names_.find(Upper(old->name));
      if (name != object_names_.end() && name->second == entry.id)
        object_names_.erase(name);
    }
    object_names_[Upper(entry.name)] = entry.id;
    objects_[entry.id] = std::move(entry);
  }
  for (const auto& [name, key] : by_item)
    owners_[name] = key;
}

// 读取原始动作组成员、动作序号和可选的全局 ID 表。
void Rom::IndexMotions(const fs::path& path) {
  Index b(path);
  b.ExtractMotionDb();
  int count = b.Word(12), table = b.Word(4), total = 0;
  b.Bounds(table, count, 16);
  std::map<string, MotionEntry> entries;
  std::map<int, string> names;
  for (int i = 0; i < count; ++i) {
    int row = table + 16 * i;
    auto set = b.Text(row);
    if (!ValidLeaf(set) || set.size() > 240)
      throw runtime_error("Invalid motion set");
    int start = b.Word(row + 4), n = b.Word(row + 8), ids = b.Word(row + 12);
    b.Bounds(start, n, 4);
    if (n > b.size() / 4 - total)
      throw runtime_error("Too many motions");
    total += n;
    bool has_ids = ids > 0 && ids <= b.size() - 4 * n;
    for (int j = 0; j < n; ++j) {
      int id = has_ids ? b.Word(ids + 4 * j) : -1;
      auto name = Upper(b.Text(start + j * 4));
      entries[name] = {set, j, n, id};
      if (id >= 0)
        names[id] = std::move(name);
    }
  }
  for (auto& [name, entry] : entries)
    motions_[name] = std::move(entry);
  // rob_mot_tbl.bin 引用的是全局编号，不能用动作组内的 j 或字典排序反推。
  for (auto& [id, name] : names)
    motion_names_[id] = std::move(name);
}

// 使用原始 UID 处理 DLC 编号重映射，未标记为 A 的记录不提供活动动画。
void Rom::IndexAuth(const fs::path& path) {
  std::map<int, AuthEntry> entries;
  Lines(path, [&](string_view key, const string& value) {
    if (Take(key) != "uid")
      return;
    auto id = Number(Take(key));
    if (!id || *id < 0)
      return;
    if (key == "category")
      entries[*id].category = Trim(value);
    else if (key == "value" && value.starts_with("A "))
      entries[*id].name = Trim(string_view(value).substr(2));
    else if (key == "org_uid")
      entries[*id].uid = Number(value).value_or(-1);
  });
  for (auto& [id, clip] : entries) {
    if (!SafeStem(clip.name) || !SafeStem(clip.category))
      continue;
    if (clip.uid < 0)
      clip.uid = id;
    clips_[clip.uid] = std::move(clip);
  }
}

// 无舞台记录时只接纳确实存在的同名物件集或能由物件归属验证的别名。
void Rom::ResolveAliases() {
  for (const auto& song : songs) {
    for (const auto& original : song.stages) {
      auto name = Upper(original);
      if (stages_.contains(name))
        continue;
      if (auto set = FindObjectSet(name);
          set && AssetIsFile(Local("objset/" + set->archive))) {
        auto& alias = stages_[name];
        alias.object_id = set->id;
        alias.effect = EffectCategory(name);
        continue;
      }
      auto split = name.find("_EFF_");
      if (split != name.npos && split > 0 && name.ends_with(".MB")) {
        auto parent = FindStage(name.substr(0, split));
        auto set = Owner(name.substr(0, name.size() - 3));
        if (parent && set && parent->object_id == set->id)
          stages_[name] = *parent;
      }
    }
  }
}

// 先确认挂载根和曲目，再尝试各可选索引。单个索引损坏保留告警，不中断其他表。
Rom Rom::Open(const fs::path& path) {
  return Open(path, AssetOptions{});
}

Rom Rom::Open(const fs::path& path, const AssetOptions& options) {
  if (path.empty())
    throw std::invalid_argument("A ROM directory is required");
  Rom rom;
  rom.root = fs::absolute(path).lexically_normal();
  if (Lower(Utf8(rom.root.filename())) == "diva_main.cpk")
    rom.root = rom.root.parent_path();
  if (!fs::is_directory(rom.root))
    throw runtime_error("Missing ROM directory: " + Utf8(path));
  rom.source = rom.root;
  const bool packed = AssetIsFile(rom.root / "diva_main.cpk");
  if (packed || (options.mods && (!options.mods_dir.empty() ||
                                  AssetIsFile(rom.root / "config.toml") ||
                                  fs::is_directory(rom.root / "mods")))) {
    rom.mount = MountAssets(rom.root, options);
  } else if (!AssetIsFile(rom.Local("pv_db.txt")) &&
             fs::is_directory(rom.Local("rom"))) {
    auto nested = rom.root / "rom" / "pv_db.txt";
    RejectLink(nested);
    if (AssetIsFile(nested))
      rom.root /= "rom";
  }
  if (!rom.mount)
    rom.source = rom.root;
  rom.BuildIndexes(options, packed);
  return rom;
}

#ifndef _WIN32
Rom Rom::Open(std::shared_ptr<const CpkFiles> files,
              const AssetOptions& options) {
  Rom rom;
  rom.mount = MountAssets(std::move(files), options);
  rom.BuildIndexes(options, true);
  return rom;
}
#endif

void Rom::BuildIndexes(const AssetOptions& options, bool packed) {
  if (mount) {
    root = mount->Root();
    warnings = mount->Warnings();
  }
  IndexSongs(options.language, packed && !options.dlc);
  auto optional = [&](string_view name, auto read) {
    auto paths = TablePaths(*this, name);
    if (paths.empty())
      warnings.emplace_back("Missing index " + string(name));
    for (const auto& file : paths) {
      try {
        (this->*read)(file);
      } catch (const std::exception& ex) {
        warnings.emplace_back(Utf8(file.filename()) + " / " + ex.what());
      }
    }
  };
  optional("stage_data.bin", &Rom::IndexStages);
  optional("objset/obj_db.bin", &Rom::IndexObjects);
  optional("rob/mot_db.farc", &Rom::IndexMotions);
  optional("auth_3d/auth_3d_db.bin", &Rom::IndexAuth);
  for (const auto& [id, clip] : clips_) {
    auto name = Upper(clip.name);
    auth_names_[name] = id;
    auth_categories_[clip.category].push_back(id);
    auto key = LightKey(name);
    if (!key.empty() && !light_numbers_.emplace(key, id).second)
      light_numbers_[key] = -1;
  }
  ResolveAliases();
  if (packed && !options.dlc) {
    // 必须先合并舞台别名和动作组，才能判断已选场次的物理归属。
    std::set<int> removed;
    for (auto& song : songs) {
      const auto* previous = song.Choose();
      if (auto missing = CheckSceneDependencies(*this, song)) {
        removed.insert(song.id);
        filtered_songs.push_back(std::move(*missing));
      } else if (previous && !previous->exists) {
        // 默认谱被排除时先恢复通用表，再按新的默认谱覆盖。其它难度保留原槽号。
        const auto* selected = song.Choose();
        if (previous->field_length >= 0) {
          song.field_length = song.base_field_length_;
          song.field_data = std::move(song.base_fields_);
        }
        if (selected->field_length >= 0) {
          song.base_field_length_ = song.field_length;
          song.base_fields_ = std::move(song.field_data);
        }
        song.edit_effects = selected->edit_effects;
        song.edit_effect_low = selected->edit_effect_low;
        song.hand_items = selected->hand_items;
        song.ResolveFields(selected);
      }
    }
    std::erase_if(songs,
                  [&](const Song& s) { return removed.contains(s.id); });
    std::sort(filtered_songs.begin(), filtered_songs.end(),
              [](const auto& a, const auto& b) { return a.id < b.id; });
    if (songs.empty())
      throw runtime_error(
          "No playable songs with DLC disabled. Check motion, "
          "stage and background dependencies, or enable DLC.");
  }
}

const Song* Rom::Find(int id) const {
  auto it =
      std::lower_bound(songs.begin(), songs.end(), id,
                       [](const Song& s, int value) { return s.id < value; });
  return it != songs.end() && it->id == id ? &*it : nullptr;
}

const Stage* Rom::FindStage(string_view name) const {
  return Lookup(stages_, Upper(name));
}

const ObjectSet* Rom::FindObjectSet(int id) const {
  return Lookup(objects_, id);
}

const ObjectSet* Rom::FindObjectSet(string_view name) const {
  auto id = Lookup(object_names_, Upper(name));
  return id ? FindObjectSet(*id) : nullptr;
}

const ObjectSet* Rom::Owner(string_view name) const {
  auto key = Lookup(owners_, Upper(name));
  return key && key->set != 0xffff ? FindObjectSet(key->set) : nullptr;
}

std::optional<std::uint16_t> Rom::ObjectId(string_view uid) const {
  auto key = Lookup(owners_, Upper(uid));
  if (!key || key->set == 0xffff || key->id == 0xffff ||
      !FindObjectSet(key->set))
    return std::nullopt;
  return key->id;
}

const MotionEntry* Rom::Motion(string_view name) const {
  return Lookup(motions_, Upper(name));
}

std::string_view Rom::MotionName(int id) const {
  auto name = Lookup(motion_names_, id);
  return name ? string_view(*name) : string_view{};
}

const AuthEntry* Rom::Auth(int uid) const {
  return Lookup(clips_, uid);
}

// 2CC330 按完整类别匹配。不能根据名字前缀将舞台特效归到个人动画。
std::span<const int> Rom::AuthCategory(string_view category) const {
  auto it = auth_categories_.find(category);
  if (it == auth_categories_.end())
    return {};
  return it->second;
}

const AuthEntry* Rom::Auth(string_view name) const {
  auto key = Upper(name);
  if (auto uid = Lookup(auth_names_, key))
    return Auth(*uid);
  auto uid = Lookup(light_numbers_, LightKey(key));
  return uid ? Auth(*uid) : nullptr;
}

fs::path Rom::StagePath(string_view name) const {
  auto entry = FindStage(name);
  if (entry) {
    if (auto set = FindObjectSet(entry->object_id)) {
      auto file = Local("objset/" + set->archive);
      if (AssetIsFile(file))
        return file;
    }
  }
  return {};
}

fs::path Rom::MotionPath(string_view name) const {
  auto entry = Motion(name);
  return entry ? BankPath(*this, entry->set) : fs::path{};
}

namespace {
// 按扩展名检查原始文件头和归档声明长度，不解压整个资源包。
void CheckHeader(const fs::path& file, const std::uint8_t* bytes,
                 std::uintmax_t length) {
  const auto ext = Lower(Utf8(file.extension()));
  auto magic = string_view(reinterpret_cast<const char*>(bytes), 4);
  if (ext == ".farc") {
    auto size = Be32(bytes + 4);
    if ((magic != "FArc" && magic != "FARC" && magic != "FArC") || size < 4 ||
        size > length - 8)
      throw runtime_error("Invalid FARC header");
  } else if (ext == ".ogg" && magic != "OggS")
    throw runtime_error("Invalid OGG header");
  else if (ext == ".usm" && magic != "CRID")
    throw runtime_error("Invalid USM header");
  else if (ext == ".wmv" && Be32(bytes) != 0x3026B275u)
    throw runtime_error("Invalid WMV header");
  else if (ext == ".dsc" && (length % 4 || !Le32(bytes)))
    throw runtime_error("Invalid DSC size or header");
}
}  // namespace

namespace {
// 单次预检只缓存路径与结果，不保留文件句柄。重复引用不会重复读文件或重复记录告警。
struct BundleProbe {
  const Rom& rom;
  const Song& song;
  Bundle bundle;
  std::map<fs::path, bool> tested;
  std::set<string> categories;

  // 保留挂载时的可选索引告警，并单独记录本曲的已解析引用数。
  BundleProbe(const Rom& source, const Song& selected)
      : rom(source), song(selected) {
    bundle.stage_refs = static_cast<int>(song.stages.size());
    bundle.warnings = rom.warnings;
  }

  // 最多读取文件头 96 字节。可选文件不存在时静默跳过，已存在但损坏时仍记录错误。
  bool Probe(const fs::path& path, bool required = true) {
    if (path.empty())
      return false;
    auto [it, fresh] = tested.try_emplace(path, false);
    if (!fresh)
      return it->second;
    try {
      // Song 可由调用方复制后改写，实际打开文件前重新核对挂载边界。
      if (rom.Local(Utf8(path.lexically_relative(rom.root))) != path)
        throw runtime_error("Foreign ROM path");
      if (!AssetIsFile(path)) {
        if (required)
          bundle.warnings.push_back("Not found: " + Utf8(path.filename()));
        return false;
      }
      const auto length = AssetSize(path);
      std::array<std::uint8_t, 96> bytes{};
      AssetInput file(path, std::ios::binary);
      file.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
      bundle.bytes_read += file.gcount();
      if (file.gcount() < 8)
        throw runtime_error("Short file");
      CheckHeader(path, bytes.data(), length);
      bundle.files.push_back(path);
      it->second = true;
      return true;
    } catch (const std::exception& ex) {
      bundle.warnings.push_back(Utf8(path.filename()) + " / " + ex.what());
      return false;
    }
  }

  // 每个编辑特效需要一份动画和一份图集。未识别的编号只产生诊断，不尝试打开文件。
  void CheckEditEffects() {
    // 曲目预检包含所有可用难度。ForChart 产生的单谱面副本只检查该谱的覆盖表。
    std::set<std::pair<int, int>> references(song.edit_effects.begin(),
                                             song.edit_effects.end());
    for (const auto& chart : song.charts)
      if (chart.exists)
        references.insert(chart.edit_effects.begin(), chart.edit_effects.end());
    for (const auto& [index, id] : references) {
      if (!CanResolveEditEffect(id, song.mod_definition)) {
        bundle.warnings.push_back("Unknown edit_effect[" +
                                  std::to_string(index) +
                                  "] = " + std::to_string(id));
        continue;
      }
      auto digits = std::to_string(id);
      if (digits.size() < 3)
        digits.insert(0, 3 - digits.size(), '0');
      Probe(rom.Local("2d/aet_gam_eff" + digits + ".bin"));
      Probe(rom.Local("2d/spr_gam_eff" + digits + ".farc"));
    }
  }

  // 先检查音视频和谱面。视频使用 ParseMedia 已解析的最终路径，防止误报 MP4 缺失。
  void CheckDirect() {
    if (song.audio_path.empty())
      bundle.warnings.emplace_back("No audio for this PV");
    Probe(song.audio_path);
    Probe(song.movie_path);
    Probe(song.second_movie_path);
    for (const auto& chart : song.charts)
      Probe(chart.path);
    for (const auto& [key, path] : song.direct) {
      if (key == "movie_file_name") {
        if (song.movie_path.empty())
          bundle.warnings.push_back("Missing video: " + path);
      } else
        Probe(rom.Local(path));
    }
    Probe(rom.Local("rob/rob_mot_tbl.bin"), false);
  }

  // 舞台别名分别计入解析数，共用的物件集只预检一次。
  void CheckStages() {
    std::set<int> sets;
    for (const auto& name : song.stages) {
      auto entry = rom.FindStage(name);
      if (!entry) {
        bundle.warnings.push_back("Unknown stage: " + name);
        continue;
      }
      ++bundle.resolved_stages;
      if (!entry->effect.empty())
        categories.insert(entry->effect);
      if (!sets.insert(entry->object_id).second)
        continue;
      auto set = rom.FindObjectSet(entry->object_id);
      if (!set)
        bundle.warnings.push_back("Unknown object set: " +
                                  std::to_string(entry->object_id));
      else if (Probe(rom.Local("objset/" + set->archive)))
        ++bundle.object_sets;
    }
  }

  // 先把动作名映射到动作组，再检查每个动作组的归档。
  void CheckMotions() {
    std::set<string> banks;
    for (const auto& name : song.motions) {
      if (auto entry = rom.Motion(name))
        banks.insert(entry->set);
      else
        bundle.warnings.push_back("Unknown motion: " + name);
    }
    for (const auto& bank : banks) {
      auto path = BankPath(rom, bank);
      if (path.empty())
        bundle.warnings.push_back("Missing motion bank: " + bank);
      else
        Probe(path);
    }
  }

  // 角色物件、场次动画和灯光按各自数据库查找。附属镜头与辅助表允许缺失。
  void CheckEffects() {
    for (const auto& [key, name] : song.chreff) {
      if (!key.ends_with(".name"))
        continue;
      auto type = Lookup(song.chreff, key.substr(0, key.size() - 4) + "type");
      if (!type || *type != "AUTH3D_OBJ")
        continue;
      string stem = name;
      std::erase(stem, '_');
      if (auto entry = rom.FindObjectSet(stem))
        Probe(rom.Local("objset/" + entry->archive));
      else
        bundle.warnings.push_back("Unknown character set: " + name);
    }
    auto effects = song.effects;
    for (const auto& [_, name] : song.stage_lighting)
      effects.insert(name);
    for (const auto& name : effects) {
      if (auto entry = rom.Auth(name))
        categories.insert(entry->category);
      else
        bundle.warnings.push_back("Unknown Auth3D: " + name);
    }
    auto digits = std::to_string(song.id);
    if (digits.size() < 3)
      digits.insert(0, 3 - digits.size(), '0');
    const string pv = "PV" + digits;
    categories.insert("CAM" + pv);
    categories.insert("ITM" + pv);
    for (const auto& category : categories)
      Probe(rom.Local("auth_3d/" + category + ".farc"), false);
    Probe(rom.Local("rob/mot_" + pv + ".farc"), false);
    Probe(rom.Local("rob/mothead_" + pv + ".bin"), false);
    Probe(rom.Local("light_param/light_pv" + digits + ".farc"), false);
    Probe(rom.Local("2d/aet_gam_pv" + digits + ".bin"), false);
  }
};
}  // namespace

// 保留预检顺序，使重复引用的首次告警和文件统计在不同运行间稳定。
Bundle Rom::Prepare(const Song& song) const {
  if (!Find(song.id))
    throw std::invalid_argument("Song does not belong to this ROM");
  BundleProbe inspection(*this, song);
  inspection.CheckDirect();
  inspection.CheckEditEffects();
  inspection.CheckStages();
  inspection.CheckMotions();
  inspection.CheckEffects();
  return std::move(inspection.bundle);
}

// 从 Vorbis 标识头和末尾 Ogg 页得到音频长度，损坏文件返回零。
double OggDuration(const fs::path& path) {
  if (path.empty())
    return 0;
  AssetInput file(path, std::ios::binary | std::ios::ate);
  std::array<std::uint8_t, 58> header{};
  const std::streamoff size = file.tellg();
  if (size < 85 || !file.seekg(0).read(reinterpret_cast<char*>(header.data()),
                                       header.size()))
    return 0;
  const auto* h = header.data();
  if (std::memcmp(h, "OggS\0\2", 6) || h[26] != 1 || h[27] != 30 ||
      h[28] != 1 || std::memcmp(h + 29, "vorbis", 6) || Le32(h + 35) != 0 ||
      (h[39] != 1 && h[39] != 2 && h[39] != 4) || !(h[57] & 1))
    return 0;
  const auto rate = Le32(h + 40);
  if (rate < 8000 || rate > 192000)
    return 0;
  auto max_page = static_cast<int>(
      std::min<std::streamoff>(size - 58, 27 + 255 + 255 * 255));
  for (int n = std::min(8192, max_page);; n = max_page) {
    Bytes tail(n);
    if (!file.seekg(-n, std::ios::end)
             .read(reinterpret_cast<char*>(tail.data()), n))
      return 0;
    for (int i = n - 27; i >= 0; --i) {
      auto page = tail.data() + i;
      if (std::memcmp(page, "OggS\0", 5) || (page[5] != 4 && page[5] != 5) ||
          Le32(page + 14) != Le32(h + 14))
        continue;
      int bytes = 27 + page[26];
      if (bytes > n - i)
        continue;
      for (int j = 0; j < page[26]; ++j)
        bytes += page[27 + j];
      if (bytes != n - i)
        continue;
      auto samples = Le32(page + 6) | std::uint64_t(Le32(page + 10)) << 32;
      if (samples > std::uint64_t(std::numeric_limits<std::int64_t>::max()))
        return 0;
      return static_cast<double>(samples) / rate;
    }
    if (n == max_page)
      return 0;
  }
}
}  // namespace anydiva
