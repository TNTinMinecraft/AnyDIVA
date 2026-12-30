#include <mutex>
#include <vector>

#include "actors/props.h"
#include "platform/number.h"
#include "resources/a3da.h"
#include "resources/asset_io.h"

namespace anydiva {
namespace {
using namespace a3da;

// 不使用裸 __DIVSKN 占位。先验证三位物件集号，手势和几何才会在同一侧生效。
std::string HandMesh(Text value) {
  if (value.size() <= 10 || !value.starts_with("HNDITM") || value[9] != '_')
    return {};
  auto digits = value.substr(6, 3);
  if (!std::all_of(digits.begin(), digits.end(),
                   [](char c) { return c >= '0' && c <= '9'; }))
    return {};
  return Upper(value);
}

// 原表按字符串键排序，行号可能不连续。按数字先汇总每一行，再索引名称，最后一条同名记录生效。
HandItemTable ReadHandItems(std::istream& input) {
  struct Row {
    std::string name;
    HandItemInfo item;
  };

  std::map<int, Row> rows;
  for (std::string line; std::getline(input, line);) {
    Text row = line;
    if (row.starts_with("\xef\xbb\xbf"))
      row.remove_prefix(3);
    if (row.ends_with('\r'))
      row.remove_suffix(1);
    if (!row.starts_with("data."))
      continue;
    auto dot = row.find('.', 5), eq = row.find('=');
    if (dot == row.npos || eq == row.npos || dot >= eq)
      continue;
    const int index = Integer(row.substr(5, dot - 5));
    if (index < 0)
      continue;
    auto& [name, item] = rows[index];
    auto key = row.substr(dot + 1, eq - dot - 1), value = row.substr(eq + 1);
    if (key == "item_str")
      name = value;
    else if (key == "uid")
      item.uid = Integer(value);
    else if (key == "objname_left")
      item.mesh[0] = HandMesh(value);
    else if (key == "objname_right")
      item.mesh[1] = HandMesh(value);
    else if (key == "hand_motion" && value.starts_with("MTP_HAND_"))
      item.gesture = value.substr(9);
    else if (key == "hand_scale") {
      float scale{};
      auto [end, error] =
          platform::FromChars(value.data(), value.data() + value.size(), scale);
      if (error == std::errc{} && end == value.data() + value.size() &&
          scale > 0 && scale <= 2)
        item.scale = scale;
    }
  }
  HandItemTable table;
  for (auto& [_, row] : rows)
    if (!row.name.empty())
      table.insert_or_assign(std::move(row.name), std::move(row.item));
  return table;
}

// 只缓存最近使用的挂载。绝对文件名也属于键，两个相同时间戳、相同大小的 ROM 不能共用定义。
struct HandFile {
  fs::path path;
  std::uintmax_t size;
  fs::file_time_type modified;
  bool operator==(const HandFile&) const = default;
};

}  // namespace

std::shared_ptr<const HandItemTable> LoadHandItemTable(const Rom& rom) {
  namespace fs = std::filesystem;
  static const auto kEmpty = std::make_shared<const HandItemTable>();
  static std::mutex mutex;
  static std::vector<HandFile> source;
  static std::shared_ptr<const HandItemTable> loaded;
  std::lock_guard lock(mutex);
  // 41FEB0 按前缀链加载，每份文件的 data.N 仅在该文件内有意义。
  std::vector<HandFile> keys;
  for (const auto& path : TablePaths(rom, "hand_item_data.txt")) {
    std::error_code error;
    const auto size = AssetSize(path, error);
    if (error || size == 0 || size > (16u << 20))
      continue;
    auto stamp = AssetTime(path, error);
    if (!error)
      keys.push_back({path, size, stamp});
  }
  if (keys.empty())
    return kEmpty;
  if (loaded && keys == source)
    return loaded;

  // 同名手持物整条替换。每份追加表先独立解析，I/O 失败不吞掉前面已挂载的表。
  auto next = std::make_shared<HandItemTable>();
  bool complete = true;
  for (const auto& key : keys) {
    AssetInput file(key.path, std::ios::binary);
    auto table = ReadHandItems(file);
    if (file.bad() || (!file && !file.eof())) {
      complete = false;
      continue;
    }
    for (auto& [name, row] : table)
      next->insert_or_assign(name, std::move(row));
  }
  if (!complete)
    return next;
  source = std::move(keys);
  loaded = std::move(next);
  return loaded;
}

HandItemInfo ResolveHandItem(const Rom& rom, const HandItemTable& table,
                             const Song& song, int key,
                             std::string_view character) {
  const auto name = song.hand_items.find(key);
  if (name == song.hand_items.end())
    return {};
  const auto found = table.find(name->second);
  if (found == table.end())
    return {};
  // 420C30 按 (uid, 角色) 建表。角色项只要一侧命中就生效，
  // 421030 仅在整个角色项缺失时才退到 (uid, -1)。
  const auto& common = found->second;
  if (character.size() < 3)
    return common;
  const auto code = Upper(character.substr(0, 3));
  constexpr std::string_view kSuffix = "__DIVSKN";
  HandItemInfo specific = common;
  specific.mesh = {};
  for (int side = 0; side < 2; ++side) {
    const auto& mesh = common.mesh[side];
    if (!mesh.ends_with(kSuffix))
      continue;
    auto candidate =
        mesh.substr(0, mesh.size() - kSuffix.size()) + "_" + code + "__DIVSKN";
    if (rom.Owner(candidate))
      specific.mesh[side] = std::move(candidate);
  }
  if (specific.mesh[0].empty() && specific.mesh[1].empty())
    return common;
  return specific;
}
}  // namespace anydiva
