#include "actors/costume.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

#include "actors/costume_swaps.h"
#include "actors/shirt.h"
#include "platform/number.h"
#include "resources/archive.h"
#include "resources/asset_io.h"
#include "resources/object_set.h"
#include "resources/rom.h"

namespace anydiva {
namespace costume_swaps {

std::filesystem::path BankPath(const Rom& rom, const std::string& code) {
  if (auto set = rom.FindObjectSet(code)) {
    if (!set->archive.empty())
      return rom.Local("objset/" + set->archive);
    if (!set->obj.empty())
      return rom.Local("objset/" + set->obj);
  }
  object::Check(
      !code.empty() && code.size() <= 96 &&
          code.find_first_not_of(
              "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") ==
              code.npos,
      "Invalid bank name");
  return rom.Local("objset/" + object::Lower(code) + ".farc");
}

std::optional<Pair> Candidate(const Pair& missing, const std::vector<Pair>& row,
                              const Names& names) {
  const auto& [from, to] = missing;
  const bool source = names.contains(from), target = names.contains(to);
  if (source && target)
    return {};

  // 仅根据同一部件中明确给出的同名后缀推断族映射，不让新别名反过来作证。
  const auto mapped = [&](const std::string& a, const std::string& b) {
    if (!names.contains(a) || !names.contains(b))
      return false;
    unsigned matches = 0;
    for (const auto& [x, y] : row) {
      if ((x == a) != (y == b))
        return false;
      matches += x == a;
    }
    return matches == 1;
  };
  Pair result;
  if (source && !target) {
    // L/R 与 LEFT/RIGHT 只在来源的方向和同组换色记录吻合时兼容。
    const bool left = from.ends_with("_EYE_LEFT") && to.ends_with("_EYE_L");
    if (!left && !(from.ends_with("_EYE_RIGHT") && to.ends_with("_EYE_R")))
      return {};
    auto a = from.substr(0, from.rfind("_EYE_"));
    auto b = to.substr(0, to.rfind("_EYE_"));
    if (!mapped(a + "_EYE_S", b + "_EYE_S") ||
        !mapped(a + "_FACE", b + "_FACE"))
      return {};
    result = {from, b + (left ? "_EYE_LEFT" : "_EYE_RIGHT")};
  } else if (!source && target && from.ends_with("_EYE_S") &&
             to.ends_with("_EYE_S")) {
    // 双眼共用的反光贴图只能由已知的左右眼映射共同确定一个源族。
    const auto b = to.substr(0, to.size() - 6);
    for (const auto& [x, y] : row) {
      if (y != b + "_EYE_LEFT" || !x.ends_with("_EYE_LEFT") || !mapped(x, y))
        continue;
      const auto a = x.substr(0, x.size() - 9);
      // 仅允许数字编号写错，不跨角色或把另一套彩妆当成基础眼睛。
      const auto series = [](std::string_view stem) {
        return stem.substr(0, stem.find_last_not_of("0123456789") + 1);
      };
      if (series(a) !=
          series(std::string_view(from).substr(0, from.size() - 6)))
        continue;
      if (!mapped(a + "_EYE_RIGHT", b + "_EYE_RIGHT"))
        continue;
      if (!result.first.empty())
        return {};
      result = {a + "_EYE_S", to};
    }
  } else if (!source && !target && from.ends_with("_SKIN") &&
             to.ends_with("_SKIN")) {
    // SKIN 是材质类型，一些表把它写成实为 BODY 的颜色贴图后缀。
    const auto a = from.substr(0, from.size() - 5);
    const auto b = to.substr(0, to.size() - 5);
    if (!mapped(a + "_MAIN", b + "_MAIN") ||
        !mapped(a + "_MAIN_N", b + "_MAIN_N"))
      return {};
    result = {a + "_BODY", b + "_BODY"};
  }
  if (result.first.empty() || !names.contains(result.first) ||
      !names.contains(result.second) ||
      names.at(result.first) == names.at(result.second))
    return {};
  // 不能抢占显式目标或覆盖另一条已有的源替换。
  for (const auto& pair : row)
    if (pair != missing &&
        (pair.first == result.first || pair.second == result.second))
      return {};
  return result;
}

void Usage::Add(std::string_view shader, std::string_view material,
                unsigned slot, unsigned kind) {
  if (shader == "SKIN" && !slot && kind == 1 && !material.empty()) {
    roles.emplace("skin:" + std::string(material));
    return;
  }
  if (shader == "EYEBALL" &&
      ((!slot && kind == 1) || (slot == 3 && kind == 3))) {
    for (const char* side : {"l", "r"}) {
      if (material.starts_with(std::string("eye_") + side + "_") ||
          material.starts_with(std::string("eyes_") + side + "_")) {
        roles.emplace(std::string(slot ? "specular:" : "color:") + side);
        return;
      }
    }
  }
  roles.emplace("other");
}

bool Usage::Matches(const Usage& other, std::string_view name) const {
  if (!width || !height || width != other.width || height != other.height ||
      roles != other.roles)
    return false;
  if (name.ends_with("_EYE_S"))
    return roles.size() == 2 && roles.contains("specular:l") &&
           roles.contains("specular:r");
  if (roles.size() != 1)
    return false;
  return (name.ends_with("_EYE_LEFT") && roles.contains("color:l")) ||
         (name.ends_with("_EYE_RIGHT") && roles.contains("color:r")) ||
         (name.ends_with("_BODY") && roles.begin()->starts_with("skin:"));
}
}  // namespace costume_swaps

// 独立物品的公开 ID 与实际模型编号常常不同。先按角色确认部件表可用，
// 后续校验只读取这个小索引，不需要在每次移动菜单光标时重新挂载归档。
struct CostumeDirectory {
  struct Entry {
    CostumeOption display;
    CostumeSlot slot;
    int object, order;
    std::set<std::string, std::less<>> actors;
  };

