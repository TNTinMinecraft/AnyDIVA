#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <exception>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "menu/library.h"
#include "resources/archive.h"
#include "resources/rom.h"

namespace anydiva {
namespace {
using Cells = std::map<std::string_view, int>;
using Positions = std::array<std::string, 6>;
constexpr int kMaxVp = 9999999;  // nswgam_custom.info_vp 只有七个数字挂点。

// 识别整个十进制字段，缺失、负数、损坏或溢出的数据不能作为可购买的价格。
int Integer(std::string_view field) {
  int result{};
  auto end = field.data() + field.size();
  auto [next, error] = std::from_chars(field.data(), end, result);
  return error == std::errc{} && next == end ? result : -1;
}

// 表内日期不含时分。未开放、已关闭或错误日期的物品不进入本地购买流程。
bool OnSale(const Cells& fields, std::chrono::year_month_day today) {
  using namespace std::chrono;
  auto start = year{fields.at("shop_st_year")} / fields.at("shop_st_month") /
               fields.at("shop_st_day");
  auto end = year{fields.at("shop_ed_year")} / fields.at("shop_ed_month") /
             fields.at("shop_ed_day");
  return start.ok() && end.ok() && start < end && start <= today &&
         today <= end;
}

// FARC 里的记录按键名字典序排序，表序号并非实际物品编号。字段名只借用本次解压内存。
// 未核实可售语义的 sell_type=0 和 ng 项不标价。发型另按绑定模型判定持有。
void ReadPrices(const std::vector<std::uint8_t>& bytes, bool module,
                std::map<int, int>& prices) {
  std::string_view data(reinterpret_cast<const char*>(bytes.data()),
                        bytes.size());
  const std::string_view prefix = module ? "module." : "cstm_item.";
  std::map<int, Cells> rows;
  while (!data.empty()) {
    auto line = data.substr(0, data.find('\n'));
    data.remove_prefix(std::min(data.size(), line.size() + 1));
    if (!line.starts_with(prefix))
      continue;
    line.remove_prefix(prefix.size());
    if (line.ends_with('\r'))
      line.remove_suffix(1);
    auto dot = line.find('.');
    auto equals = line.find('=');
    if (dot >= equals || equals == line.npos)
      continue;
    int index = Integer(line.substr(0, dot));
    if (index >= 0 && index <= 65535)
      rows[index][line.substr(dot + 1, equals - dot - 1)] =
          Integer(line.substr(equals + 1));
  }
  using namespace std::chrono;
  year_month_day today{floor<days>(system_clock::now())};
  for (const auto& [_, fields] : rows) {
    if (!fields.contains("id"))
      continue;
    int id = fields.at("id");
    if (id < 0 || id > 65535)
      continue;
    // 补丁覆盖整条记录。字段不全时不得沿用旧表中的有效售价。
    prices.erase(id);
    if (!fields.contains("shop_price") || !fields.contains("ng"))
      continue;
    const int price = fields.at("shop_price");
    if (price == 0) {
      prices[id] = 0;
      continue;
    }
    if (price < 0 || price > 99999 || fields.at("ng") != 0 ||
        (!module &&
         (!fields.contains("sell_type") || fields.at("sell_type") != 1)))
      continue;
    if (fields.contains("shop_st_year") && fields.contains("shop_st_month") &&
        fields.contains("shop_st_day") && fields.contains("shop_ed_year") &&
        fields.contains("shop_ed_month") && fields.contains("shop_ed_day") &&
        OnSale(fields, today))
      prices[id] = price;
  }
}

// 衣橱只为有动作的演出位编码。默认占位符也要计数，避免跨曲时后继角色向前错位。
std::size_t EditableCount(const Song& song) {
  return std::count_if(song.cast.begin(), song.cast.end(),
                       [&](const auto& pair) {
                         return pair.first >= 0 && pair.first < 6 &&
                                song.parts.contains(pair.first);
                       });
}

Positions SplitCast(const std::string& cast) {
  Positions parts;
  std::istringstream input(cast);
  for (auto& value : parts)
    if (!std::getline(input, value, ',') || value.empty())
      value = "-";
  return parts;
}

// 单人曲目应用全曲造型时只读取第一位，尾部的其他演出位仍留在原预设。
std::string JoinCast(const Positions& parts, std::size_t count) {
  while (count && parts[count - 1] == "-")
    --count;
  std::string cast;
  for (std::size_t i = 0; i < count; ++i) {
    if (i)
      cast += ',';
    cast += parts[i];
  }
  return cast;
}
}  // namespace

// 沿用原始档案叠加顺序。损坏或缺失价格表时禁用该类交易，不影响已有模型试穿。
void Library::LoadCustomPrices() {
  if (prices_loaded_)
    return;
  for (bool module : {true, false}) {
    auto& prices = module ? module_prices_ : item_prices_;
    const char* name =
        module ? "gm_module_tbl.farc" : "gm_customize_item_tbl.farc";
    const char* member =
        module ? "gm_module_id.bin" : "gm_customize_item_id.bin";
    try {
      for (const auto& path : TablePaths(rom_, name))
        ReadPrices(ArchiveRead(path, member), module, prices);
    } catch (const std::exception&) {
      prices.clear();
    }
  }
  prices_loaded_ = true;
}

// 价格为 0 表示免费或本地已购，负数表示不出售。任何状态都不变更原有资源的使用权。
int Library::CustomPrice(int id, bool module) const {
  const auto& owned = module ? owned_modules_ : owned_items_;
  if (owned.contains(id))
    return 0;
  const auto& prices = module ? module_prices_ : item_prices_;
  auto it = prices.find(id);
  return it == prices.end() ? -1 : it->second;
}

// 只在第二次明确确认时扣款，先核对报价并插入记录。重复确认、余额不足及分配失败均不扣款。
bool Library::PurchaseCustom(int id, bool module, int price) {
  if (price <= 0 || price > custom_vp_ || price != CustomPrice(id, module))
    return false;
  auto& owned = module ? owned_modules_ : owned_items_;
  if (!owned.insert(id).second)
    return false;
  custom_vp_ -= price;
  return true;
}

void Library::AddCustomVp(int amount) {
  custom_vp_ += std::clamp(amount, 0, kMaxVp - custom_vp_);
}

// 命令行显式阵容先于预设。只读投影按当前演出截取，切歌、预览和资源回退不会改写存档。
std::string Library::ScopedCast(const Song& song) const {
  auto it = choices_.find(song.id);
  if (custom_scope_ &&
      (opts_.cast.empty() || (opts_.pv && opts_.pv != song.id)))
    return JoinCast(SplitCast(cast_presets_[custom_scope_ - 1]),
                    EditableCount(song));
  return it == choices_.end() ? std::string{} : it->second;
}

// 原始演出位之外的预设内容必须保留，例如双人曲的第二套造型不能被单人曲清空。
void Library::CommitLiveCast(int pv, const std::string& cast) {
  auto* song = rom_.Find(pv);
  if (!custom_scope_ || !song ||
      (!opts_.cast.empty() && (!opts_.pv || opts_.pv == pv))) {
    choices_[pv] = cast;
    return;
  }
  auto& preset = cast_presets_[custom_scope_ - 1];
  auto previous = SplitCast(preset);
  auto next = SplitCast(cast);
  std::copy_n(next.begin(), EditableCount(*song), previous.begin());
  preset = JoinCast(previous, previous.size());
}

// 旧存档没有逐曲按键音，演奏时继续继承原来的全局值，首次确认才创建单曲副本。
const HitSelection& Library::ScopedHits(int pv) const {
  if (custom_scope_)
    return hit_presets_[custom_scope_ - 1];
  auto it = hits_by_pv_.find(pv);
  return it == hits_by_pv_.end() ? rhythm_display_.hit_selection : it->second;
}

void Library::SelectHit(int pv, int category, int id) {
  if (category < 0 || category >= int(kHitCounts.size()) || id < 0 ||
      id >= kHitCounts[category])
    return;
  auto& selected =
      custom_scope_ ? hit_presets_[custom_scope_ - 1]
                    : hits_by_pv_.try_emplace(pv, rhythm_display_.hit_selection)
                          .first->second;
  selected[category] = id;
}
}  // namespace anydiva
