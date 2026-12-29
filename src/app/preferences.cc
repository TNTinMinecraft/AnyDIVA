#include "app/preferences.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "menu/menu_language.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace anydiva {
namespace {
namespace fs = std::filesystem;
using std::string;
using std::string_view;
constexpr std::size_t kMaxBytes = 1024 * 1024;

// 严格校验 UTF-8，包括过长编码、代理项和超出 Unicode 范围的码点。
void ValidateUtf8(string_view text) {
  for (size_t i = 0; i < text.size();) {
    unsigned char c = static_cast<unsigned char>(text[i++]);
    if (c < 128)
      continue;
    if (c < 0xc2 || c > 0xf4)
      throw std::runtime_error("Invalid UTF-8 in preferences");
    unsigned count = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    unsigned code = c & (0x3f >> count);
    for (unsigned n = 0; n < count; ++n) {
      if (i == text.size() ||
          (static_cast<unsigned char>(text[i]) & 0xc0) != 0x80)
        throw std::runtime_error("Invalid UTF-8 in preferences");
      code = (code << 6) | (static_cast<unsigned char>(text[i++]) & 0x3f);
    }
    if ((count == 1 && code < 0x80) || (count == 2 && code < 0x800) ||
        (count == 3 && code < 0x10000) || (code >= 0xd800 && code <= 0xdfff) ||
        code > 0x10ffff)
      throw std::runtime_error("Invalid UTF-8 in preferences");
  }
}

// 单遍解析受限的偏好 JSON，所有错误都在发布新设置之前报告。
struct Json {
  string_view text;
  std::size_t pos{};

  [[noreturn]] void Bad() const {
    throw std::runtime_error("Invalid AnyDIVA preferences at byte " +
                             std::to_string(pos));
  }

  char Peek() const { return pos < text.size() ? text[pos] : '\0'; }

  void Ws() {
    while (Peek() == ' ' || Peek() == '\t' || Peek() == '\r' || Peek() == '\n')
      ++pos;
  }

  bool Eat(char c) {
    Ws();
    if (Peek() != c)
      return false;
    ++pos;
    return true;
  }

  void Need(char c) {
    if (!Eat(c))
      Bad();
  }

  // 转义序列的每个 UTF-16 码元必须恰好有四位十六进制数字。
  unsigned Hex4() {
    if (text.size() - pos < 4)
      Bad();
    unsigned v = 0;
    const auto* p = text.data() + pos;
    auto parsed = std::from_chars(p, p + 4, v, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != p + 4)
      Bad();
    pos += 4;
    return v;
  }

  // 合并合法的代理项对并转成 UTF-8，单个代理项不能存入用户路径。
  void Escape(string& out) {
    unsigned ch = Hex4();
    if (ch >= 0xd800 && ch <= 0xdbff) {
      if (text.substr(pos, 2) != "\\u")
        Bad();
      pos += 2;
      const unsigned low = Hex4();
      if (low < 0xdc00 || low > 0xdfff)
        Bad();
      ch = 0x10000 + ((ch - 0xd800) << 10) + (low - 0xdc00);
    } else if (ch >= 0xdc00 && ch <= 0xdfff)
      Bad();
    if (ch < 0x80) {
      out += char(ch);
      return;
    }
    const int n = ch < 0x800 ? 1 : ch < 0x10000 ? 2 : 3;
    out += char((n == 1 ? 0xc0 : n == 2 ? 0xe0 : 0xf0) | (ch >> (6 * n)));
    for (int i = n - 1; i >= 0; --i)
      out += char(0x80 | ((ch >> (6 * i)) & 63));
  }

  string Str() {
    Ws();
    if (Peek() != '"')
      Bad();
    ++pos;
    string out;
    while (pos < text.size()) {
      char c = text[pos++];
      if (c == '"')
        return out;
      if (c == '\\') {
        if (pos >= text.size())
          Bad();
        c = text[pos++];
        if (c == '"' || c == '\\' || c == '/')
          out += c;
        else if (c == 'u')
          Escape(out);
        else if (c == 'b')
          out += '\b';
        else if (c == 'f')
          out += '\f';
        else if (c == 'n')
          out += '\n';
        else if (c == 'r')
          out += '\r';
        else if (c == 't')
          out += '\t';
        else
          Bad();
      } else {
        if (static_cast<unsigned char>(c) < 0x20)
          Bad();
        out += c;
      }
    }
    Bad();
  }

