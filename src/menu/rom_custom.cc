#include <algorithm>
#include <array>
#include <exception>
#include <iterator>
#include <map>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "actors/shirt.h"
#include "menu/library.h"
#include "menu/option_text.h"
#include "menu/rom_menu_state.h"
#include "resources/asset_io.h"

namespace anydiva {
namespace {
// mdl_chara_list 中 KAITO 在 MEIKO 之前。追加角色共用第七个入口。
constexpr std::array<std::string_view, 6> kCharacters = {"MIK", "RIN", "LEN",
                                                         "LUK", "KAI", "MEI"};
constexpr std::array kParts = {CostumeSlot::kHair, CostumeSlot::kHead,
                               CostumeSlot::kFace, CostumeSlot::kNeck,
                               CostumeSlot::kBack};

// 对照原始日文表，628 个 module.id 均以 0x113 为起点，591 个 cstm_item.id
// 均以 0x3a8 为起点。编号包含空洞，不能把排序后的位置当作语言表索引。
constexpr int kModuleText = 0x113;
constexpr int kItemText = 0x3a8;

// 部分部件组合没有独立模块，仅借用角色默认图。仍显示部件表给出的参考图名。
std::string ModuleName(const Rom& rom, const OptionText& text, int module,
                       std::string_view fallback) {
  if (module < 0 || fallback.ends_with("（参考图）"))
    return std::string(fallback);
  // 模组的同编号本地化优先于语言包的静态索引。扩展编号不能越界查到下一类文本。
  if (auto label = AssetLabel(rom.root, "module", module); !label.empty())
    return label;
  if (module >= kItemText - kModuleText)
    return std::string(fallback);
  return std::string(text.Lookup(kModuleText + module, fallback));
}

// 缺少语言或条目时使用当前挂载的物品表。负数保留给恢复默认和卸下。
std::string ItemName(const Rom& rom, const OptionText& text,
                     const CostumeOption& item) {
  if (item.id >= 0) {
    auto label = AssetLabel(rom.root, "customize", item.id);
    if (!label.empty())
      return label;
  }
  if (item.id < 0 || item.id > 0xffff)
    return item.name;
  return std::string(text.Lookup(kItemText + item.id, item.name));
}

// 环形列表、位置切换和整页跳转共用此算法，避免负下标或按键连发越界。
int Wrap(int value, int count) {
  return count > 0 ? (value % count + count) % count : 0;
}

// 对齐衣橱的继承条件，只认原始同角色的 PSEUDO_ 位置。返回可编辑位置的下标，
// 不用玩家换人后的造型判断归属。缺少主位或出现环时保留该位置独立可选。
int RoleOwner(const Song& song, const std::vector<int>& slots, int index) {
  int current = index;
  for (size_t depth = 0; depth < slots.size(); ++depth) {
    const int slot = slots[current];
    auto type = song.performer_types.find(slot);
    if (type == song.performer_types.end() ||
        !type->second.starts_with("PSEUDO_"))
      return current;
    auto source = song.pseudo_same_ids.find(slot);
    const int owner = source == song.pseudo_same_ids.end() ? 0 : source->second;
    auto next = std::find(slots.begin(), slots.end(), owner);
    if (next == slots.end() || song.cast.at(owner) != song.cast.at(slot))
      return index;
    current = int(next - slots.begin());
  }
  return index;
}

// 真实印花键为 CODE:NNN:PP。既按角色匹配，又要求确有印花号，不能把普通衣服当印花。
bool ShirtFor(std::string_view key, std::string_view look) {
  return key.substr(0, 3) == look.substr(0, 3) && key.find(':', 4) != key.npos;
}

// 只保存明确修改的演出位。中间的占位符必须保留，以便伪演员继续继承主位。
std::string EncodeEdits(const std::vector<std::string>& edits) {
  auto last = std::find_if(edits.rbegin(), edits.rend(), [](const auto& value) {
                return value != "-";
              }).base();
  std::string text;
  for (auto it = edits.begin(); it != last; ++it) {
    if (!text.empty())
      text += ',';
    text += *it;
  }
  return text;
}
}  // namespace

// 与衣橱排序无关，始终以角色代号定位。未列入六位主角的角色归入「其他」。
int RomMenu::State::CharacterGroup(std::string_view key) {
  return int(
      std::find(kCharacters.begin(), kCharacters.end(), key.substr(0, 3)) -
      kCharacters.begin());
}

// 所有入口读取同一份曲目阵容和可用造型。进入目录时不修改保存项，便于缺失 DLC 后恢复。
void RomMenu::State::OpenCustom() {
  if (!library_.song_ || library_.song_->MusicOnly()) {
    ShowHint("请选择含角色演出的 3D MV");
    return;
  }
  try {
    if (library_.outfits_.empty())
      library_.outfits_ = LoadWardrobe(library_.rom_);
    library_.LoadCustomPrices();
    auto& book = GetBook("nswgam_custom");
    if (!book.Length("top_menu_list_loop") ||
        !book.Length("choice_list_loop")) {
      library_.OpenCast();
      return;
    }
    CustomState next;
    next.origin = page_;
    ReadCustomLook(next);
    custom_ = std::move(next);
    RefreshCustomLabels();
    GoToPage(Page::kCustom);
    CustomGo(CustomStep::kHome);
    library_.StopPreview();
  } catch (const std::exception& e) {
    library_.error = e.what();
  }
}

// 保存串仅列出显式修改的演出位，实际预览以补齐继承关系后的完整造型为准。
void RomMenu::State::ReadCustomLook(CustomState& state) {
  const Song& song = *library_.song_;
  const auto selection = library_.PlaybackCast(song);
  const auto resolved = ResolveCast(song, library_.outfits_, selection);
  SlotNames recommended;
  try {
    recommended = ResolveCast(song, library_.outfits_, {});
  } catch (const std::runtime_error&) {
    // 缺失默认服装的部分 DLC 仍可使用有效的自选阵容。只略过推荐图标。
  }
  if (resolved.empty())
    throw std::runtime_error("该曲没有可替换的演出位置");
  std::istringstream fields(selection);
  state.slots.clear();
  state.edits.clear();
  state.looks.clear();
  state.recommended.clear();
  for (const auto& [slot, look] : resolved) {
    state.slots.push_back(slot);
    state.looks.push_back(look);
    state.recommended.push_back(
        recommended.contains(slot) ? recommended.at(slot) : std::string{});
    std::string edit;
    if (!std::getline(fields, edit, ',') || edit.empty())
      edit = "-";
    state.edits.push_back(std::move(edit));
  }
  state.part = std::min(state.part, int(state.slots.size()) - 1);
  ReadCustomRoles(state);
}

// 录屏 444–445 秒中主衣装和副衣装都属于歌者 1。先按原表顺序编号，
// 再把编号分给各副位，避免主位出现在副位之后时读到未初始化的标签。
void RomMenu::State::ReadCustomRoles(CustomState& state) const {
  const Song& song = *library_.song_;
  const int count = int(state.slots.size());
  state.roles.assign(count, {});
  std::vector<int> owners(count);
  int vocals = 0;
  int guests = 0;
  for (int i = 0; i < count; ++i) {
    owners[i] = RoleOwner(song, state.slots, i);
    if (owners[i] != i)
      continue;
    auto type = song.performer_types.find(state.slots[i]);
    auto& role = state.roles[i];
    role.guest = type != song.performer_types.end() && type->second == "GUEST";
    role.number = role.guest ? ++guests : ++vocals;
  }
  for (int i = 0; i < count; ++i) {
    if (owners[i] == i)
      continue;
    auto& owner = state.roles[owners[i]];
    owner.costume = CustomRole::Costume::kMain;
    state.roles[i] = owner;
    state.roles[i].costume = CustomRole::Costume::kSub;
  }
}

// F6 弹窗应用后从相同偏好重建卡片。弹窗刚关闭时到达的按键也不能使用旧替换串。
void RomMenu::State::ResumeCustomEditor() {
  auto& c = custom_;
  if (library_.show_cast_ || !std::exchange(c.refresh_editor, false))
    return;
  try {
    ReadCustomLook(c);
    RefreshCustomLabels();
    if (c.step == CustomStep::kList)
      RefreshCustomList(true);
  } catch (const std::exception& e) {
    GoToPage(c.origin);
    library_.error = e.what();
  }
}

// 开关列表、二选一和预览时分别重置 AET 时钟，窗口之间保留光标和当前演出位置。
void RomMenu::State::CustomGo(CustomStep step) {
  custom_.step = step;
  custom_.opened = custom_.moved = Now();
  custom_.answer = 0;
  custom_.turn = custom_.zoom = 0;
  custom_.direction = 0;
  if (step == CustomStep::kHome || step == CustomStep::kList)
    custom_.candidate.clear();
}

// 原始列表有主角、其他和随机八个入口。独立配件是头、脸、胸口、背部四个区域。
int RomMenu::State::CustomGroups() const {
  if (custom_.section == CustomSection::kModule)
    return 8;
  if (custom_.section == CustomSection::kItem)
    return 4;
  return 1;
}

// 发型不属于四个通用配件格。UI 的区域序号须转换为角色数据中的 sub_id。
CostumeSlot RomMenu::State::CustomSlot() const {
  return custom_.section == CustomSection::kItem ? kParts[1 + custom_.group]
                                                 : CostumeSlot::kHair;
}

// 右侧信息栏显示已确认的内容。只有进入页面、更换演出位和提交后查询目录，不在每帧遍历。
void RomMenu::State::RefreshCustomLabels() {
  auto& c = custom_;
  const auto& look = c.looks[c.part];
  const auto base = OutfitBase(look);
  const int module = CostumeModule(library_.outfits_, base);
  c.has_shirts =
      std::any_of(library_.outfits_.begin(), library_.outfits_.end(),
                  [&](const auto& item) { return ShirtFor(item.first, base); });
  c.labels[0] = ShirtSlot(base) >= 0
                    ? ModuleName(library_.rom_, option_text_, module, base)
                    : base;
  for (const auto& [key, name] : library_.outfits_)
    if (key == base) {
      c.labels[0] = ModuleName(library_.rom_, option_text_, module, name);
      break;
    }
  for (size_t i = 0; i < kParts.size(); ++i) {
    auto& label = c.labels[i + 1];
    const bool hair = kParts[i] == CostumeSlot::kHair;
    label = hair ? option_text_.Lookup(0x55, "Match module")
                 : option_text_.Lookup(8, "None");
    const auto selected = CostumeSelection(look, kParts[i]);
    if (selected < 0 && !hair)
      continue;
    for (const auto& option :
         CostumeOptions(library_.outfits_, look, kParts[i]))
      if (option.id == selected ||
          (hair && selected == -1 && module >= 0 && option.module == module)) {
        label = ItemName(library_.rom_, option_text_, option);
        break;
      }
  }
}

// 原版 144217 的第 9787 帧，横排模型表在回到首个模型前显示 A–E。
// 它与设计页共享同一组实际模块 ID，仅补入当前装载资料中存在的槽。
void RomMenu::State::AppendShirtSlots(std::string_view key,
                                      std::string_view selected) {
  for (int slot = 0; slot < kShirtSlots; ++slot) {
    auto design = ShirtKey(key, slot);
    const int module = CostumeModule(library_.outfits_, design);
    if (module < 0)
      continue;
    custom_.items.push_back(
        {ModuleName(library_.rom_, option_text_, module,
                    std::string("T-Shirt ") + char('A' + slot)),
         design, -1, module, design == selected,
         library_.CustomPrice(module, true)});
  }
}

// 由同一候选表驱动列表、预览和确认。保留模型表中的全部官方印花，
// 另按原版 144217 第 13497 帧，为有 T 恤版型的角色提供独立的五个设计位。
void RomMenu::State::RefreshCustomList(bool follow_current) {
  auto& c = custom_;
  const auto& look = c.looks[c.part];
  auto base = OutfitBase(look);
  c.items.clear();
  if (c.section == CustomSection::kShirt) {
    for (const auto& [key, name] : library_.outfits_) {
      if (!ShirtFor(key, base))
        continue;
      AppendShirtSlots(key, base);
      break;
    }
  } else if (c.section == CustomSection::kModule) {
    if (follow_current)
      c.group = CharacterGroup(base);
    std::map<int, std::string_view> shirts;
    for (const auto& [key, name] : library_.outfits_) {
      if (c.group != 7 && CharacterGroup(key) != c.group)
        continue;
      int module = CostumeModule(library_.outfits_, key);
      c.items.push_back({ModuleName(library_.rom_, option_text_, module, name),
                         key, -1, module, key == base,
                         library_.CustomPrice(module, true)});
      if (key.find(':', 4) != key.npos)
        shirts.try_emplace(CharacterGroup(key), key);
    }
    for (const auto& [_, key] : shirts)
      AppendShirtSlots(key, base);
  } else {
    auto slot = CustomSlot();
    int selected = CostumeSelection(look, slot);
    auto original =
        option_text_.Lookup(slot == CostumeSlot::kHair ? 0x55 : 0x9, "Default");
    c.items.push_back({std::string(original), {}, -1, -1, selected == -1, 0});
    if (slot != CostumeSlot::kHair)
      c.items.push_back({std::string(option_text_.Lookup(8, "None")),
                         {},
                         -2,
                         -1,
                         selected == -2,
                         0});
    for (auto& option : CostumeOptions(library_.outfits_, look, slot)) {
      // 发型的占位价格不是可售价格，绑定模型和发型共用一条本地持有记录。
      int price = slot == CostumeSlot::kHair
                      ? library_.CustomPrice(option.module, true)
                      : library_.CustomPrice(option.id, false);
      c.items.push_back({ItemName(library_.rom_, option_text_, option),
                         {},
                         option.id,
                         option.module,
                         option.id == selected,
                         price});
    }
  }
  if (c.filter != CustomFilter::kAll)
    std::erase_if(c.items, [&](const CustomItem& item) {
      return c.filter == CustomFilter::kHave ? item.price != 0
                                             : item.price <= 0;
    });
  if (c.section == CustomSection::kHair && c.filter == CustomFilter::kAll &&
      c.items.size() > 1)
    c.items.push_back({std::string(option_text_.Lookup(0x54, "Random hair")),
                       {},
                       -1,
                       -1,
                       false,
                       -1,
                       true});
  auto found =
      std::find_if(c.items.begin(), c.items.end(),
                   [](const CustomItem& item) { return item.equipped; });
  c.cursor = found == c.items.end() ? 0 : int(found - c.items.begin());
  if (c.section == CustomSection::kModule && c.group == 7 && !c.items.empty()) {
    // 随机只选出候选，仍需用户确认。切换行不会直接改动阵容。
    static thread_local std::mt19937 random(std::random_device{}());
    c.cursor =
        std::uniform_int_distribution<int>(0, int(c.items.size()) - 1)(random);
  }
  c.direction = 0;
  c.moved = Now();
  // 打开后仍可用 Q/E 或衣橱切换到没有印花的角色。空目录不能继续接收列表按键，
  // 否则画面只剩背景，按确认还会对一个不存在的候选播放决定音。
  if (c.items.empty() && c.step == CustomStep::kList &&
      c.filter == CustomFilter::kAll) {
    CustomGo(CustomStep::kHome);
    ShowHint("当前角色无此类可用造型");
  }
}

// 同一行再次点击时按键处理器决定是否进入。组号变化后重建列表，避免沿用旧组的下标。
void RomMenu::State::CustomFocus(int row) {
  auto& c = custom_;
  if (c.step == CustomStep::kHome)
    c.section = static_cast<CustomSection>(Wrap(row, 6));
  else if (c.step == CustomStep::kList) {
    c.group = Wrap(row, CustomGroups());
    RefreshCustomList(false);
  } else
    c.answer = Wrap(row, ConfirmationRows());
  c.moved = Now();
  library_.MenuOperation("se_ft_sys_select_01");
}

// 逐项左右移动播放图集中的四帧滑动。鼠标定位和翻页直接显示目标项。
void RomMenu::State::CustomCursor(int index, int direction) {
  auto& c = custom_;
  if (c.items.empty())
    return;
  c.cursor = Wrap(index, int(c.items.size()));
  c.direction = direction;
  c.moved = Now();
  library_.MenuOperation("se_ft_sys_select_01");
}

// 完整造型只在尝试预览或更换时求值。重设位置清除明确替换，不把默认模型固化为新选择。
void RomMenu::State::PrepareCustomChoice(bool reset) {
  auto& c = custom_;
  if (reset)
    c.candidate = "-";
  else {
    if (c.items.empty())
      return;
    auto& item = c.items[c.cursor];
    if (item.random_hair) {
      // 第 10000 帧的随机发型仅从当前角色真实可装备项中选取。进入确认时只抽一次，
      // 退回预览或旋转人物不会改变随后实际提交的结果。
      static thread_local std::mt19937 random(std::random_device{}());
      const auto index = std::uniform_int_distribution<int>(
          1, int(c.items.size()) - 2)(random);
      c.candidate = SetCostumeOption(library_.outfits_, c.looks[c.part],
                                     CustomSlot(), c.items[index].id);
    } else if (item.outfit.empty())
      c.candidate = SetCostumeOption(library_.outfits_, c.looks[c.part],
                                     CustomSlot(), item.id);
    else
      c.candidate = ReplaceOutfitBase(c.looks[c.part], item.outfit);
  }
  auto edits = c.edits;
  edits[c.part] = c.candidate;
  c.preview =
      ResolveCast(*library_.song_, library_.outfits_, EncodeEdits(edits))
          .at(c.slots[c.part]);
  CustomGo(CustomStep::kConfirm);
}

// 先完整重解阵容，验证父位继承和部件兼容，再一次提交。失败保留原记录和选择位置。
void RomMenu::State::ApplyCustomChoice() {
  auto& c = custom_;
  auto edits = c.edits;
  edits[c.part] = c.candidate;
  const auto encoded = EncodeEdits(edits);
  auto resolved = ResolveCast(*library_.song_, library_.outfits_, encoded);
  std::vector<std::string> looks;
  for (int slot : c.slots)
    looks.push_back(resolved.at(slot));
  library_.CommitLiveCast(library_.song_->id, encoded);
  c.edits = std::move(edits);
  c.looks = std::move(looks);
  c.applied = Now();
  RefreshCustomLabels();
  if (!c.items.empty())
    RefreshCustomList(false);
  CustomGo(c.items.empty() ? CustomStep::kHome : CustomStep::kList);
}

// 作用域图块 01–04 依次为单曲及全曲 A/B/C。切换不复制或覆盖另一作用域。
void RomMenu::State::SwitchCustomScope() {
  auto& c = custom_;
  const int original = library_.custom_scope_;
  library_.custom_scope_ = (original + 1) % 4;
  try {
    ReadCustomLook(c);
    RefreshCustomLabels();
    if (c.step == CustomStep::kList)
      RefreshCustomList(true);
    else if (c.step == CustomStep::kSound)
      StopHitPreview();
  } catch (...) {
    library_.custom_scope_ = original;
    throw;
  }
  library_.MenuOperation("se_ft_sys_select_01");
}

// 已经支出的交易不会再次出现。重置、设计槽位及缺少合法报价的行不接受购买。
bool RomMenu::State::CanPurchase() const {
  const auto& c = custom_;
  return c.candidate != "-" && !c.items.empty() && c.items[c.cursor].price > 0;
}

int RomMenu::State::ConfirmationRows() const {
  const auto& c = custom_;
  const bool edit = c.section == CustomSection::kShirt && !c.items.empty() &&
                    c.candidate != "-";
  return edit || CanPurchase() ? 3 : 2;
}

// 购买只增加本地持有，不将当前浏览对象强制写成表演造型。保留列表位置或移到相邻候选。
void RomMenu::State::PurchaseCurrent() {
  auto& c = custom_;
  if (!CanPurchase())
    return;
  const auto& item = c.items[c.cursor];
  const bool module = c.section != CustomSection::kItem;
  if (!library_.PurchaseCustom(module ? item.module : item.id, module,
                               item.price)) {
    ShowHint("VP 不足或物品不可购买，未扣除 VP");
    return;
  }
  const int previous = c.cursor;
  CustomGo(CustomStep::kList);
  RefreshCustomList(false);
  c.cursor = std::clamp(previous, 0, std::max(0, int(c.items.size()) - 1));
  ShowHint("已加入本地持有列表");
}

// 反复打开仍使用实际设计键，保留该演出位的独立发型和饰品。
void RomMenu::State::OpenShirtEditor() {
  auto& c = custom_;
  if (c.items.empty() || c.section != CustomSection::kShirt)
    return;
  const auto design =
      ReplaceOutfitBase(c.looks[c.part], c.items[c.cursor].outfit);
  shirt_editor_.Open(library_.rom_, design, library_.toon_, &locale_);
  clear_shirt_editor_ = false;
  CustomGo(CustomStep::kShirtEditor);
}

// Draw 请求退回时 ImGui 仍借用本帧纹理，将释放延后到下一帧。相同键也要重新加载笔迹。
void RomMenu::State::CloseShirtEditor() {
  clear_shirt_editor_ = true;
  clear_custom_previews_ = true;
  CustomGo(CustomStep::kList);
  if (shirt_editor_.ExitingApplication())
    library_.Close();
}

// 键盘、手柄和 ROM 按钮共用同一路由。预览和更换分离，Esc 从任意子页逐层返回。
void RomMenu::State::CustomKey(SDL_Keycode key) try {
  ResumeCustomEditor();
  if (page_ != Page::kCustom || library_.show_cast_)
    return;
  auto& c = custom_;
  if (c.step == CustomStep::kShirtEditor) {
    if (shirt_editor_.Key(key))
      CloseShirtEditor();
    return;
  }
  if (key == SDLK_F4 &&
      (c.step == CustomStep::kHome || c.step == CustomStep::kList ||
       (c.step == CustomStep::kSound && !sound_.browsing)))
    return SwitchCustomScope();
  if (c.step == CustomStep::kSound)
    return HitKey(key);
  if (c.step == CustomStep::kControls)
    return CustomControlsKey(key);
  if (key == SDLK_ESCAPE) {
    if (!library_.error.empty()) {
      library_.error.clear();
      return;
    }
    if (c.step == CustomStep::kHome)
      GoToPage(c.origin);
    else if (c.step == CustomStep::kList) {
      c.items.clear();
      CustomGo(CustomStep::kHome);
    } else if (c.step == CustomStep::kPreview)
      CustomGo(CustomStep::kConfirm);
    else
      CustomGo(c.items.empty() ? CustomStep::kHome : CustomStep::kList);
    library_.MenuOperation("se_ft_sys_cansel_01");
    return;
  }
  if (key == SDLK_F2 || key == SDLK_SLASH) {
    if (c.step == CustomStep::kList && c.section == CustomSection::kShirt)
      ShowHint("↑↓ 设计 A–E   X 编辑   Enter 更换或预览   Esc 返回");
    else
      ShowHint(
          "Q/E 演出位   F4 范围   F6 衣橱   S 角色标准造型   P PV 推荐造型   "
          "T 筛选   B 本地购买   Delete 重置位置");
    return;
  }
  const bool confirm =
      key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE;
  const int move = key == SDLK_UP || key == SDLK_LEFT      ? -1
                   : key == SDLK_DOWN || key == SDLK_RIGHT ? 1
                                                           : 0;
  if (c.step == CustomStep::kConfirm || c.step == CustomStep::kPreview) {
    if (c.step == CustomStep::kPreview && !confirm) {
      if (key == SDLK_LEFT || key == SDLK_RIGHT)
        c.turn = Wrap(c.turn + move, 24);
      else if (key == SDLK_UP || key == SDLK_PAGEUP)
        c.zoom = std::min(c.zoom + 1, 8);
      else if (key == SDLK_DOWN || key == SDLK_PAGEDOWN)
        c.zoom = std::max(c.zoom - 1, 0);
      else if (key == SDLK_HOME)
        c.turn = c.zoom = 0;
      return;
    }
    if (c.step == CustomStep::kConfirm && move)
      CustomFocus(c.answer + move);
    else if (confirm) {
      if (c.step == CustomStep::kPreview)
        CustomGo(CustomStep::kConfirm);
      else if (c.answer == 1)
        CustomGo(CustomStep::kPreview);
      else if (c.answer == 2 && c.section == CustomSection::kShirt)
        OpenShirtEditor();
      else if (c.answer == 2)
        PurchaseCurrent();
      else
        ApplyCustomChoice();
      library_.MenuOperation("se_ft_sys_enter_01");
    }
    return;
  }
  if (key == SDLK_r) {
    GoToPage(Page::kSongs);
    return;
  }
  // S / P 只替换草稿。确认时沿用衣橱的保存范围，取消时保留进入前的手工阵容。
  if (key == SDLK_F6 || key == SDLK_s || key == SDLK_p) {
    library_.OpenCast(true);
    if (library_.show_cast_) {
      library_.cast_editor_.Key(SDLK_1 + c.slots[c.part], false);
      if (key != SDLK_F6)
        library_.cast_editor_.Key(key, false);
      c.refresh_editor = true;
    }
    return;
  }
  if (key == SDLK_DELETE) {
    PrepareCustomChoice(true);
    return;
  }
  if (c.step == CustomStep::kList && key == SDLK_t &&
      c.section != CustomSection::kShirt) {
    c.filter = static_cast<CustomFilter>((int(c.filter) + 1) % 3);
    RefreshCustomList(false);
    library_.MenuOperation("se_ft_sys_select_01");
    return;
  }
  if (c.step == CustomStep::kList && key == SDLK_x &&
      c.section == CustomSection::kShirt)
    return OpenShirtEditor();
  if (c.step == CustomStep::kList && key == SDLK_b) {
    if (CanPurchase()) {
      PrepareCustomChoice(false);
      c.answer = 2;
      library_.MenuOperation("se_ft_sys_enter_01");
    } else
      ShowHint("当前物品无需购买或未开放购买");
    return;
  }
  // 69B7B8–69B800 的 G、J 与 Q、E 走相同的上一个和下一个演出位。
  if (key == SDLK_g)
    key = SDLK_q;
  if (key == SDLK_j)
    key = SDLK_e;
  if (key == SDLK_q || key == SDLK_e || key == SDLK_TAB ||
      (key >= SDLK_1 && key <= SDLK_6)) {
    if (key >= SDLK_1 && key <= SDLK_6) {
      auto it = std::find(c.slots.begin(), c.slots.end(), int(key - SDLK_1));
      if (it == c.slots.end())
        return;
      c.part = int(it - c.slots.begin());
    } else
      c.part = Wrap(c.part + (key == SDLK_q ? -1 : 1), int(c.slots.size()));
    RefreshCustomLabels();
    if (c.step == CustomStep::kList)
      RefreshCustomList(true);
    library_.MenuOperation("se_ft_sys_select_01");
    return;
  }
  if (c.step == CustomStep::kHome) {
    if (move)
      CustomFocus(int(c.section) + move);
    else if (confirm) {
      library_.MenuOperation("se_ft_sys_enter_01");
      if (c.section == CustomSection::kSound) {
        OpenHitSettings();
        return;
      }
      if (c.section == CustomSection::kSettings) {
        OpenCustomControls();
        return;
      }
      c.group = 0;
      c.filter = CustomFilter::kAll;
      RefreshCustomList(true);
      if (c.items.empty()) {
        ShowHint("当前角色无此类可用造型");
        return;
      }
      CustomGo(CustomStep::kList);
    }
    return;
  }
  if (confirm) {
    if (c.items.empty()) {
      ShowHint("当前筛选无物品，按 T 切换过滤范围");
      return;
    }
    PrepareCustomChoice(false);
    library_.MenuOperation("se_ft_sys_enter_01");
  } else if ((key == SDLK_UP || key == SDLK_DOWN) && CustomGroups() > 1)
    CustomFocus(c.group + move);
  else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN)
    CustomCursor(c.cursor + (key == SDLK_PAGEUP ? -10 : 10), 0);
  else if (key == SDLK_HOME)
    CustomCursor(0, 0);
  else if (key == SDLK_END)
    CustomCursor(int(c.items.size()) - 1, 0);
  else if (move)
    CustomCursor(c.cursor + move, move);
} catch (const std::exception& e) {
  library_.error = e.what();
}
}  // namespace anydiva