  std::map<int, Entry> records;
  std::map<std::string, int, std::less<>> modules;

  // 原始排序号相同时以物品 ID 固定次序，避免不同挂载顺序导致索引漂移。
  std::vector<CostumeOption> Options(std::string_view actor,
                                     CostumeSlot slot) const {
    std::vector<const Entry*> entries;
    for (const auto& [_, item] : records) {
      if (slot == item.slot && item.actors.contains(actor))
        entries.push_back(&item);
    }
    std::sort(entries.begin(), entries.end(), [](auto* a, auto* b) {
      return std::tie(a->order, a->display.id) <
             std::tie(b->order, b->display.id);
    });
    std::vector<CostumeOption> result;
    result.reserve(entries.size());
    for (auto* item : entries)
      result.push_back(item->display);
    return result;
  }

  // 未知物品、槽位不符和跨角色发型均拒绝提交，保持 Live 的原子替换语义。
  const Entry& Require(std::string_view actor, CostumeSlot slot, int id) const {
    auto it = records.find(id);
    if (it == records.end() || it->second.slot != slot ||
        !it->second.actors.contains(actor))
      throw std::invalid_argument("Unavailable costume item " +
                                  std::to_string(id));
    return it->second;
  }
};

namespace {
namespace fs = std::filesystem;
using Text = std::string_view;
using Bytes = std::vector<std::uint8_t>;
using Fields = std::unordered_map<Text, Text>;
constexpr int kMaxId = std::numeric_limits<int>::max();

// module 是 COS_001 的默认缩略图 ID，不等于角色文件表中的顺序。
struct Character {
  const char* code;
  const char* label;
  int module;
};

constexpr Character kCharacters[] = {
    {"MIK", "初音ミク", 0},  {"RIN", "鏡音リン", 40}, {"LEN", "鏡音レン", 41},
    {"LUK", "巡音ルカ", 42}, {"MEI", "MEIKO", 44},    {"KAI", "KAITO", 45},
    {"NER", "亞北ネル", 2},  {"HAK", "弱音ハク", 1},  {"SAK", "咲音メイコ", 43},
    {"TET", "重音テト", 283}};

// ROM 资源名只对 ASCII 大小写不敏感，日文显示名按原字节保存。
std::string Upper(Text s) {
  std::string out(s);
  for (auto& c : out)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  return out;
}

// 编码文件名中的十进制编号，宽度不足时在左侧补零。
std::string Digits(int n, int width) {
  auto number = std::to_string(n);
  return std::string(std::max(0, width - int(number.size())), '0') + number;
}

// 模块表中的空行和无效行用回退值跳过，不能将部分数字视为有效编号。
int Number(Text value, int fallback = -1) {
  if (value.empty())
    return fallback;
  int n{};
  auto [end, error] =
      std::from_chars(value.data(), value.data() + value.size(), n);
  return error == std::errc{} && end == value.data() + value.size() ? n
                                                                    : fallback;
}

// 角色表的 face_depth 为可选的米制长度。缺省、无效或非正数不改变遮挡方片。
float FaceDepth(Text text) {
  if (text.empty())
    return 0;
  float depth{};
  const auto last = text.data() + text.size();
  const auto [end, error] = platform::FromChars(text.data(), last, depth);
  if (error != std::errc{} || end != last || !std::isfinite(depth) ||
      depth <= 0)
    return 0;
  return depth;
}

// 固定顺序同时用于菜单和存档。旧版造型没有加号，编码后保持原串不变。
struct EquipmentField {
  CostumeSlot slot;
  Text part;
  char tag;
};

constexpr EquipmentField kFields[] = {{CostumeSlot::kHair, "KAMI", 'H'},
                                      {CostumeSlot::kHead, "ZUJO", 'T'},
                                      {CostumeSlot::kFace, "FACE", 'F'},
                                      {CostumeSlot::kNeck, "NECK", 'N'},
                                      {CostumeSlot::kBack, "BACK", 'B'}};

// CODE:NNN[:PP]+H编号+T编号+F编号+N编号+B编号。编号是 cstm_item.id，
// '-' 表示主动卸下饰品，省略该字段则恢复套装中的默认部件。
struct Equipment {
  Text base;
  std::array<int, std::size(kFields)> ids;

  explicit Equipment(Text key) : base(key.substr(0, key.find('+'))) {
    ids.fill(-1);
    key.remove_prefix(base.size());
    while (!key.empty()) {
      key.remove_prefix(1);
      auto token = key.substr(0, key.find('+'));
      auto it = std::find_if(
          std::begin(kFields), std::end(kFields),
          [&](auto field) { return token.starts_with(field.tag); });
      if (it == std::end(kFields))
        throw std::invalid_argument("Unknown equipment slot");
      auto& id = ids[it - kFields];
      if (id != -1)
        throw std::invalid_argument("Duplicate equipment slot");
      auto digits = token.substr(1);
      if (digits == "-" && it->slot != CostumeSlot::kHair)
        id = -2;
      else if ((id = Number(digits)) < 0 || digits.starts_with('-'))
        throw std::invalid_argument("Invalid costume item number");
      key.remove_prefix(token.size());
    }
  }