  // 先按 JSON 语法确定数值边界，再无区域设置地解析，拒绝前导零和非有限值。
  double Number() {
    Ws();
    const char* begin = text.data() + pos;
    auto digits = [&] {
      const auto first = pos;
      while (Peek() >= '0' && Peek() <= '9')
        ++pos;
      if (first == pos)
        Bad();
    };
    if (Peek() == '-')
      ++pos;
    if (Peek() == '0')
      ++pos;
    else
      digits();
    if (Peek() == '.') {
      ++pos;
      digits();
    }
    if (Peek() == 'e' || Peek() == 'E') {
      ++pos;
      if (Peek() == '+' || Peek() == '-')
        ++pos;
      digits();
    }
    double v{};
    auto result = std::from_chars(begin, text.data() + pos, v);
    if (result.ec != std::errc{} || result.ptr != text.data() + pos ||
        !std::isfinite(v))
      Bad();
    return v;
  }

  bool Boolean() {
    Ws();
    if (text.substr(pos, 4) == "true") {
      pos += 4;
      return true;
    }
    if (text.substr(pos, 5) == "false") {
      pos += 5;
      return false;
    }
    Bad();
  }

  // 校验未知字段时同样限制递归层数，返回位置恰好位于值的末尾。
  void Skip(unsigned depth = 0) {
    if (depth > 64)
      Bad();
    Ws();
    if (Peek() == '"') {
      (void)Str();
      return;
    }
    if (Peek() == '{') {
      ++pos;
      if (Eat('}'))
        return;
      do {
        (void)Str();
        Need(':');
        Skip(depth + 1);
      } while (Eat(','));
      Need('}');
      return;
    }
    if (Peek() == '[') {
      ++pos;
      if (Eat(']'))
        return;
      do {
        Skip(depth + 1);
      } while (Eat(','));
      Need(']');
      return;
    }
    if (text.substr(pos, 4) == "null") {
      pos += 4;
      return;
    }
    if (text.substr(pos, 4) == "true" || text.substr(pos, 5) == "false") {
      (void)Boolean();
      return;
    }
    (void)Number();
  }

  static int Integer(double v, int lo, int hi) {
    if (v < std::numeric_limits<int>::min() ||
        v > std::numeric_limits<int>::max() || std::floor(v) != v)
      throw std::runtime_error("Preference integer out of range");
    int n = int(v);
    if (n < lo || n > hi)
      throw std::runtime_error("Preference value out of range");
    return n;
  }

  // 音量和背景遮暗共用闭区间，校验原始精度，避免越界值在转换为 float 时被舍入到端点。
  static float Real(double v) {
    if (v < 0 || v > 1 || !std::isfinite(v))
      throw std::runtime_error("Preference ratio out of range");
    return float(v);
  }
};

// JSON 编码只转义语法字符和控制字符，保留 UTF-8 文件名与阵容代号。
string Quote(string_view s) {
  string o = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\')
      o += '\\', o += char(c);
    else if (c < 0x20) {
      char b[7];
      std::snprintf(b, sizeof b, "\\u%04x", c);
      o += b;
    } else
      o += char(c);
  }
  return o + '"';
}

template <class T>
string Num(T v) {
  char chars[64];
  const auto r = std::to_chars(chars, chars + sizeof(chars), v);
  if (r.ec != std::errc{})
    throw std::runtime_error("Cannot format preference value");
  return string(chars, r.ptr);
}

// 固定长度列表不容许缺项或补项，防止损坏的文件错配后续槽位。
template <class T, size_t N, class Read>
void ReadSlots(Json& j, std::array<T, N>& values, Read read) {
  j.Need('[');
  for (size_t i = 0; i < N; ++i) {
    if (i)
      j.Need(',');
    values[i] = read(i);
  }
  j.Need(']');
}

// 六类音效编号的上限不同。当前设置、单曲和全曲预设共用相同校验。
HitSelection ReadSelection(Json& j) {
  HitSelection ids{};
  ReadSlots(j, ids, [&](size_t i) {
    return Json::Integer(j.Number(), 0, kHitCounts[i] - 1);
  });
  return ids;
}

// 键位、音效与阵容预设按原始槽位保存。持有的服装与饰品由 set 给出稳定顺序。
template <class Range, class EncodeValue>
string EncodeList(const Range& values, EncodeValue encode) {
  string s = "[";
  for (const auto& value : values) {
    if (s.size() > 1)
      s += ',';
    s += encode(value);
  }
  return s + "]";
}

template <class Range>
string Array(const Range& values) {
  return EncodeList(values, [](int value) { return Num(value); });
}

