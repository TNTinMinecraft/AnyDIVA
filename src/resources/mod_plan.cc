#include "resources/mod_plan.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <variant>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "resources/mod_lyrics.h"

namespace anydiva {
namespace {

namespace fs = std::filesystem;
using std::runtime_error;
using std::string;
using std::string_view;
using Names = std::vector<string>;
using Value = std::variant<std::monostate, bool, string, Names>;
using Entries = std::vector<std::pair<Names, Value>>;

// 在读取路径和本地化文本前统一检查原始 UTF-8，包括可能出现在注释内的截断字节。
bool ValidUtf8(string_view bytes) {
  while (!bytes.empty()) {
    const unsigned char lead = bytes.front();
    bytes.remove_prefix(1);
    if (lead < 128)
      continue;
    if (lead < 0xc2 || lead > 0xf4)
      return false;
    const std::size_t count = lead < 0xe0 ? 1 : (lead < 0xf0 ? 2 : 3);
    if (bytes.size() < count)
      return false;
    unsigned code = lead & (0x3f >> count);
    for (unsigned char byte : bytes.substr(0, count)) {
      if ((byte & 0xc0) != 0x80)
        return false;
      code = (code << 6) | (byte & 0x3f);
    }
    if ((count == 2 && code < 0x800) || (count == 3 && code < 0x10000) ||
        (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff)
      return false;
    bytes.remove_prefix(count);
  }
  return true;
}

// TOML 支持 \u 和 \U 两种标量转义，拒绝孤立代理项。
void AppendScalar(std::uint32_t code, string& out) {
  if (code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
    throw runtime_error("Invalid Unicode scalar");
  if (code < 0x80) {
    out += static_cast<char>(code);
    return;
  }
  const int count = code < 0x800 ? 1 : (code < 0x10000 ? 2 : 3);
  const unsigned prefix = count == 1 ? 0xc0 : (count == 2 ? 0xe0 : 0xf0);
  out += static_cast<char>(prefix | (code >> (6 * count)));
  for (int i = count - 1; i >= 0; --i)
    out += static_cast<char>(0x80 | ((code >> (6 * i)) & 63));
}

// DML 使用的 TOML 子集。整份文件通过语法检查后才发布，错误信息不包含表内文本。
// 支持节、点键、基本字符串、字面字符串、十进制数、布尔值和可换行的一维数组。
class TomlReader {
 public:
  explicit TomlReader(string_view text) : text_(text) {}

  Entries Parse() {
    Validate();
    Entries result;
    Names section;
    std::set<Names> sections;
    std::set<Names> fields;
    SkipLines();
    while (!text_.empty()) {
      if (Take('[')) {
        section = Keys({});
        if (!Take(']') || !sections.insert(section).second)
          Fail();
      } else {
        auto path = Keys(section);
        if (!Take('=') || !fields.insert(path).second)
          Fail();
        Spaces();
        result.emplace_back(std::move(path), ParseValue());
      }
      Spaces();
      if (!text_.empty() && !At('#') && !At('\n') && !At('\r'))
        Fail();
      SkipLines();
    }
    return result;
  }

  // 仅歌词文件允许此内联表数组，不扩大模组配置中其他字段的语法。
  std::vector<mod_lyrics::Entry> ParseLyrics() {
    Validate();
    SkipLines();
    if (Keys({}) != Names{"lyrics"} || !Take('='))
      Fail();
    Spaces();
    if (!Take('['))
      Fail();
    std::vector<mod_lyrics::Entry> result;
    SkipLines();
    while (!Take(']')) {
      if (result.size() >= 16384)
        Fail();
      auto entry = LyricRow();
      if (!result.empty() && result.back().nanoseconds > entry.nanoseconds)
        Fail();
      result.push_back(std::move(entry));
      SkipLines();
      if (!At(']') && !Take(','))
        Fail();
      SkipLines();
    }
    SkipLines();
    if (!text_.empty())
      Fail();
    return result;
  }

 private:
  void Validate() {
    if (text_.starts_with("\xef\xbb\xbf"))
      text_.remove_prefix(3);
    if (text_.find('\0') != string_view::npos || !ValidUtf8(text_))
      Fail();
  }

  [[noreturn]] void Fail() const {
    throw runtime_error("Invalid or unsupported TOML at line " +
                        std::to_string(line_));
  }

  bool At(char c) const { return !text_.empty() && text_.front() == c; }

  bool Take(char c) {
    if (!At(c))
      return false;
    text_.remove_prefix(1);
    return true;
  }

  void Spaces() {
    while (Take(' ') || Take('\t')) {
    }
  }

  // 只在语句间和数组内部跳过换行，其他地方换行必须由调用方消费。
  void SkipLines() {
    for (;;) {
      Spaces();
      if (Take('#'))
        text_.remove_prefix(
            std::min(text_.size(), text_.find_first_of("\r\n")));
      if (Take('\r') && !At('\n'))
        Fail();
      if (!Take('\n'))
        return;
      ++line_;
    }
  }

  // UTF-8 原文透传，仅双引号内展开转义，单引号可直接表示 Windows 路径。
  string Quoted() {
    const char quote = text_.front();
    text_.remove_prefix(1);
    string value;
    while (!text_.empty()) {
      if (Take(quote))
        return value;
      if (quote == '"' && Take('\\')) {
        if (text_.empty())
          Fail();
        const char escape = text_.front();
        text_.remove_prefix(1);
        if (escape == 'u' || escape == 'U') {
          const std::size_t n = escape == 'u' ? 4 : 8;
          if (text_.size() < n)
            Fail();
          std::uint32_t code = 0;
          const auto end = text_.data() + n;
          const auto hex = std::from_chars(text_.data(), end, code, 16);
          if (hex.ec != std::errc{} || hex.ptr != end)
            Fail();
          AppendScalar(code, value);
          text_.remove_prefix(n);
        } else {
          const auto pos = string_view("\"\\btnfr").find(escape);
          if (pos == string_view::npos)
            Fail();
          value += "\"\\\b\t\n\f\r"[pos];
        }
      } else {
        const unsigned char c = text_.front();
        if ((c < 32 && c != '\t') || c == 127)
          Fail();
        value += text_.front();
        text_.remove_prefix(1);
      }
    }
    Fail();
  }

  // 按分段保留键，避免把带点的引号键误识别为层级。
  Names Keys(Names keys) {
    do {
      Spaces();
      if (keys.size() >= 32)
        Fail();
      if (At('"') || At('\'')) {
        keys.push_back(Quoted());
      } else {
        const auto name = text_.substr(
            0,
            text_.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"));
        if (name.empty())
          Fail();
        keys.emplace_back(name);
        text_.remove_prefix(name.size());
      }
      Spaces();
    } while (Take('.'));
    return keys;
  }

  // 非字符串元数据只校验语法，禁止将数字或布尔值隐式转换成路径。
  Value Scalar() {
    if (At('"') || At('\''))
      return Quoted();
    auto token = text_.substr(0, text_.find_first_of(" \t\r\n,]#"));
    text_.remove_prefix(token.size());
    if (token == "true" || token == "false")
      return token == "true";
    if (token.starts_with('+')) {
      token.remove_prefix(1);
      if (token.starts_with('-'))
        Fail();
    }
    const auto digits = token.starts_with('-') ? token.substr(1) : token;
    if (digits.empty() ||
        digits.find_first_not_of("0123456789") != digits.npos ||
        (digits.size() > 1 && digits.front() == '0'))
      Fail();
    return {};
  }

  Value ParseValue() {
    if (!Take('['))
      return Scalar();
    Names array;
    SkipLines();
    while (!Take(']')) {
      auto item = Scalar();
      if (auto* name = std::get_if<string>(&item); name && !name->empty())
        array.push_back(std::move(*name));
      SkipLines();
      if (!At(']') && !Take(','))
        Fail();
      SkipLines();
    }
    return array;
  }

  // TOML 本地时刻 HH:MM:SS[.fffffffff]。全程以整数累积，禁止符号、越界和时区。
  std::int64_t TimeOfDay() {
    auto pair = [&](int limit) {
      if (text_.size() < 2 || text_[0] < '0' || text_[0] > '9' ||
          text_[1] < '0' || text_[1] > '9')
        Fail();
      const int n = 10 * (text_[0] - '0') + text_[1] - '0';
      if (n >= limit)
        Fail();
      text_.remove_prefix(2);
      return n;
    };
    const auto h = pair(24);
    if (!Take(':'))
      Fail();
    const auto m = pair(60);
    if (!Take(':'))
      Fail();
    const auto s = pair(60);
    std::int64_t result = ((h * 60 + m) * 60 + s) * 1000000000LL;
    if (Take('.')) {
      int unit = 100000000;
      while (unit && !text_.empty() && text_[0] >= '0' && text_[0] <= '9') {
        result += (text_[0] - '0') * unit;
        unit /= 10;
        text_.remove_prefix(1);
      }
      if (unit == 100000000)
        Fail();
    }
    return result;
  }

  // 每条记录恰有两个键。空文本保留为显式清屏，字符串与其他 TOML 表共用解码器。
  mod_lyrics::Entry LyricRow() {
    if (!Take('{'))
      Fail();
    mod_lyrics::Entry entry{};
    bool has_time = false, has_text = false;
    for (int i = 0; i < 2; ++i) {
      if (i && !Take(','))
        Fail();
      const auto key = Keys({});
      if (!Take('='))
        Fail();
      Spaces();
      if (key == Names{"time"} && !has_time) {
        entry.nanoseconds = TimeOfDay();
        has_time = true;
      } else if (key == Names{"text"} && !has_text && (At('"') || At('\''))) {
        entry.text = Quoted();
        has_text = true;
      } else {
        Fail();
      }
      Spaces();
    }
    if (!Take('}'))
      Fail();
    return entry;
  }

  string_view text_;
  int line_ = 1;
};

// 防止路径中的任一级目录、最终配置或字符串文件经链接、目录联接点转出。
void RejectRedirect(const fs::path& path) {
#ifdef _WIN32
  const auto flags = GetFileAttributesW(path.c_str());
  if (flags == INVALID_FILE_ATTRIBUTES) {
    const auto code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
      return;
    throw runtime_error("Cannot inspect path");
  }
  if (flags & FILE_ATTRIBUTE_REPARSE_POINT)
#else
  if (fs::is_symlink(fs::symlink_status(path)))
#endif
    throw runtime_error("Linked paths are not supported");
}

// 用户直接指定的目录是独立信任边界，配置项不能变更该边界。
fs::path BasePath(const fs::path& path) {
  auto absolute = fs::absolute(path).lexically_normal();
  auto current = absolute.root_path();
  for (const auto& part : absolute.relative_path()) {
    current /= part;
    RejectRedirect(current);
  }
  return absolute;
}

// 在所有后端按 Windows 文件名校验，包含设备名、数据流和尾点别名。
bool ValidComponent(string_view name) {
  if (name.empty() || name.back() == '.' || name.back() == ' ' ||
      name.find_first_of("<>:\"|?*") != name.npos ||
      std::any_of(name.begin(), name.end(),
                  [](unsigned char c) { return c < 32; }))
    return false;
  string stem(name.substr(0, name.find('.')));
  while (!stem.empty() && stem.back() == ' ')
    stem.pop_back();
  for (char& c : stem)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
      stem == "CONIN$" || stem == "CONOUT$")
    return false;
  if (stem.starts_with("COM") || stem.starts_with("LPT")) {
    auto n = string_view(stem).substr(3);
    if ((n.size() == 1 && n[0] >= '0' && n[0] <= '9') || n == "¹" || n == "²" ||
        n == "³")
      return false;
  }
  return true;
}

// 先检查每个原始分量再拼接，不能让规范化提前消掉父目录标记。
fs::path Child(fs::path parent, string_view name) {
  if (name.empty() || name.front() == '/' || name.front() == '\\')
    throw runtime_error("Expected a relative mod path");
  while (!name.empty()) {
    const auto part = name.substr(0, name.find_first_of("/\\"));
    name.remove_prefix(std::min(name.size(), part.size() + 1));
    if (part.empty() || part == ".")
      continue;
    if (!ValidComponent(part))
      throw runtime_error("Unsafe mod path");
    parent /= std::u8string(part.begin(), part.end());
    RejectRedirect(parent);
  }
  return parent;
}

// 缺表与坏表分开报告，限制读取量，且不对管道或设备执行阻塞读取。
std::optional<string> ReadConfig(const fs::path& directory, string_view file) {
  const auto path = Child(directory, file);
  if (!fs::exists(path))
    return {};
  if (!fs::is_regular_file(path))
    throw runtime_error("Not a regular file");
  const auto size = fs::file_size(path);
  if (size > 2 * 1024 * 1024)
    throw runtime_error("Configuration exceeds 2 MiB");
  std::ifstream input(path, std::ios::binary);
  string bytes(static_cast<std::size_t>(size), '\0');
  if (!input.read(bytes.data(), static_cast<std::streamsize>(size)))
    throw runtime_error("Cannot read configuration");
  return bytes;
}

// 目录边界及文件类型已统一校验，缺失配置仍与损坏配置分开处理。
std::optional<Entries> ReadTable(const fs::path& directory, string_view file) {
  const auto bytes = ReadConfig(directory, file);
  if (!bytes)
    return {};
  return TomlReader(*bytes).Parse();
}

// 只接受根级、类型相符的 DML 字段，不执行任何插件。
template <typename T>
T Setting(const Entries& entries, string_view name, T fallback = {}) {
  for (const auto& [path, value] : entries)
    if (path.size() == 1 && path.front() == name)
      if (const auto* item = std::get_if<T>(&value))
        return *item;
  return fallback;
}

// 只用声明定位组件同目录的 INI。即使模组重命名或没有 rom 子目录，
// 也与其余模组共用一份配置优先级。DLL 不会作为资产打开或执行。
std::optional<CameraSettings> CameraConfig(const fs::path& mod,
                                           const Entries& settings) {
  for (const auto& entry : Setting<Names>(settings, "dll")) {
    auto name = entry.substr(entry.find_last_of("/\\") + 1);
    for (char& c : name)
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    if (name != "camerasettermm+.dll")
      continue;
    const auto component = Child(mod, entry);
    const auto ini = ReadConfig(component.parent_path(), "CameraSetterMM+.ini");
    if (ini)
      return ParseCameraSettings(*ini);
    // 只有仍然安装着组件时才采用无 INI 的插件默认值，过期的声明不激活。
    if (fs::is_regular_file(component))
      return ParseCameraSettings({});
  }
  return {};
}

// 未提供白名单才枚举一级目录。显式白名单中的重复项也有优先级语义。
Names Discover(const fs::path& parent) {
  Names names;
  for (const auto& entry : fs::directory_iterator(parent)) {
    const auto status = entry.symlink_status();
    if (fs::is_directory(status) || fs::is_symlink(status)) {
      const auto name = entry.path().filename().u8string();
      names.emplace_back(reinterpret_cast<const char*>(name.data()),
                         name.size());
    }
  }
  return names;
}

// 散装 ROM 可以借用另一安装的模组目录。只采纳明确指向该目录的父配置，
// 不把独立目录上方碰巧存在的 config.toml 当作白名单，也不允许它重定向目录。
std::optional<Entries> ExternalConfig(const fs::path& base) {
  if (!base.has_relative_path())
    return {};
  const auto parent = base.parent_path();
  auto table = ReadTable(parent, "config.toml");
  if (!table)
    return {};
  const auto mods = Setting<string>(*table, "mods");
  std::error_code ec;
  if (mods.empty() || !fs::equivalent(base, Child(parent, mods), ec))
    return {};
  return table;
}

// 优先使用当前安装的配置。显式外接目录沿用所属安装的顺序，独立目录直接枚举。
void CollectIncludes(const fs::path& game_dir, const fs::path& override_dir,
                     ModPlan& result) {
  fs::path base;
  std::optional<Entries> config;
  if (!override_dir.empty()) {
    base = BasePath(override_dir);
    if (base.has_relative_path() && !base.has_filename())
      base = base.parent_path();
  }
  if (!game_dir.empty()) {
    const auto game = BasePath(game_dir);
    auto table = ReadTable(game, "config.toml");
    if (!table && override_dir.empty())
      result.warnings.emplace_back("No config.toml, using default discovery");
    if (override_dir.empty() && table && !Setting(*table, "enabled", true))
      return;
    const auto configured =
        Child(game, table ? Setting<string>(*table, "mods", "mods") : "mods");
    std::error_code ec;
    if (override_dir.empty() || fs::equivalent(base, configured, ec)) {
      base = configured;
      config = std::move(table);
    }
  }
  if (base.empty() || !fs::is_directory(base)) {
    result.warnings.emplace_back("No mods directory");
    return;
  }
  if (!override_dir.empty() && !config) {
    try {
      config = ExternalConfig(base);
    } catch (const std::exception& e) {
      result.warnings.push_back(string("Skipped external config: ") + e.what());
    }
  }
  if (config && !Setting(*config, "enabled", true))
    return;
  Names names = config ? Setting<Names>(*config, "priority") : Names{};
  if (names.empty())
    names = Discover(base);
  bool camera_configured = false;
  for (const auto& name : names) {
    try {
      const auto mod = Child(base, name);
      const auto settings = ReadTable(mod, "config.toml");
      if (!settings)
        throw runtime_error("Missing config.toml");
      if (!Setting(*settings, "enabled", true))
        continue;
      if (!camera_configured) {
        try {
          if (auto camera = CameraConfig(mod, *settings)) {
            result.camera = *camera;
            camera_configured = true;
          }
        } catch (const std::exception& e) {
          result.warnings.push_back("Skipped camera settings in " + name +
                                    ": " + e.what());
        }
      }
      for (const auto& folder : Setting<Names>(*settings, "include")) {
        try {
          auto path = Child(mod, folder);
          if (!fs::is_directory(path))
            throw runtime_error("Missing directory");
          result.includes.push_back(std::move(path));
        } catch (const std::exception& e) {
          result.warnings.push_back("Skipped include in " + name + ": " +
                                    e.what());
        }
      }
    } catch (const std::exception& e) {
      result.warnings.push_back("Skipped mod " + name + ": " + e.what());
    }
  }
}

// 允许十进制补零和显式正号，拒绝超出有符号 32 位范围的编号。
std::optional<int> StringId(string_view text) {
  if (text.starts_with('+')) {
    text.remove_prefix(1);
    if (text.starts_with('-'))
      return {};
  }
  int result;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, result);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    return {};
  return result;
}

string_view CanonicalGroup(string_view group) {
  return group == "cstm_item" ? "customize" : group;
}

// 先按组再按语言，customize 通用值优先于同一 include 的本地 cstm_item。
// 同 ID 仅写入一次，高优先级模组的通用值仍优于低优先级的本地值。
void MergeStrings(const Entries& table, string_view language, auto& strings,
                  std::vector<string>& warnings) {
  constexpr string_view kGroups[] = {
      "default", "module",   "customize",     "cstm_item",
      "btn_se",  "slide_se", "chainslide_se", "slidertouch_se"};
  bool invalid = false;
  for (const auto group : kGroups) {
    auto& values = strings[string(CanonicalGroup(group))];
    for (bool localized : {true, false}) {
      for (const auto& [path, item] : table) {
        std::size_t start = localized ? 1 : 0;
        if (localized && path.front() != language)
          continue;
        if (group != "default") {
          if (path.size() <= start || path[start] != group)
            continue;
          ++start;
        }
        if (path.size() != start + 1)
          continue;
        const auto id = StringId(path.back());
        const auto* text = std::get_if<string>(&item);
        if (id && text)
          values.try_emplace(*id, *text);
        else
          invalid = true;
      }
    }
  }
  if (invalid)
    warnings.emplace_back(
        "Ignored invalid ID or non-string in mod_str_array.toml");
}
}  // namespace

std::vector<mod_lyrics::Entry> mod_lyrics::Parse(std::string_view text) {
  return TomlReader(text).ParseLyrics();
}

std::vector<std::string> AssetPrefixes(std::string_view language, bool dlc) {
  const string lang(language);
  const bool european =
      lang == "fr" || lang == "it" || lang == "ge" || lang == "sp";
  const bool regional =
      lang == "en" || lang == "cn" || lang == "tw" || lang == "kr";
  if (lang != "base" && !european && !regional)
    throw std::invalid_argument("Unknown asset language");
  Names roots;
  if (dlc)
    roots = {"rom_steam_region_dlc_kr", "rom_steam_region_dlc",
             "rom_steam_dlc"};
  if (lang != "base") {
    roots.push_back("rom_steam_region_" + lang);
    roots.push_back("rom_steam_" + lang);
  }
  if (european)
    roots.insert(roots.end(), {"rom_steam_region_en", "rom_steam_en"});
  roots.insert(roots.end(), {"rom_steam_region", "rom_steam"});
  if (regional)
    roots.push_back("rom_switch_" + lang);
  roots.insert(roots.end(), {"rom_switch", "rom_ps4_patch", "rom_ps4_dlc",
                             "rom_ps4", "", "rom_ps4_fix"});
  return roots;
}

std::string ModPlan::Lookup(std::string_view group, int id) const {
  const auto table = strings_.find(CanonicalGroup(group));
  if (table == strings_.end())
    return {};
  const auto entry = table->second.find(id);
  return entry == table->second.end() ? string() : entry->second;
}

std::size_t ModPlan::StringCount() const {
  std::size_t size = 0;
  for (const auto& [name, entries] : strings_)
    size += entries.size();
  return size;
}

ModPlan ReadModPlan(const fs::path& game_dir, std::string_view language,
                    const fs::path& mods_override, bool dlc) {
  const auto prefixes = AssetPrefixes(language, dlc);
  ModPlan result;
  try {
    CollectIncludes(game_dir, mods_override, result);
  } catch (const std::exception& e) {
    result.warnings.push_back(string("Mod discovery disabled: ") + e.what());
    return result;
  }
  for (const auto& folder : result.includes) {
    for (const auto& prefix : prefixes) {
      try {
        auto path = prefix.empty() ? folder : Child(folder, prefix);
        if (fs::is_directory(path))
          result.roots.push_back(std::move(path));
      } catch (const std::exception& e) {
        result.warnings.push_back(string("Skipped mod branch: ") + e.what());
      }
    }
    try {
      const auto table = ReadTable(folder, "rom/lang2/mod_str_array.toml");
      if (table) {
        // 日语沿用未带语言后缀的资源根，字符串表却使用 jp。欧洲语言也只读
        // 本语言与通用项，不应继承 Steam 图集查找时的英文后备。
        const auto locale = language == "base" ? "jp" : language;
        MergeStrings(*table, locale, result.strings_, result.warnings);
      }
    } catch (const std::exception& e) {
      result.warnings.push_back(string("Skipped mod_str_array.toml: ") +
                                e.what());
    }
  }
  return result;
}
}  // namespace anydiva