  // 公开 API 即使收到强制转换出来的枚举也不能越界访问数组。
  int& Choice(CostumeSlot slot) {
    for (std::size_t i = 0; i < ids.size(); ++i)
      if (kFields[i].slot == slot)
        return ids[i];
    throw std::invalid_argument("Invalid equipment slot");
  }

  // 发型是必需部件，不能通过“卸下”产生没有头发模型的造型。
  void Set(CostumeSlot slot, int id) {
    if (id < -2 || (slot == CostumeSlot::kHair && id == -2))
      throw std::invalid_argument("Invalid costume item");
    Choice(slot) = id;
  }

  // 输出规范化的槽位顺序，防止等价造型重复加载，且允许无数据的旧目录继续使用整套衣服。
  std::string Encode(const CostumeDirectory* directory) const {
    std::string result(base);
    for (std::size_t i = 0; i < ids.size(); ++i) {
      if (ids[i] == -1)
        continue;
      if (ids[i] >= 0) {
        if (!directory)
          throw std::invalid_argument("Missing equipment catalog");
        directory->Require(base.substr(0, 3), kFields[i].slot, ids[i]);
      }
      result += '+';
      result += kFields[i].tag;
      result += ids[i] == -2 ? "-" : std::to_string(ids[i]);
    }
    return result;
  }
};

// 只读查询可选键。返回的切片仍由当前归档成员的缓冲区持有。
Text Get(const Fields& fields, Text key) {
  auto it = fields.find(key);
  return it == fields.end() ? Text{} : it->second;
}

// 分配表或定位槽之前检查上限。可选计数未声明时按空表处理。
int Count(const Fields& fields, const std::string& key, int limit,
          bool optional = false) {
  if (optional && !fields.contains(key))
    return 0;
  int n = Number(Get(fields, key));
  if (n < 0 || n > limit)
    throw std::runtime_error("Invalid costume field " + key);
  return n;
}

// 解码带 BOM、CRLF 的文本表。回调不能把借用切片保存到 Catalog 的拥有型字段中。
template <class F>
void Lines(const Bytes& data, F use) {
  if (data.empty() || data.size() > (16u << 20))
    throw std::runtime_error("Invalid costume table size");
  Text input(reinterpret_cast<const char*>(data.data()), data.size());
  if (input.starts_with("\xef\xbb\xbf"))
    input.remove_prefix(3);
  while (!input.empty()) {
    auto end = input.find('\n');
    Text line = input.substr(0, end);
    input.remove_prefix(end == input.npos ? input.size() : end + 1);
    auto eq = line.find('=');
    if (eq == line.npos || eq == 0)
      continue;
    Text value = line.substr(eq + 1);
    constexpr Text spaces = " \r\t";
    value.remove_prefix(
        std::min(value.size(), value.find_first_not_of(spaces)));
    value = value.substr(0, value.find_last_not_of(spaces) + 1);
    use(line.substr(0, eq), value);
  }
}

// 模块与独立装备表共用“前缀.行号.字段”语法。过滤 data_list 等元数据，
// 并在 data 的生命周期内处理所有字段视图。
std::map<int, Fields> ReadRows(const Bytes& data, Text prefix) {
  std::map<int, Fields> rows;
  Lines(data, [&](Text key, Text value) {
    if (!key.starts_with(prefix))
      return;
    key.remove_prefix(prefix.size());
    auto dot = key.find('.');
    if (dot == key.npos)
      return;
    int id = Number(key.substr(0, dot));
    if (id >= 0)
      rows[id][key.substr(dot + 1)] = value;
  });
  return rows;
}

// 部件号、服装号和模块号互不通用。DLC 可以只覆盖单个部件而不重写整套服装。
struct Item {
  int order{}, slot{};
  bool from_extension{};
  float face_depth{};
  std::string label;
  std::vector<std::string> sets, objects;
  std::vector<std::pair<std::string, std::string>> swaps;
};

// 只有通过真实网格且有同库像素的唯一来源才允许替换。头部只换贴图时与
// Resolve 使用同一个默认头模。其余材质只能由当前部件明确选中的 UID 作证。
bool VerifySwap(const Rom& rom, const std::string& code, const Item& item,
                std::uint32_t from, std::uint32_t to, std::string_view name) {
  using object::ObjectFiles;
  using object::Reader;
  auto banks = item.sets;
  auto objects = item.objects;
  if (objects.empty() && item.slot == 24) {
    objects.push_back(code + "ITM000_ATAM_HEAD_00__DIVSKN");
    if (std::find(banks.begin(), banks.end(), code + "ITM000") == banks.end())
      banks.push_back(code + "ITM000");
  }
  if (objects.empty())
    return false;
  std::array<costume_swaps::Usage, 2> uses{};
  std::array<std::string, 2> owners;
  for (const auto& bank : banks) {
    ObjectFiles files(costume_swaps::BankPath(rom, bank));
    std::map<object::Word, ObjectFiles::Mip> images;
    files.Textures(images, 2048 * 2048);
    if (!images.contains(from) && !images.contains(to))
      continue;
    const auto names = files.Names();
    files.Meshes([&](const auto&, size_t i, Reader obj, size_t, size_t sub) {
      const auto index = obj.U(sub + 20);
      object::Check(index < obj.U(32), "Invalid costume material");
      Reader mat{obj.At(obj.U(36) + std::size_t(index) * 1200, 1200)};
      for (unsigned slot = 0; slot < 8; ++slot) {
        const auto id = mat.U(24 + slot * 120);
        if (id != from && id != to)
          continue;
        const auto uid = Upper(names.at(i));
        if (id == from &&
            std::find(objects.begin(), objects.end(), uid) == objects.end())
          continue;
        const auto* actual = rom.Owner(uid);
        object::Check(!actual || Upper(actual->name) == bank,
                      "Costume object belongs to another bank");
        const auto& image = images.at(id);
        auto& used = uses[id == to];
        auto& owner = owners[id == to];
        const auto key = bank + "/" + uid;
        if (!owner.empty() && key != owner)
          used.roles.emplace("ambiguous");
        owner = key;
        used.width = image.width;
        used.height = image.height;
        used.Add(mat.Fixed(8, 8), mat.Fixed(1072, 64), slot,
                 mat.U(28 + slot * 120) & 15);
      }
    });
  }
  return uses[0].Matches(uses[1], name);
}

struct Items {
  int order{};
  std::map<int, Item> rows;
  std::map<int, std::vector<int>> selections;