// JSON 的键固定为十进制 PV 编号。值由各设置项按自身类型编码。
template <class T, class EncodeValue>
string EncodeMap(const std::map<int, T>& values, EncodeValue encode) {
  string s = "{";
  size_t n = 0;
  for (const auto& [k, v] : values) {
    if (n++)
      s += ',';
    s += Quote(std::to_string(k)) + ":" + encode(v);
  }
  return s + "}";
}

string MapInt(const std::map<int, int>& values) {
  return EncodeMap(values, [](int value) { return Num(value); });
}

int PvKey(string_view key) {
  if (key.empty())
    throw std::runtime_error("Invalid PV preference key");
  int value = 0;
  auto r = std::from_chars(key.data(), key.data() + key.size(), value);
  if (r.ec != std::errc{} || r.ptr != key.data() + key.size() || value < 0 ||
      value > 999999)
    throw std::runtime_error("Invalid PV preference key");
  return value;
}

// 校验已知字段的取值范围；完整保留未知字段的键和值，避免旧版本保存时删除新版配置。
Preferences Parse(string_view input, string& extra) {
  if (input.starts_with("\xef\xbb\xbf"))
    input.remove_prefix(3);
  Json j{input};
  Preferences p = Preferences::Defaults();
  std::set<string> seen;
  j.Need('{');
  j.Ws();
  if (j.Peek() != '}')
    do {
      j.Ws();
      const auto begin = j.pos;
      string key = j.Str();
      j.Need(':');
      if (!seen.insert(key).second)
        j.Bad();
      if (key == "romPath" || key == "modsPath") {
        auto path = j.Str();
        if (path.find('\0') != string::npos)
          j.Bad();
        auto& target = key == "romPath" ? p.rom_path : p.mods_path;
        target = fs::path(std::u8string(path.begin(), path.end()));
      } else if (key == "modsEnabled")
        p.mods_enabled = j.Boolean();
      else if (key == "dlcEnabled")
        p.dlc_enabled = j.Boolean();
      else if (key == "pv")
        p.pv = Json::Integer(j.Number(), 0, 999999);
      else if (key == "level")
        p.level = Json::Integer(j.Number(), 0, 5);
      else if (key == "branch")
        p.branch = Json::Integer(j.Number(), 1, 2);
      else if (key == "autoBranch")
        p.auto_branch = j.Boolean();
      else if (key == "alternateTrack")
        p.alternate_track = Json::Integer(j.Number(), 0, 99);
      else if (key == "cast")
        p.cast = j.Str();
      else if (key == "menu") {
        p.menu = j.Str();
        if (p.menu != "rom" && p.menu != "imgui")
          throw std::runtime_error("Invalid menu preference");
      } else if (key == "menuLanguage") {
        p.menu_language = MenuLanguageCode(j.Str());
        if (p.menu_language.empty())
          throw std::runtime_error("Invalid menu language preference");
      } else if (key == "view") {
        p.view = j.Str();
        if (p.view != "grid" && p.view != "list")
          throw std::runtime_error("Invalid view preference");
      } else if (key == "style") {
        p.style = j.Str();
        if (p.style != "mm" && p.style != "ft")
          throw std::runtime_error("Invalid style preference");
      } else if (key == "theme")
        p.theme = Json::Integer(j.Number(), 0, 2);
      else if (key == "selectorTheme")
        p.selector_theme = Json::Integer(j.Number(), -1, 2);
      else if (key == "playMode")
        p.play_mode = Json::Integer(j.Number(), 0, 2);
      else if (key == "noFail")
        p.no_fail = j.Boolean();
      else if (key == "autoPreview")
        p.auto_preview = j.Boolean();
      else if (key == "autoSave")
        p.system.auto_save = j.Boolean();
      else if (key == "audioDevice")
        p.system.audio_device = j.Str();
      else if (key == "displayIndex")
        p.system.window.display = Json::Integer(j.Number(), -1, 255);
      else if (key == "windowMode")
        p.system.window.mode = Json::Integer(j.Number(), 0, 2);
      else if (key == "windowWidth")
        p.system.window.width = Json::Integer(j.Number(), 0, 16384);
      else if (key == "windowHeight")
        p.system.window.height = Json::Integer(j.Number(), 0, 16384);
      else if (key == "renderPercent")
        p.system.quality.percent = Json::Integer(j.Number(), 50, 100);
      else if (key == "shadowQuality")
        p.system.quality.shadow = Json::Integer(j.Number(), 0, 4);
      else if (key == "reflectionQuality")
        p.system.quality.reflection = Json::Integer(j.Number(), 0, 4);
      else if (key == "aa")
        p.aa = Json::Integer(j.Number(), 0, 2);
      else if (key == "scale")
        p.scale = Json::Integer(j.Number(), 0, 2);
      else if (key == "msaa") {
        p.msaa = Json::Integer(j.Number(), 0, 4);
        if (p.msaa != 0 && p.msaa != 2 && p.msaa != 4)
          throw std::runtime_error("Invalid MSAA preference");
      } else if (key == "offset")
        // 旧版允许 ±200 ms。合法旧值按新版范围迁移，避免整份偏好失效。
        p.offset = ClampTimingMs(Json::Integer(j.Number(), -200, 200));
      else if (key == "rhythmAssist")
        p.rhythm_display.assist = j.Boolean();
      else if (key == "lyrics")
        p.rhythm_display.lyrics = j.Boolean();
      else if (key == "hitSounds")
        p.rhythm_display.hit_sounds = j.Boolean();
      else if (key == "clearMarks")
        p.rhythm_display.clear_marks = Json::Integer(j.Number(), 0, 2);
      else if (key == "rhythmIcons")
        p.rhythm_display.rhythm_icons = Json::Integer(j.Number(), 0, 12);
      else if (key == "controllerVibration")
        p.rhythm_display.vibration = j.Boolean();
      else if (key == "arcadeController")
        p.rhythm_display.arcade_controller = j.Boolean();
      else if (key == "arcadeOffsetMs")
        p.rhythm_display.arcade_offset =
            ClampTimingMs(Json::Integer(j.Number(), -200, 200));
      else if (key == "singOnMiss")
        p.rhythm_display.sing_on_miss = j.Boolean();
      else if (key == "hitSelection")
        p.rhythm_display.hit_selection = ReadSelection(j);
      else if (key == "customScope")
        p.custom_scope = Json::Integer(j.Number(), 0, 3);
      else if (key == "customVp")
        p.custom_vp = Json::Integer(j.Number(), 0, 9999999);
      else if (key == "castPresets")
        ReadSlots(j, p.cast_presets, [&](size_t) { return j.Str(); });
      else if (key == "hitPresets")
        ReadSlots(j, p.hit_presets, [&](size_t) { return ReadSelection(j); });
      else if (key == "ownedModules" || key == "ownedItems") {
        auto& owned = key == "ownedModules" ? p.owned_modules : p.owned_items;
        j.Need('[');
        if (!j.Eat(']')) {
          do {
            if (!owned.insert(Json::Integer(j.Number(), 0, 65535)).second)
              j.Bad();
          } while (j.Eat(','));
          j.Need(']');
        }
      } else if (key == "rhythmModifier")
        p.rhythm_display.modifier = Json::Integer(j.Number(), 0, 3);
      else if (key == "rhythmDim")
        p.rhythm_display.dim = Json::Real(j.Number());
      else if (key == "musicVolume")
        p.music_volume = Json::Real(j.Number());
      else if (key == "sfxVolume")
        p.sfx_volume = Json::Real(j.Number());
      else if (key == "voiceVolume")
        p.voice_volume = Json::Real(j.Number());
      else if (key == "stageVolume")
        p.stage_volume = Json::Real(j.Number());
      else if (key == "keys" || key == "buttons") {
        j.Need('[');
        std::vector<int> values;
        if (!j.Eat(']')) {
          do {
            if (values.size() >= p.keys.size())
              j.Bad();
            values.push_back(Json::Integer(j.Number(), 0, 0x7fffffff));
          } while (j.Eat(','));
          j.Need(']');
        }
        // 旧版只写前 16 项。保留原槽位顺序，仅将新增的组合键留空。
        auto& bindings = key == "keys" ? p.keys : p.buttons;
        if (values.size() != 16 && values.size() != bindings.size())
          throw std::runtime_error("Invalid " + key + " mapping length");
        bindings.fill(0);
        std::copy(values.begin(), values.end(), bindings.begin());
      } else if (key == "playlist" || key == "favorites") {
        j.Need('[');
        // 只校验编号和容量，曲库尚未挂载，不能在此处丢弃暂不可用的 DLC 曲目。
        auto& values = key == "playlist" ? p.playlist : p.favorites;
        if (!j.Eat(']')) {
          do {
            if (values.size() >= 10000)
              j.Bad();
            values.push_back(Json::Integer(j.Number(), 0, 999999));
          } while (j.Eat(','));
          j.Need(']');
        }
      } else if (key == "castByPv" || key == "trackByPv" || key == "hitsByPv" ||
                 key == "startedCharts" || key == "offsetsByPv") {
        j.Need('{');
        j.Ws();
        if (j.Peek() != '}')
          do {
            int id = PvKey(j.Str());
            j.Need(':');
            if (key == "castByPv") {
              if (!p.cast_by_pv.emplace(id, j.Str()).second)
                j.Bad();
            } else if (key == "hitsByPv") {
              if (!p.hits_by_pv.emplace(id, ReadSelection(j)).second)
                j.Bad();
            } else if (key == "offsetsByPv") {
              int ms =
                  Json::Integer(j.Number(), -kTimingLimitMs, kTimingLimitMs);
              if (!p.offsets_by_pv.emplace(id, ms).second)
                j.Bad();
            } else if (key == "startedCharts") {
              if (!p.started_charts
                       .emplace(id, Json::Integer(j.Number(), 0, 63))
                       .second)
                j.Bad();
            } else if (!p.track_by_pv
                            .emplace(id, Json::Integer(j.Number(), 0, 99))
                            .second)
              j.Bad();
          } while (j.Eat(','));
        j.Need('}');
      } else {
        j.Skip();
        if (!extra.empty())
          extra += ",\n";
        extra += "  ";
        extra.append(input.substr(begin, j.pos - begin));
      }
    } while (j.Eat(','));
  j.Need('}');
  j.Ws();
  if (j.pos != j.text.size())
    j.Bad();
  // 先核对重复 PV，再删除无偏移的占位项。缺席和显式零值语义相同。
  std::erase_if(p.offsets_by_pv, [](const auto& item) { return !item.second; });
  p.writable = true;
  return p;
}

