#include "physics/osage_profiles.h"

#include <charconv>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include "physics/osage_archive.h"
#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::rig {
namespace {
using Text = std::string_view;
namespace fs = std::filesystem;

// MOT 库和片段层使用大写动作名。只折叠 ASCII，保留名称末尾自带的数字。
std::string ClipKey(std::string name) {
  for (char& c : name)
    if (c >= 'a' && c <= 'z')
      c += 'A' - 'a';
  return name;
}

// 599930 的 farc_list 只在当前表内编号。先读目录名，具体动作和物件仍按完整成员名查找。
// 禁止从模组表拼入路径分隔符或驱动器名，所有归档只能来自本次挂载的 skin_param。
std::map<unsigned, std::string> Banks(const fs::path& table) {
  std::map<unsigned, std::string> files;
  std::error_code error;
  if (AssetSize(table, error) > (32u << 20) || error)
    return {};
  AssetInput input(table);
  constexpr Text prefix = "farc_list.";
  unsigned length = 0;
  for (std::string line; std::getline(input, line);) {
    Text row(line);
    if (row.starts_with("\xef\xbb\xbf"))
      row.remove_prefix(3);
    if (!row.starts_with(prefix))
      continue;
    if (row.ends_with('\r'))
      row.remove_suffix(1);
    const auto equals = row.find('=');
    if (equals == Text::npos)
      continue;
    auto index = row.substr(prefix.size(), equals - prefix.size());
    const auto name = row.substr(equals + 1);
    const bool last = index == "length";
    if (last)
      index = name;
    unsigned value{};
    const auto end = index.data() + index.size();
    const auto [after, ec] = std::from_chars(index.data(), end, value);
    if (ec != std::errc{} || after != end || value > 256)
      continue;
    if (last)
      length = value;
    else if (
        name.size() > 5 && name.size() <= 128 &&
        ClipKey(std::string(name.substr(name.size() - 5))) == ".FARC" &&
        name.substr(0, name.size() - 5)
                .find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
            Text::npos)
      files[value] = name;
    if (length && files.size() == length)
      break;
  }
  files.erase(files.lower_bound(length), files.end());
  return files;
}

// 跨演员共享只读目录。成员解压各自打开文件，不把解压结果或文件游标放进全局缓存。
struct Settings {
  fs::path root;
  std::vector<OsageArchive> files;

  explicit Settings(const Rom& rom) : root(rom.root) {
    // 追加表后读优先。只复用同名归档的目录，不能用低优先级目录覆盖正在使用的成员。
    std::set<std::string> seen;
    auto add = [&](const std::string& name) {
      if (seen.insert(ClipKey(name)).second)
        files.emplace_back(rom.Local("skin_param/" + name));
    };
    const auto tables = TablePaths(rom, "skin_param/sp_skp_db.txt");
    for (auto i = tables.rbegin(); i != tables.rend(); ++i) {
      const auto banks = Banks(*i);
      for (auto bank = banks.rbegin(); bank != banks.rend(); ++bank)
        add(bank->second);
    }
    // 兼容未附带数据库的旧散包。空归档不会自行制造物理参数。
    for (auto name : {"patch2_sp_skp.farc", "patch_sp_skp.farc", "sp_skp.farc"})
      add(name);
  }
};
}  // namespace

OsageProfiles OsageProfiles::Collect(const Song& song,
                                     const ChartTimeline& timeline, int slot,
                                     const Rom* rom) {
  OsageProfiles out;
  // 59AC8B 先查 PV 表，59AECA 可由同一对象的动作匹配覆盖。二者都没有时仍使用装备默认值。
  if (song.id > 0) {
    const auto number = std::to_string(song.id);
    out.performance =
        "PV" + std::string(number.size() < 3 ? 3 - number.size() : 0, '0') +
        number;
  }
  const Chart* chart = song.Choose();
  for (const auto& candidate : song.charts)
    if (candidate.path.filename() == timeline.script.name)
      chart = &candidate;
  for (const auto& cue : timeline.motions) {
    if (cue.performer != slot)
      continue;
    auto name = ClipKey(song.Motion(slot, cue.index, chart));
    if (name.empty())
      continue;
    auto& starts = out.starts[name];
    if (const auto frame = cue.SkinFrame(); frame >= 0)
      starts.insert(frame);
  }
  // 25C81F 单独提交 osage_init 的原始帧。它可以出现在片段中间，与 DSC 起点不同。
  // 只为本槽实际可播放的动作解包。舞台号不在 SKP 键内，预读也不代表发束需要复位。
  for (const auto& [index, entry] : song.osage_init) {
    if (entry.frame < 0 || entry.motion.empty())
      continue;
    const auto it = out.starts.find(ClipKey(entry.motion));
    if (it == out.starts.end())
      continue;
    if (rom) {
      const auto* motion = rom->Motion(it->first);
      if (!motion || motion->id < 0)
        continue;
    }
    it->second.insert(entry.frame);
  }
  return out;
}

std::string OsageProfiles::MotionKey(Text name, int start) {
  auto key = std::string(name);
  if (start >= 0)
    key += "_" + std::to_string(start);
  return key;
}

// 互斥只保护最近一次挂载的目录。切换 ROM 后，已有读者仍持有旧目录直到本次查询结束。
std::string ReadSettings(const Rom& rom, Text clip_name, Text object) {
  if (object.empty() || clip_name.size() > 256 || object.size() > 256)
    return {};
  try {
    static std::mutex mutex;
    static std::shared_ptr<const Settings> recent;
    std::shared_ptr<const Settings> cache;
    {
      std::lock_guard lock(mutex);
      if (!recent || recent->root != rom.root)
        recent = std::make_shared<Settings>(rom);
      cache = recent;
    }
    // 空前缀仅查询专用包的对象项。普通散装 ext_skp 已经绑定为装备内置参数。
    std::string member;
    if (!clip_name.empty())
      member = std::string(clip_name) + "_";
    member += "ext_skp_" + std::string(object) + ".txt";
    for (const auto& file : cache->files) {
      auto bytes = file.Read(member);
      if (bytes.empty())
        continue;
      std::string value(bytes.begin(), bytes.end());
      if (value.starts_with("\xef\xbb\xbf"))
        value.erase(0, 3);
      return value;
    }
  } catch (const std::runtime_error&) {
  }
  return {};
}
}  // namespace anydiva::rig