  // 每次读取一份角色表。先覆盖部件，再更新引用这些部件的服装，让后续补丁正常生效。
  void Read(const Bytes& data, bool extension) {
    Fields fields;
    std::unordered_map<Text, int> item_counts;
    Lines(data, [&](Text key, Text value) {
      if (key.starts_with("item.") || key.starts_with("cos."))
        fields[key] = value;
      if (!key.starts_with("cos."))
        return;
      const auto dot = key.rfind('.');
      if (key.substr(0, dot).ends_with(".item") &&
          Number(key.substr(dot + 1)) >= 0)
        ++item_counts[key.substr(0, dot)];
    });
    int n = Count(fields, "item.length", 20000, true);
    for (int i = 0; i < n; ++i) {
      std::string key = "item." + std::to_string(i) + ".";
      if (!fields.contains(key + "no") || Get(fields, key + "type") == "-1")
        continue;
      int id = Count(fields, key + "no", kMaxId);
      Item item;
      item.from_extension = extension;
      item.order = order++;
      item.slot = Count(fields, key + "sub_id", 24);
      item.label = Get(fields, key + "name");
      item.face_depth = FaceDepth(Get(fields, key + "face_depth"));
      int sets = Count(fields, key + "objset.length", 64);
      for (int k = 0; k < sets; ++k) {
        auto set = Upper(fields.at(key + "objset." + std::to_string(k)));
        if (std::find(item.sets.begin(), item.sets.end(), set) ==
            item.sets.end())
          item.sets.push_back(std::move(set));
      }
      int objects = Count(fields, key + "data.obj.length", 64);
      for (int k = 0; k < objects; ++k) {
        auto uid =
            Upper(fields.at(key + "data.obj." + std::to_string(k) + ".uid"));
        if (uid != "NULL")
          item.objects.push_back(std::move(uid));
      }
      int swaps = Count(fields, key + "data.tex.length", 128, true);
      for (int k = 0; k < swaps; ++k) {
        auto tex = key + "data.tex." + std::to_string(k) + ".";
        item.swaps.emplace_back(Upper(fields.at(tex + "org")),
                                Upper(fields.at(tex + "chg")));
      }
      rows[id] = std::move(item);
    }
    int costumes = Count(fields, "cos.length", 5000, true);
    for (int i = 0; i < costumes; ++i) {
      std::string key = "cos." + std::to_string(i) + ".";
      int id = Count(fields, key + "id", kMaxId - 1);
      // 部分追加表省略单件服装的 item.length。此时仅接受从零连续列出的部件，
      // 不补齐缺项，也不让不完整的一行清空更早的有效服装。
      const auto prefix = key + "item";
      const bool declared = !extension || fields.contains(prefix + ".length");
      const auto implicit = item_counts.find(prefix);
      const int items = declared ? Count(fields, prefix + ".length", 64)
                        : implicit == item_counts.end() ? 0
                                                        : implicit->second;
      if (!declared && (items == 0 || items > 64))
        continue;
      std::vector<int> selected;
      for (int k = 0; k < items; ++k) {
        const auto field = prefix + "." + std::to_string(k);
        if (!declared && !fields.contains(field))
          break;
        selected.push_back(Count(fields, field, kMaxId));
      }
      if (static_cast<int>(selected.size()) == items)
        selections[id] = std::move(selected);
    }
  }

  // 同槽位后声明的部件获胜。跨槽保留原始顺序，避免重叠半透明面在切换时改变混合顺序。
  std::vector<const Item*> Parts(
      int id, const Equipment* custom = nullptr,
      const CostumeDirectory* directory = nullptr) const {
    std::array<const Item*, 25> slots{};
    for (int value : selections.at(id)) {
      auto it = rows.find(value);
      if (value && it != rows.end())
        slots[it->second.slot] = &it->second;
    }
    if (custom && directory) {
      for (std::size_t i = 0; i < custom->ids.size(); ++i) {
        const int item = custom->ids[i];
        if (item == -1)
          continue;
        const auto slot = kFields[i].slot;
        auto& part = slots[static_cast<int>(slot)];
        if (item == -2) {
          part = nullptr;
        } else {
          const auto& selected =
              directory->Require(custom->base.substr(0, 3), slot, item);
          part = &rows.at(selected.object);
        }
      }
    }
    std::vector<const Item*> result;
    for (auto item : slots)
      if (item)
        result.push_back(item);
    std::sort(result.begin(), result.end(),
              [](const Item* a, const Item* b) { return a->order < b->order; });
    return result;
  }
};

struct Module {
  int id, sort, costume, print;
  std::string label;
};

// 缓存同时依赖目录、优先级、文件大小和最后修改时间。挂载另一份 ROM 后不复用旧目录。
struct Sources {
  fs::path root;
  std::vector<fs::path> modules, items, textures, equipment, additions;
  std::vector<std::pair<std::uintmax_t, fs::file_time_type>> stamps;