// 序列化前复查内存中的值，防止错误设置替换当前可用的偏好文件。
string Encode(const Preferences& p, string_view extra) {
  auto integer = [&](int value, int lo, int hi, const char* name) {
    if (value < lo || value > hi)
      throw std::runtime_error(string("Invalid ") + name + " preference");
  };
  integer(p.pv, 0, 999999, "PV");
  integer(p.level, 0, 5, "level");
  integer(p.branch, 1, 2, "branch");
  integer(p.alternate_track, 0, 99, "track");
  if (p.menu != "rom" && p.menu != "imgui")
    throw std::runtime_error("Invalid menu preference");
  if (p.view != "grid" && p.view != "list")
    throw std::runtime_error("Invalid view preference");
  if (p.style != "mm" && p.style != "ft")
    throw std::runtime_error("Invalid style preference");
  integer(p.theme, 0, 2, "theme");
  integer(p.selector_theme, -1, 2, "selector theme");
  if (p.menu_language.empty() ||
      MenuLanguageCode(p.menu_language) != p.menu_language)
    throw std::runtime_error("Invalid menu language preference");
  integer(p.play_mode, 0, 2, "play mode");
  integer(p.system.window.display, -1, 255, "display");
  integer(p.system.window.mode, 0, 2, "window mode");
  integer(p.system.window.width, 0, 16384, "window width");
  integer(p.system.window.height, 0, 16384, "window height");
  integer(p.system.quality.percent, 50, 100, "render scale");
  integer(p.system.quality.shadow, 0, 4, "shadow quality");
  integer(p.system.quality.reflection, 0, 4, "reflection quality");
  integer(p.aa, 0, 2, "AA");
  integer(p.scale, 0, 2, "scale");
  if (p.msaa != 0 && p.msaa != 2 && p.msaa != 4)
    throw std::runtime_error("Invalid MSAA preference");
  integer(p.offset, -kTimingLimitMs, kTimingLimitMs, "offset");
  for (const auto& [id, ms] : p.offsets_by_pv) {
    integer(id, 0, 999999, "PV");
    integer(ms, -kTimingLimitMs, kTimingLimitMs, "offsetsByPv");
  }
  integer(p.rhythm_display.modifier, 0, 3, "rhythmModifier");
  integer(p.rhythm_display.clear_marks, 0, 2, "clearMarks");
  integer(p.rhythm_display.rhythm_icons, 0, 12, "rhythmIcons");
  integer(p.rhythm_display.arcade_offset, -kTimingLimitMs, kTimingLimitMs,
          "arcadeOffsetMs");
  integer(p.custom_scope, 0, 3, "customScope");
  integer(p.custom_vp, 0, 9999999, "customVp");
  for (int id : p.owned_modules)
    integer(id, 0, 65535, "ownedModules");
  for (int id : p.owned_items)
    integer(id, 0, 65535, "ownedItems");
  const auto check_hits = [&](const HitSelection& hits) {
    for (size_t i = 0; i < kHitCounts.size(); ++i)
      integer(hits[i], 0, kHitCounts[i] - 1, "hitSelection");
  };
  check_hits(p.rhythm_display.hit_selection);
  for (const auto& hits : p.hit_presets)
    check_hits(hits);
  for (const auto& [id, hits] : p.hits_by_pv) {
    integer(id, 0, 999999, "PV");
    check_hits(hits);
  }
  if (!(p.rhythm_display.dim >= 0.f && p.rhythm_display.dim <= 1.f))
    throw std::runtime_error("Invalid rhythmDim preference");
  for (int key : p.keys)
    if (key < 0)
      throw std::runtime_error("Invalid keyboard preference");
  for (int button : p.buttons)
    if (button < 0)
      throw std::runtime_error("Invalid controller preference");
  for (const auto& value :
       {p.music_volume, p.sfx_volume, p.voice_volume, p.stage_volume})
    if (!std::isfinite(value) || value < 0 || value > 1)
      throw std::runtime_error("Invalid volume preference");
  for (const auto& [id, cast] : p.cast_by_pv) {
    integer(id, 0, 999999, "PV");
    (void)cast;
  }
  for (const auto& [id, mask] : p.started_charts) {
    integer(id, 0, 999999, "PV");
    integer(mask, 0, 63, "started charts");
  }
  for (const auto& [id, track] : p.track_by_pv) {
    integer(id, 0, 999999, "PV");
    integer(track, 0, 99, "track");
  }
  auto check_songs = [&](const std::vector<int>& ids, const char* name) {
    if (ids.size() > 10000)
      throw std::runtime_error(string(name) + " list too large");
    for (int id : ids)
      integer(id, 0, 999999, name);
  };
  check_songs(p.playlist, "playlist PV");
  check_songs(p.favorites, "favorite PV");
  string s = "{\n";
  auto add = [&](string_view k, string v, bool last = false) {
    s += "  " + Quote(k) + ":" + v + (last ? "\n" : ",\n");
  };
  auto add_path = [&](string_view key, const fs::path& value) {
    const auto path = value.u8string();
    if (path.find(u8'\0') != std::u8string::npos)
      throw std::runtime_error("Invalid path in " + string(key));
    add(key,
        Quote(string(reinterpret_cast<const char*>(path.data()), path.size())));
  };
  add_path("romPath", p.rom_path);
  add_path("modsPath", p.mods_path);
  add("modsEnabled", p.mods_enabled ? "true" : "false");
  add("dlcEnabled", p.dlc_enabled ? "true" : "false");
  add("pv", Num(p.pv));
  add("level", Num(p.level));
  add("branch", Num(p.branch));
  add("autoBranch", p.auto_branch ? "true" : "false");
  add("alternateTrack", Num(p.alternate_track));
  add("cast", Quote(p.cast));
  add("menu", Quote(p.menu));
  add("view", Quote(p.view));
  add("style", Quote(p.style));
  add("theme", Num(p.theme));
  add("playMode", Num(p.play_mode));
  add("noFail", p.no_fail ? "true" : "false");
  add("autoPreview", p.auto_preview ? "true" : "false");
  add("autoSave", p.system.auto_save ? "true" : "false");
  add("audioDevice", Quote(p.system.audio_device));
  add("displayIndex", Num(p.system.window.display));
  add("windowMode", Num(p.system.window.mode));
  add("windowWidth", Num(p.system.window.width));
  add("windowHeight", Num(p.system.window.height));
  add("renderPercent", Num(p.system.quality.percent));
  add("shadowQuality", Num(p.system.quality.shadow));
  add("reflectionQuality", Num(p.system.quality.reflection));
  add("aa", Num(p.aa));
  add("scale", Num(p.scale));
  add("msaa", Num(p.msaa));
  add("offset", Num(p.offset));
  add("offsetsByPv", MapInt(p.offsets_by_pv));
  add("rhythmAssist", p.rhythm_display.assist ? "true" : "false");
  add("lyrics", p.rhythm_display.lyrics ? "true" : "false");
  add("hitSounds", p.rhythm_display.hit_sounds ? "true" : "false");
  add("clearMarks", std::to_string(p.rhythm_display.clear_marks));
  add("rhythmIcons", std::to_string(p.rhythm_display.rhythm_icons));
  add("controllerVibration", p.rhythm_display.vibration ? "true" : "false");
  add("arcadeController",
      p.rhythm_display.arcade_controller ? "true" : "false");
  add("arcadeOffsetMs", Num(p.rhythm_display.arcade_offset));
  add("singOnMiss", p.rhythm_display.sing_on_miss ? "true" : "false");
  add("hitSelection", Array(p.rhythm_display.hit_selection));
  add("rhythmDim", Num(p.rhythm_display.dim));
  add("rhythmModifier", std::to_string(p.rhythm_display.modifier));
  add("selectorTheme", Num(p.selector_theme));
  add("menuLanguage", Quote(p.menu_language));
  add("musicVolume", Num(p.music_volume));
  add("sfxVolume", Num(p.sfx_volume));
  add("voiceVolume", Num(p.voice_volume));
  add("stageVolume", Num(p.stage_volume));
  add("keys", Array(p.keys));
  add("buttons", Array(p.buttons));
  add("playlist", Array(p.playlist));
  add("favorites", Array(p.favorites));
  add("startedCharts", MapInt(p.started_charts));
  add("customScope", Num(p.custom_scope));
  add("customVp", Num(p.custom_vp));
  add("ownedModules", Array(p.owned_modules));
  add("ownedItems", Array(p.owned_items));
  add("castPresets", EncodeList(p.cast_presets, Quote));
  const auto encode_hits = [](const HitSelection& hits) { return Array(hits); };
  add("hitPresets", EncodeList(p.hit_presets, encode_hits));
  add("hitsByPv", EncodeMap(p.hits_by_pv, encode_hits));
  add("castByPv", EncodeMap(p.cast_by_pv, Quote));
  add("trackByPv", MapInt(p.track_by_pv), extra.empty());
  if (!extra.empty()) {
    s += extra;
    s += '\n';
  }
  s += '}';
  if (s.size() > kMaxBytes)
    throw std::runtime_error("Preferences too large");
  return s;
}

