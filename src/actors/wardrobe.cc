#include <algorithm>
#include <charconv>
#include <chrono>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

#include "actors/assets.h"
#include "actors/costume.h"
#include "actors/shirt.h"
#include "resources/rom.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
namespace fs = std::filesystem;
constexpr int kMaxPerformers = 6;

// 用户输入完整消费后才接受，避免把 051:03x、空编号或超出 ROM 的印花号当作合法造型。
int OutfitNumber(std::string_view input, int maximum) {
  int value{};
  auto [end, error] =
      std::from_chars(input.data(), input.data() + input.size(), value);
  if (error != std::errc{} || end != input.data() + input.size() || value < 0 ||
      value > maximum)
    throw std::invalid_argument("Invalid costume number");
  return value;
}

// 所有视图仅在 ResolveCast 调用期间借用衣橱。返回的造型键独立持有，可以跨线程交给加载任务。
class CastResolver {
  const Song& song_;
  const Wardrobe& list_;
  std::unordered_set<std::string_view> valid_;

  // 只有同一原角色的伪演员继承选择。独立演出的同名角色仍按各自位置换装。
  int Parent(int slot) const {
    auto type = song_.performer_types.find(slot);
    if (type == song_.performer_types.end() ||
        !type->second.starts_with("PSEUDO_"))
      return slot;
    auto source = song_.pseudo_same_ids.find(slot);
    int owner = source == song_.pseudo_same_ids.end() ? 0 : source->second;
    auto actor = song_.cast.find(owner);
    if (owner < 0 || owner >= kMaxPerformers || actor == song_.cast.end() ||
        actor->second != song_.cast.at(slot))
      return slot;
    return owner;
  }

  // T 恤只有带印花编号的条目。未指定印花时优先普通造型，其次使用原始第 00 号图案。
  std::string Lookup(std::string_view code, int number, int print = -1) const {
    auto key = OutfitKey(code, number, print);
    if (print < 0 && !valid_.contains(key) && valid_.contains(key + ":00"))
      key += ":00";
    return key;
  }

  // 在 CODE[:NNN[:PP]] 上追加独立装备。任一位置校验失败时中止整次修改。
  std::string Parse(std::string_view text) const {
    auto start = text.find('+');
    auto equipment =
        start == text.npos ? std::string_view{} : text.substr(start);
    text.remove_suffix(equipment.size());
    auto split = text.find(':');
    auto code = text.substr(0, split);
    int number = 1, print = -1;
    if (split != text.npos) {
      auto suffix = text.substr(split + 1);
      auto colon = suffix.find(':');
      number = OutfitNumber(suffix.substr(0, colon),
                            std::numeric_limits<int>::max());
      if (colon != suffix.npos)
        print = OutfitNumber(suffix.substr(colon + 1),
                             kShirtFirstDesign + kShirtSlots - 1);
    }
    auto key = Lookup(code, number, print);
    if (auto it = list_.Unavailable().find(key);
        it != list_.Unavailable().end())
      throw std::invalid_argument("Missing body model for " + key + ": " +
                                  it->second);
    // A–E 不挤占预设服装列表，只接受当前角色的模块表确实声明过的设计键。
    if (!valid_.contains(key) &&
        !(print >= kShirtFirstDesign && CostumeModule(list_, key) >= 0))
      throw std::invalid_argument("Unknown outfit " + std::string(text));
    if (equipment.empty())
      return key;
    key.append(equipment);
    return ValidateEquipment(list_, key);
  }

  // 角色表使用从零开始的服装编号。未显式编辑时保留离当前槽最近的预设，避免 PV268 六套造型被首位覆盖。
  std::string Resolve(int slot, const SlotNames& edits) const {
    int number = 0;
    int source = slot;
    for (int depth = 0; depth < kMaxPerformers; ++depth) {
      if (auto it = edits.find(source); it != edits.end())
        return it->second;
      if (!number) {
        auto outfit = song_.costumes.find(source);
        if (outfit != song_.costumes.end() && outfit->second >= 0 &&
            outfit->second < std::numeric_limits<int>::max())
          number = outfit->second + 1;
      }
      int next = Parent(source);
      if (source == next)
        break;
      source = next;
    }
    const auto& code = song_.cast.at(slot);
    auto key = Lookup(code, number ? number : 1);
    if (!valid_.contains(key))
      key = Lookup(code, 1);
    if (!valid_.contains(key))
      throw std::runtime_error("Missing default outfit " + key);
    return key;
  }

 public:
  // 建立借用索引，不复制标签和缩略图信息。
  CastResolver(const Song& source, const Wardrobe& list)
      : song_(source), list_(list) {
    valid_.reserve(list.size());
    for (const auto& entry : list)
      valid_.insert(entry.first);
  }

  // 用户序号只计算有动作的可编辑位置。先收集全部修改，再解析继承，父位置可以排在子位置后面。
  SlotNames Apply(const std::string& changes) const {
    SlotNames result, edits;
    std::istringstream input(changes);
    for (const auto& [slot, code] : song_.cast) {
      if (slot < 0 || slot >= kMaxPerformers || !song_.parts.contains(slot))
        continue;
      result.try_emplace(slot);
      std::string edit;
      if (!std::getline(input, edit, ','))
        continue;
      std::erase(edit, ' ');
      std::erase(edit, '\t');
      if (edit.empty() || edit == "-")
        continue;
      edits[slot] = Parse(edit);
    }
    if (input.peek() != std::char_traits<char>::eof())
      throw std::invalid_argument("Too many cast members");
    for (auto& [slot, key] : result)
      key = Resolve(slot, edits);
    return result;
  }
};
}  // namespace

// 保留旧启动接口，衣橱只依赖 ROM，不读取安装目录下的中间转换表。
Wardrobe LoadWardrobe(const fs::path&, const fs::path& rom) {
  return CostumeList(rom);
}

// 与 Apply 共用演出位顺序，缺动作的辅助槽不占用替换串的序号。
std::string StandardCast(const Song& song) {
  std::string result;
  for (const auto& [slot, code] : song.cast) {
    if (slot < 0 || slot >= kMaxPerformers || !song.parts.contains(slot))
      continue;
    if (!result.empty())
      result += ',';
    result += code + ":001";
  }
  return result;
}

SlotNames ResolveCast(const Song& song, const Wardrobe& list,
                      const std::string& changes) {
  return CastResolver(song, list).Apply(changes);
}

Covers::Covers(const Rom& rom) : rom_(rom) {
}

// 同时只解码一张封面。快速切歌时回收上一项再发新请求，旧结果不得覆盖当前歌曲。
std::optional<SceneImage> Covers::Get(int pv, bool wait) {
  if (pv < 0)
    return SceneImage{};
  if (pending_.valid()) {
    if (!wait && pending_.wait_for(std::chrono::milliseconds(0)) !=
                     std::future_status::ready)
      return std::nullopt;
    auto image = pending_.get();
    if (requested_ == pv)
      return image;
  }
  requested_ = pv;
  // 必须用合并后生效的定义。逐行扫描 pv_db 会忽略日期和整条替换规则。
  const auto* song = rom_.Find(pv);
  const auto audio = song ? song->audio_path : fs::path{};
  pending_ = std::async(std::launch::async, [root = rom_.root, pv, audio] {
    try {
      return LoadCover(root, pv, audio);
    } catch (const std::exception& e) {
      std::cerr << "Cover " << pv << ": " << e.what() << '\n';
      return SceneImage{};
    }
  });
  if (wait)
    return pending_.get();
  return std::nullopt;
}
}  // namespace anydiva