  // 只检查源文件元数据，缓存命中时不重复解压。
  explicit Sources(const Rom& rom)
      : root(rom.root),
        modules(TablePaths(rom, "gm_module_tbl.farc")),
        items(TablePaths(rom, "chritm_prop.farc")),
        textures(TablePaths(rom, "objset/tex_db.bin")),
        equipment(TablePaths(rom, "gm_customize_item_tbl.farc")),
        additions(TablePaths(rom, "customize_item_info.txt")) {
    for (auto paths : {&modules, &items, &textures, &equipment, &additions})
      for (auto& file : *paths)
        stamps.emplace_back(AssetSize(file), AssetTime(file));
  }

  bool operator==(const Sources&) const = default;
};

struct Catalog {
  Sources files;
  std::vector<Wardrobe::value_type> list;
  std::shared_ptr<CostumeDirectory> equipment =
      std::make_shared<CostumeDirectory>();
  std::map<std::string, Items> characters_by_code;
  std::map<std::string, Module, std::less<>> modules;
  costume_swaps::Names texture_ids;
  std::set<std::string> conflicts;

  // 解析表格后才发布只读目录。文件截断或字段越界会中断构造并保留旧缓存。
  explicit Catalog(Sources sources) : files(std::move(sources)) {
    if (files.items.empty())
      throw std::runtime_error("Missing chritm_prop.farc");
    for (auto& path : files.modules)
      for (auto& name : ArchiveNames(path))
        if (Upper(name) == "GM_MODULE_ID.BIN")
          ReadModules(ArchiveRead(path, name));
    for (const auto& path : files.items) {
      const bool extension =
          Upper(path.filename().string()) == "MOD_CHRITM_PROP.FARC";
      for (const auto& name : ArchiveNames(path)) {
        auto key = Upper(name);
        if (key.size() == 14 && key.ends_with("ITM_TBL.TXT"))
          characters_by_code[key.substr(0, 3)].Read(ArchiveRead(path, name),
                                                    extension);
      }
    }
    for (auto& character : kCharacters)
      AddCharacter(character);
    for (const auto& [key, _] : list)
      equipment->modules.emplace(key, modules.at(key).id);
    LoadEquipment();
    for (auto& path : files.textures)
      ReadTextures(path);
    if (list.empty())
      throw std::runtime_error("No costume records");
  }

  // 映射 gm_module_id 到角色、服装和印花。每六个连续模块共享同一张图案。
  void ReadModules(const Bytes& data) {
    for (auto& [_, fields] : ReadRows(data, "module.")) {
      auto name = Get(fields, "chara"), cos = Get(fields, "cos");
      if (name.size() < 3 || !cos.starts_with("COS_"))
        continue;
      auto code = Upper(name.substr(0, 3));
      int n = Number(cos.substr(4)), id = Number(Get(fields, "id"));
      // COS 是稀疏编号，不能用单张表的记录数上限过滤模组的五位编号。
      if (n < 1 || id < 0)
        continue;
      // 594–623 按每个角色连续五个设计排列。两组预设则每张印花跨六位角色。
      int print = id >= 432 && id <= 593 ? (id - 432) / 6
                  : id >= 594 && id <= 623
                      ? kShirtFirstDesign + (id - 594) % kShirtSlots
                  : id >= 625 && id <= 660 ? (id - 625) / 6 + 27
                                           : -1;
      auto key = OutfitKey(code, n, print);
      auto title = AssetLabel(files.root, "module", id);
      if (title.empty()) {
        const auto name_in_table = Get(fields, "name");
        title = name_in_table.empty() ? cos : name_in_table;
      }
      modules[key] = {id, Number(Get(fields, "sort_index"), 0), n - 1, print,
                      std::move(title)};
    }
  }

  // 发型有指定角色，通用饰品也要在每位角色的部件表中找到同槽 obj_id。
  // 模型缺失时只去掉该角色的这个选项，不影响其余角色或整套默认装扮。
  void ReadEquipment(const Bytes& data, const std::set<int>& additions) {
    for (const auto& [_, fields] : ReadRows(data, "cstm_item.")) {
      const int id = Number(Get(fields, "id"));
      if (id < 0 || (Get(fields, "ng") == "1" && !additions.contains(id)))
        continue;
      const auto part = Get(fields, "parts");
      auto field = std::find_if(std::begin(kFields), std::end(kFields),
                                [&](auto f) { return f.part == part; });
      if (field == std::end(kFields))
        continue;
      auto label = AssetLabel(files.root, "customize", id);
      if (label.empty())
        label = Get(fields, "name");
      CostumeDirectory::Entry item{
          {id, std::move(label), Number(Get(fields, "bind_module"))},
          field->slot,
          Number(Get(fields, "obj_id")),
          Number(Get(fields, "sort_index"), 0),
          {}};
      const auto actor = Get(fields, "chara");
      for (const auto& [code, table] : characters_by_code) {
        if (actor != "ALL" && actor.substr(0, 3) != code)
          continue;
        auto found = table.rows.find(item.object);
        if (found != table.rows.end() && found->second.slot == int(item.slot) &&
            !found->second.objects.empty())
          item.actors.insert(code);
      }
      if (!item.actors.empty() && !item.display.name.empty())
        equipment->records.insert_or_assign(id, std::move(item));
    }
  }