struct Temp {
  fs::path path;
  std::FILE* f{};
  bool done{};

  explicit Temp(const fs::path& dst) {
    // 独占新建，旧实例遗留的临时文件不应阻止保存或被当前实例删除。
    static std::atomic<unsigned> serial{};
#ifdef _WIN32
    const auto pid = GetCurrentProcessId();
#else
    const auto pid = getpid();
#endif
    for (int attempt = 0; attempt < 16; ++attempt) {
      path = dst;
      path += "." + Num(pid) + "." + Num(serial.fetch_add(1)) + ".tmp";
#ifdef _WIN32
      f = _wfopen(path.c_str(), L"wbx");
#else
      f = std::fopen(path.c_str(), "wbx");
#endif
      if (f || errno != EEXIST)
        break;
    }
    if (!f)
      throw std::runtime_error("Cannot create preferences temporary file");
  }

  Temp(const Temp&) = delete;
  Temp& operator=(const Temp&) = delete;

  // 只清理自己成功创建且尚未提交的临时文件。
  ~Temp() {
    if (f)
      std::fclose(f);
    if (!done) {
      std::error_code e;
      fs::remove(path, e);
    }
  }

  // 写入、刷新和关闭全部成功后才原子替换原文件，失败时原文件保持可用。
  void Commit(const fs::path& dst, string_view bytes) {
    if (std::fwrite(bytes.data(), 1, bytes.size(), f) != bytes.size() ||
        std::fflush(f) != 0)
      throw std::runtime_error("Cannot write preferences");
#ifdef _WIN32
    if (_commit(_fileno(f)) != 0)
      throw std::runtime_error("Cannot flush preferences");
#else
    if (fsync(fileno(f)) != 0)
      throw std::runtime_error("Cannot flush preferences");
#endif
    if (std::fclose(std::exchange(f, nullptr)) != 0)
      throw std::runtime_error("Cannot close preferences");
#ifdef _WIN32
    if (!MoveFileExW(path.c_str(), dst.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
      throw std::runtime_error("Cannot replace preferences");
#else
    fs::rename(path, dst);
#endif
    done = true;
  }
};

// 读取与保存前的版本检查共用同一套文件约束。空 optional 表示文件确实不存在。
std::optional<string> ReadPayload(const fs::path& file) {
  std::error_code ec;
  const auto status = fs::symlink_status(file, ec);
  if (ec == std::errc::no_such_file_or_directory ||
      (!ec && status.type() == fs::file_type::not_found))
    return {};
  if (ec)
    throw std::runtime_error(ec.message());
  if (!fs::is_regular_file(status))
    throw std::runtime_error("Preferences path is not a regular file");
  std::ifstream in(file, std::ios::binary | std::ios::ate);
  if (!in)
    throw std::runtime_error("Cannot open preferences file");
  const std::streamoff n = in.tellg();
  if (n < 0 || n > static_cast<std::streamoff>(kMaxBytes))
    throw std::runtime_error("Preferences file too large");
  string bytes(size_t(n), '\0');
  if (!in.seekg(0).read(bytes.data(), n))
    throw std::runtime_error("Incomplete preferences file");
  return bytes;
}

// 串行化本程序的“读取当前版本、核对、替换”过程。正在写入的另一实例不会阻塞界面。
class WriteLease {
#ifdef _WIN32
  HANDLE handle_{INVALID_HANDLE_VALUE};
#else
  int descriptor_{-1};
#endif
 public:
  // Windows 独占新建一次性的占位文件，句柄在进程退出时也会自动清理。绝不接管已有的同名文件。
  explicit WriteLease(const fs::path& destination) {
#ifdef _WIN32
    auto marker = destination;
    marker += L".saving";
    handle_ = CreateFileW(
        marker.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
      const auto reason = GetLastError();
      if (reason == ERROR_FILE_EXISTS || reason == ERROR_SHARING_VIOLATION)
        throw std::runtime_error(
            "Preferences are being saved by another session");
      throw std::runtime_error("Cannot lock preferences, Windows error " +
                               Num(reason));
    }
#else
    // 对目录加非阻塞建议锁，避免替换文件后将锁留在旧 inode 上。
    descriptor_ = ::open(destination.parent_path().c_str(),
                         O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor_ < 0)
      throw std::runtime_error("Cannot lock preferences directory");
    if (flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
      ::close(descriptor_);
      throw std::runtime_error(
          "Preferences are being saved by another session");
    }
#endif
  }

  WriteLease(const WriteLease&) = delete;
  WriteLease& operator=(const WriteLease&) = delete;

  ~WriteLease() {
#ifdef _WIN32
    CloseHandle(handle_);
#else
    ::close(descriptor_);
#endif
  }
};
}  // namespace

// 不存在的原文件与空文件不同。快照保留实际字节，外部编辑即使未更改文件大小也可识别。
struct Preferences::Source {
  fs::path file;
  std::optional<string> bytes;
  string extra;
};

Preferences Preferences::Defaults() {
  return {};
}

Preferences Preferences::Load(const fs::path& file, bool check) {
  Preferences p = Defaults();
  try {
    if (file.empty())
      throw std::runtime_error("Empty preferences path");
    auto original = std::make_shared<Source>();
    original->file = fs::absolute(file).lexically_normal();
    original->bytes = ReadPayload(original->file);
    if (original->bytes) {
      ValidateUtf8(*original->bytes);
      p = Parse(*original->bytes, original->extra);
    }
    p.source_ = std::move(original);
    p.writable = !check;
  } catch (const std::exception& e) {
    p = Defaults();
    p.error = e.what();
    p.writable = false;
  }
  return p;
}

bool Preferences::HasFile() const {
  return source_ && source_->bytes.has_value();
}

bool Preferences::Save(const fs::path& file, bool check) const {
  if (check || !writable)
    return false;
  try {
    if (file.empty())
      throw std::runtime_error("Empty preferences path");
    auto next = std::make_shared<Source>();
    next->file = fs::absolute(file).lexically_normal();
    if (source_)
      next->extra = source_->extra;
    next->bytes = Encode(*this, next->extra);
    ValidateUtf8(*next->bytes);
    const bool same_path = source_ && source_->file == next->file;
    // 进入和退出播放会连续保存相同配置，内容未变化时只读核对，跳过昂贵的系统刷盘。
    std::optional<WriteLease> lease;
    if (!same_path || source_->bytes != next->bytes) {
      fs::create_directories(next->file.parent_path());
      lease.emplace(next->file);
    }
    const auto current = ReadPayload(next->file);
    if (current != next->bytes) {
      if (same_path && current != source_->bytes)
        throw std::runtime_error(
            "Preferences changed in another session, kept the file on disk");
      Temp temp(next->file);
      temp.Commit(next->file, *next->bytes);
    }
    source_ = std::move(next);
    error.clear();
    return true;
  } catch (const std::exception& ex) {
    error = ex.what();
    return false;
  }
}
}  // namespace anydiva