  // 本体中标记 ng 的先行预约及 DLC 部件需由当前挂载的追加清单声明。
  void LoadEquipment() {
    std::set<int> additions;
    for (const auto& path : files.additions) {
      AssetInput file(path, std::ios::binary | std::ios::ate);
      auto size = file.tellg();
      if (size < 0 || size > (16 << 20))
        throw std::runtime_error("Invalid customize item index");
      if (size == 0)
        continue;
      Bytes data(static_cast<std::size_t>(size));
      if (!file.seekg(0).read(reinterpret_cast<char*>(data.data()), size))
        throw std::runtime_error("Truncated customize item index");
      Lines(data, [&](Text key, Text value) {
        constexpr Text prefix = "customize_item.";
        const int id = Number(value);
        if (key.starts_with(prefix) && Number(key.substr(prefix.size())) >= 0 &&
            id >= 0)
          additions.insert(id);
      });
    }
    for (const auto& path : files.equipment)
      for (const auto& name : ArchiveNames(path))
        if (Upper(name) == "GM_CUSTOMIZE_ITEM_ID.BIN")
          ReadEquipment(ArchiveRead(path, name), additions);
  }

  // 补齐角色的默认服和没有独立缩略图的部件组合。后者复用该角色默认图并显式标注。
  void AddCharacter(const Character& character) {
    std::string code = character.code;
    if (!characters_by_code.contains(code))
      return;
    const auto& table = characters_by_code.at(code);
    std::string prefix = code + ":";
    modules.try_emplace(prefix + "001",
                        Module{character.module, 0, 0, -1, character.label});
    std::set<int> published;
    for (auto& [key, row] : modules)
      if (key.starts_with(prefix))
        published.insert(row.costume);
    for (auto& [id, selection] : table.selections) {
      if (published.contains(id))
        continue;
      auto parts = table.Parts(id);
      if (parts.empty())
        continue;
      auto label = "COS_" + Digits(id + 1, 3);
      for (auto item : parts)
        if (item->slot == 10 && !item->label.empty())
          label = item->label;
      modules[prefix + Digits(id + 1, 3)] = {character.module, kMaxId, id, -1,
                                             label + "（参考图）"};
    }
    std::vector<std::string> sorted;
    for (auto& [key, entry] : modules) {
      if (!key.starts_with(prefix) || !table.selections.contains(entry.costume))
        continue;
      // 设计槽有独立入口，保留整套造型的既有枚举顺序，避免预设卡片和索引漂移。
      if (entry.print >= kShirtFirstDesign)
        equipment->modules.emplace(key, entry.id);
      else
        sorted.push_back(key);
    }
    auto rank = [&](const std::string& key) {
      auto& row = modules.at(key);
      return std::tuple{row.costume != 0, row.sort, row.id};
    };
    std::stable_sort(sorted.begin(), sorted.end(),
                     [&](auto& a, auto& b) { return rank(a) < rank(b); });
    for (auto& key : sorted)
      list.emplace_back(key, modules.at(key).label);
  }

  // tex_db 使用小端偏移。先校验表长和名字终止符，再把有效名称复制到纹理索引。
  void ReadTextures(const fs::path& path) {
    AssetInput file(path, std::ios::binary | std::ios::ate);
    auto size = file.tellg();
    if (size < 8 || size > (256 << 20))
      throw std::runtime_error("Invalid texture database size");
    Bytes bytes(static_cast<std::size_t>(size));
    if (!file.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
      throw std::runtime_error("Truncated texture database");
    auto word = [&](std::size_t at) {
      auto p = bytes.data() + at;
      return std::uint32_t(p[0]) | (p[1] << 8) | (p[2] << 16) |
             (std::uint32_t(p[3]) << 24);
    };
    auto count = word(0), offset = word(4);
    if (offset > bytes.size() || count > (bytes.size() - offset) / 8)
      throw std::runtime_error("Bad texture name table");
    for (unsigned i = 0; i < count; ++i) {
      auto at = offset + 8 * i, p = word(at + 4);
      if (p == 0)
        continue;
      if (p >= bytes.size())
        throw std::runtime_error("Bad texture name offset");
      auto begin = reinterpret_cast<const char*>(bytes.data() + p);
      auto end = static_cast<const char*>(
          std::memchr(begin, 0, std::min<std::size_t>(1024, bytes.size() - p)));
      if (!end)
        throw std::runtime_error("Unterminated texture name");
      if (end != begin) {
        const auto name = Upper(Text(begin, end));
        const auto [it, added] = texture_ids.try_emplace(name, word(at));
        if (!added && it->second != word(at)) {
          conflicts.insert(name);
          it->second = word(at);
        }
      }
    }
  }

  mutable std::once_flag checked_bodies;
  mutable Wardrobe playable;

  // 只检查追加衣身实际选中的网格。候选包按物件归属和部件声明取并集，
  // 只要还有可用候选就交给装配器，不因缺少可选纹理、饰品或缩略图而禁用整套。
  std::string MissingBody(const Rom& rom, const std::string& key) const {
    const auto& character = characters_by_code.at(key.substr(0, 3));
    for (const auto* part : character.Parts(modules.at(key).costume)) {
      if (!part->from_extension || part->slot != 10 || part->objects.empty())
        continue;
      auto available = [&](const std::string& code) {
        return AssetAvailable(costume_swaps::BankPath(rom, code));
      };
      if (std::any_of(part->sets.begin(), part->sets.end(), available))
        continue;
      for (const auto& uid : part->objects) {
        const auto* owner = rom.Owner(uid);
        if (owner && available(owner->name))
          continue;
        if (!owner && part->sets.empty())
          return uid;
        const auto file = costume_swaps::BankPath(
                              rom, owner ? owner->name : part->sets.front())
                              .filename()
                              .u8string();
        return std::string(file.begin(), file.end());
      }
    }
    return {};
  }

  // 同一挂载的前台菜单、后台缩略图和 MV 共用检查结果，维护原始列表顺序。
  const Wardrobe& Playable(const Rom& rom) const {
    std::call_once(checked_bodies, [&] {
      Wardrobe::MissingBanks missing;
      std::vector<Wardrobe::value_type> available;
      available.reserve(list.size());
      for (const auto& entry : list) {
        auto reason = MissingBody(rom, entry.first);
        if (reason.empty())
          available.push_back(entry);
        else
          missing.emplace(entry.first, std::move(reason));
      }
      if (!missing.empty())
        std::clog << "Unavailable outfits with missing body models: "
                  << missing.size() << '\n';
      playable = Wardrobe(std::move(available), equipment, std::move(missing));
    });
    return playable;
  }

  // 同名有多种 ID 或一个 ID 对应多个名字时，保留现有覆盖顺序，仅禁止推断。
  bool Unique(const std::string& name) const {
    if (conflicts.contains(name))
      return false;
    auto id = texture_ids.at(name);
    return std::none_of(
        texture_ids.begin(), texture_ids.end(),
        [&](const auto& row) { return row.second == id && row.first != name; });
  }

  // 只在全部纹理表合并后处理追加表中的缺项。精确替换仍按原顺序覆盖，
  // 且推断结果不作为本行其他项的证据。基础表和印花仍由 Texture 严格校验。
  void ValidateExtensionSwaps(const Rom& rom) const {
    std::size_t source_only = 0, target_only = 0, both = 0, recovered = 0;
    for (auto& [code, parts] : characters_by_code) {
      for (auto& [id, item] : parts.rows) {
        if (!item.from_extension || item.swaps.empty())
          continue;
        if (std::all_of(item.swaps.begin(), item.swaps.end(),
                        [&](const auto& pair) {
                          return texture_ids.contains(pair.first) &&
                                 texture_ids.contains(pair.second);
                        }))
          continue;
        std::vector<costume_swaps::Pair> resolved;
        for (const auto& pair : item.swaps) {
          const bool from = texture_ids.contains(pair.first);
          const bool to = texture_ids.contains(pair.second);
          if (from && to) {
            resolved.push_back(pair);
            continue;
          }
          if (from)
            ++target_only;
          else if (to)
            ++source_only;
          else
            ++both;
          auto fit = costume_swaps::Candidate(pair, item.swaps, texture_ids);
          if (!fit || !Unique(fit->first) || !Unique(fit->second))
            continue;
          try {
            if (VerifySwap(rom, code, item, Texture(fit->first),
                           Texture(fit->second), fit->first)) {
              resolved.push_back(std::move(*fit));
              ++recovered;
            }
          } catch (const std::exception& error) {
            std::clog << "Unverified texture swap " << code << '/' << id << ": "
                      << error.what() << '\n';
          }
        }
        replacements[&item] = std::move(resolved);
      }
    }
    const auto missing = source_only + target_only + both;
    if (missing)
      std::clog << "Missing names in mod texture swaps: raw=" << missing
                << " source_only=" << source_only
                << " target_only=" << target_only << " both=" << both
                << " recovered=" << recovered
                << " retained=" << (missing - recovered) << '\n';
  }

  // 未解析的纹理替换可能串用其它衣服的图案，必须中止该造型的装载。
  std::uint32_t Texture(const std::string& key) const {
    auto it = texture_ids.find(key);
    if (it == texture_ids.end())
      throw std::runtime_error("Unknown costume texture " + key);
    return it->second;
  }

  // 目录枚举只传根路径，无法查 obj_db 的 UID 所属库。等首次装配得到完整 Rom
  // 后才验证缺键并发布结果。部件表在目录的整个生存期中保持不变。
  mutable std::once_flag verified;
  mutable std::map<const Item*, std::vector<costume_swaps::Pair>> replacements;

  // 合并部件、面部默认模型与贴图替换。部件按值复制，脱离缓存后仍然有效。
  Costume Resolve(const Rom& rom, Text key) const {
    std::call_once(verified, [&] { ValidateExtensionSwaps(rom); });
    const Equipment custom(key);
    auto row = modules.find(custom.base);
    if (row == modules.end())
      throw std::invalid_argument("Unknown outfit " + std::string(key));
    auto code = std::string(key.substr(0, 3));
    auto items = characters_by_code.at(code).Parts(row->second.costume, &custom,
                                                   equipment.get());
    if (items.empty())
      throw std::runtime_error("Empty outfit " + std::string(key));
    Costume result;
    result.character = code;
    result.shirt = row->second.print;
    if (result.shirt >= 0)
      result.shirt_texture = Texture(
          "F_DIVA_" + code + Digits(row->second.costume + 1, 3) + "_SHIRT");
    // 槽 24 未显式声明头部网格时，沿用原角色的基础头模。
    if (std::none_of(items.begin(), items.end(), [](auto item) {
          return item->slot == 24 && !item->objects.empty();
        }))
      result.parts.push_back(
          {24, {code + "ITM000"}, {code + "ITM000_ATAM_HEAD_00__DIVSKN"}, {}});
    std::stable_partition(items.begin(), items.end(),
                          [](auto item) { return item->slot == 24; });
    for (auto item : items) {
      // 4E4F10 在最终的 25 个装备槽上取最大值，已替换或卸下的物品不再参与。
      result.face_depth = std::max(result.face_depth, item->face_depth);
      CostumePart part{
          item->slot, item->sets, item->objects, {}, item->from_extension};
      const auto fix = replacements.find(item);
      const auto& swaps = fix == replacements.end() ? item->swaps : fix->second;
      // 已无任何有效替换的纯换色部件无须加载未发布的可选贴图集。
      if (fix != replacements.end() && swaps.empty() && part.objects.empty())
        part.sets.clear();
      for (auto& [from, to] : swaps)
        part.swaps.emplace_back(Texture(from), Texture(to));
      result.parts.push_back(std::move(part));
    }
    return result;
  }
};

// 同一时刻仅允许一个构造任务。已取得共享指针的加载线程不受后续挂载和缓存失效的影响。
std::shared_ptr<const Catalog> LoadCatalog(const Rom& rom) {
  static std::mutex mutex;
  static std::shared_ptr<const Catalog> cache;
  std::lock_guard lock(mutex);
  Sources sources(rom);
  if (!cache || !(cache->files == sources))
    cache = std::make_shared<Catalog>(std::move(sources));
  return cache;
}
}  // namespace

std::string OutfitKey(std::string_view code, int number, int print) {
  auto key = Upper(code) + ":" + Digits(number, 3);
  if (print >= 0)
    key += ":" + Digits(print, 2);
  return key;
}

Wardrobe LoadWardrobe(const Rom& rom) {
  return LoadCatalog(rom)->Playable(rom);
}

Wardrobe CostumeList(const fs::path& root) {
  Rom rom;
  rom.root = root;
  auto catalog = LoadCatalog(rom);
  return Wardrobe(catalog->list, catalog->equipment);
}

std::string OutfitBase(std::string_view outfit) {
  return std::string(outfit.substr(0, outfit.find('+')));
}

std::string ReplaceOutfitBase(std::string_view outfit, std::string_view base) {
  auto pos = outfit.find('+');
  if (pos == outfit.npos || outfit.substr(0, 3) != base.substr(0, 3))
    return std::string(base);
  auto result = OutfitBase(base);
  result.append(outfit.substr(pos));
  return result;
}

std::string ValidateEquipment(const Wardrobe& list, std::string_view outfit) {
  return Equipment(outfit).Encode(list.Equipment());
}

int CostumeSelection(std::string_view outfit, CostumeSlot slot) {
  return Equipment(outfit).Choice(slot);
}

std::string SetCostumeOption(const Rom& rom, std::string_view outfit,
                             CostumeSlot slot, int id) {
  auto catalog = LoadCatalog(rom);
  Equipment custom(outfit);
  if (!catalog->modules.contains(custom.base))
    throw std::invalid_argument("Unknown outfit");
  custom.Set(slot, id);
  return custom.Encode(catalog->equipment.get());
}

std::string SetCostumeOption(const Wardrobe& list, std::string_view outfit,
                             CostumeSlot slot, int id) {
  Equipment custom(outfit);
  if (!list.Equipment() || !list.Equipment()->modules.contains(custom.base))
    throw std::invalid_argument("Unknown outfit");
  custom.Set(slot, id);
  return custom.Encode(list.Equipment());
}

std::vector<CostumeOption> CostumeOptions(const Rom& rom,
                                          std::string_view outfit,
                                          CostumeSlot slot) {
  return LoadCatalog(rom)->equipment->Options(outfit.substr(0, 3), slot);
}

std::vector<CostumeOption> CostumeOptions(const Wardrobe& list,
                                          std::string_view outfit,
                                          CostumeSlot slot) {
  if (auto directory = list.Equipment())
    return directory->Options(outfit.substr(0, 3), slot);
  return {};
}

Costume ResolveCostume(const Rom& rom, std::string_view outfit) {
  return LoadCatalog(rom)->Resolve(rom, outfit);
}

int CostumeModule(const Rom& rom, std::string_view outfit) {
  auto c = LoadCatalog(rom);
  auto it = c->modules.find(OutfitBase(outfit));
  return it == c->modules.end() ? -1 : it->second.id;
}

int CostumeModule(const Wardrobe& list, std::string_view outfit) {
  auto directory = list.Equipment();
  if (!directory)
    return -1;
  auto it = directory->modules.find(outfit.substr(0, outfit.find('+')));
  return it == directory->modules.end() ? -1 : it->second;
}
}  // namespace anydiva
