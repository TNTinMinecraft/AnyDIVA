#include "menu/key_assignment.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>

#include <imgui.h>

namespace anydiva {
namespace {
// 610167 / 610175 按行列查槽，原版前六行必填。旧版 AnyDIVA 按左右手保存，
// 这里只重排显示顺序，组合键槽 16–37 可直接使用原版编号。
struct Row {
  const char* label;
  std::array<int, 4> slots;
  uint16_t chord{};

  constexpr int Size() const { return slots[2] ? 4 : 2; }
};

constexpr uint16_t kUp = 1, kLeft = 8, kDown = 4, kRight = 2;
constexpr Row kRows[] = {
    {"△ 上", {0, 6}},
    {"□ 左", {3, 9}},
    {"× 下", {2, 8}},
    {"○ 右", {1, 7}},
    {"← 左滑", {4, 10, 12, 14}},
    {"→ 右滑", {5, 11, 13, 15}},
    {"△ + □", {16, 17}, kUp | kLeft},
    {"△ + ×", {18, 19}, kUp | kDown},
    {"△ + ○", {20, 21}, kUp | kRight},
    {"□ + ×", {22, 23}, kLeft | kDown},
    {"□ + ○", {24, 25}, kLeft | kRight},
    {"× + ○", {26, 27}, kDown | kRight},
    {"△ + □ + ×", {28, 29}, kUp | kLeft | kDown},
    {"△ + □ + ○", {30, 31}, kUp | kLeft | kRight},
    {"△ + × + ○", {32, 33}, kUp | kDown | kRight},
    {"□ + × + ○", {34, 35}, kLeft | kDown | kRight},
    {"△ + □ + × + ○", {36, 37}, kUp | kLeft | kDown | kRight},
};
constexpr int kRequired = 6;
constexpr int kRowsCount = std::size(kRows);
static_assert(std::size(kLaneKeys) + 2 * (kRowsCount - kRequired) ==
              InputMapping::kSlotCount);

// 1DBD70 的 38 个槽参与 80 个通道引用。相反方向的两组滑动复用槽表，
// 这里分别取左、右一组。原版行序与改键页相同，存档顺序不必随之改变。
struct SourceLayout {
  std::array<uint64_t, InputMapping::kSlotCount> bits{};
  std::array<uint64_t, 6> masks{};

  constexpr SourceLayout() {
    int slot = 0;
    for (const auto& row : kRows) {
      const unsigned lanes = row.chord ? row.chord : 1u << row.slots.front();
      for (int column = 0; column < row.Size(); ++column) {
        const uint64_t bit = uint64_t{1} << slot++;
        bits[row.slots[column]] = bit;
        for (int lane = 0; lane < 6; ++lane)
          if (lanes & (1u << lane))
            masks[lane] |= bit;
      }
    }
  }
};

constexpr SourceLayout kSources;

// 提示具体到槽列，同一行的两个按键也可能互换。
std::string SlotName(int slot) {
  for (const auto& row : kRows)
    for (int i = 0; i < row.Size(); ++i)
      if (row.slots[i] == slot)
        return std::string(row.label) + " [" + std::to_string(i + 1) + "]";
  return {};
}

// 存档使用 SDL 键码。允许旧版设备提供的额外字符，禁止保留键和无效编码。
bool ValidKey(SDL_Keycode key) {
  return key > SDLK_UNKNOWN && key != SDLK_ESCAPE && key != SDLK_CAPSLOCK &&
         key != SDLK_SCROLLLOCK && key != SDLK_PAUSE &&
         key != SDLK_NUMLOCKCLEAR && key != SDLK_LGUI && key != SDLK_RGUI &&
         !(key >= SDLK_F1 && key <= SDLK_F12) &&
         !(key >= SDLK_F13 && key <= SDLK_F24) &&
         (key <= 0x10ffff || (key > SDLK_SCANCODE_MASK &&
                              key < SDLK_SCANCODE_MASK + SDL_SCANCODE_COUNT));
}

// 对照 611528 的候选表，只捕获能和 SDL 明确对应的按键。未识别的原版码不猜测。
bool CanCaptureKey(SDL_Keycode key) {
  if ((key >= SDLK_0 && key <= SDLK_9) || (key >= SDLK_A && key <= SDLK_Z) ||
      (key >= SDLK_INSERT && key <= SDLK_UP) ||
      (key >= SDLK_KP_DIVIDE && key <= SDLK_KP_PERIOD) ||
      (key >= SDLK_LCTRL && key <= SDLK_RALT && key != SDLK_LGUI))
    return true;
  constexpr SDL_Keycode extra[]{
      SDLK_MINUS,     SDLK_EQUALS,      SDLK_APOSTROPHE,   SDLK_GRAVE,
      SDLK_BACKSLASH, SDLK_LEFTBRACKET, SDLK_RIGHTBRACKET, SDLK_SEMICOLON,
      SDLK_COMMA,     SDLK_PERIOD,      SDLK_SLASH,        SDLK_TAB,
      SDLK_SPACE,     SDLK_BACKSPACE,   SDLK_RETURN,       SDLK_APPLICATION,
      SDLK_DELETE};
  return std::find(std::begin(extra), std::end(extra), key) != std::end(extra);
}

// 611463 的候选过滤不允许新选 L3/R3。旧版默认映射仍能继续使用这两个按钮。
bool ValidButton(int code, bool capture) {
  if (code == InputMapping::kLeftTrigger || code == InputMapping::kRightTrigger)
    return true;
  if (code <= 0 || code > SDL_GAMEPAD_BUTTON_COUNT ||
      InputMapping::ReservedButton(code))
    return false;
  if (!capture)
    return true;
  return code <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1 &&
         code != SDL_GAMEPAD_BUTTON_LEFT_STICK + 1 &&
         code != SDL_GAMEPAD_BUTTON_RIGHT_STICK + 1;
}

// 仅改键页使用这一套导航。捕获过程中手柄 A/B 和键盘 Enter 均能作为演奏键。
SDL_Keycode MenuCommand(uint8_t button) {
  switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
      return SDLK_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
      return SDLK_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
      return SDLK_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
      return SDLK_RIGHT;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
      return SDLK_Q;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
      return SDLK_E;
    case SDL_GAMEPAD_BUTTON_SOUTH:
      return SDLK_RETURN;
    case SDL_GAMEPAD_BUTTON_EAST:
    case SDL_GAMEPAD_BUTTON_BACK:
      return SDLK_ESCAPE;
    case SDL_GAMEPAD_BUTTON_WEST:
      return SDLK_T;
    case SDL_GAMEPAD_BUTTON_NORTH:
      return SDLK_R;
    default:
      return SDLK_UNKNOWN;
  }
}

// SDL 可能复用键名缓冲，立即复制以便同一行同时显示多个标签。
std::string BindingName(bool controller, int value) {
  if (!value)
    return "未设置";
  if (controller && value == InputMapping::kLeftTrigger)
    return "LT";
  if (controller && value == InputMapping::kRightTrigger)
    return "RT";
  const char* name =
      controller ? SDL_GetGamepadStringForButton(SDL_GamepadButton(value - 1))
                 : SDL_GetKeyName(SDL_Keycode(value));
  return name && *name ? std::string(name) : std::to_string(value);
}
}  // namespace

// 第一列组合映射至 W/A/S/D，第二列映射至 I/J/K/L。普通单键不必遍历空组合槽。
uint16_t InputMapping::Lanes(uint64_t slots) {
  uint16_t result = uint16_t(slots);
  constexpr auto chord_count = kSlotCount - std::size(kLaneKeys);
  auto chords =
      (slots >> std::size(kLaneKeys)) & ((uint64_t{1} << chord_count) - 1);
  while (chords) {
    int i = std::countr_zero(chords);
    result |= kRows[kRequired + i / 2].chord << (i % 2 ? 6 : 0);
    chords &= chords - 1;
  }
  return result;
}

// 前 16 槽按显示行列重排。后 22 个组合槽保持独立，不折叠到其包含的单键。
uint64_t InputMapping::SourceSlots(uint64_t bindings) {
  uint64_t result = bindings & ((uint64_t{1} << kSlotCount) - 1) & ~0xffffULL;
  auto singles = uint16_t(bindings);
  while (singles) {
    result |= kSources.bits[std::countr_zero(singles)];
    singles &= singles - 1;
  }
  return result;
}

// 判定层按目标类型查询，约定 0–3 为上右下左，4–5 为滑动方向。
uint64_t InputMapping::Sources(int lane) {
  return unsigned(lane) < kSources.masks.size() ? kSources.masks[lane] : 0;
}

// 60BC3D 逐页检查六个必填行，组合允许全部留空。设备之间不做交叉查重。
std::string InputMapping::Conflicts(bool require_rows) const {
  // SDL3 键码是无符号数，手柄槽沿用旧存档中的整数编号。
  auto check = [&](const auto& page, const std::string& device,
                   auto valid) -> std::string {
    for (const auto& row : kRows) {
      bool filled = false;
      for (int i = 0; i < row.Size(); ++i) {
        const int slot = row.slots[i];
        const auto code = page[slot];
        if (!code)
          continue;
        filled = true;
        if (!valid(code))
          return device + "无效或保留按键  " + SlotName(slot);
        const auto other =
            std::find(page.begin(), page.end(), code) - page.begin();
        if (other != slot)
          return device + SlotName(slot) + " / " + SlotName(int(other));
      }
      if (require_rows && !row.chord && !filled)
        return device + row.label + " 至少需要一个按键";
    }
    return {};
  };
  auto conflict = check(buttons, "手柄 ",
                        [](int code) { return ValidButton(code, false); });
  return conflict.empty() ? check(keys, "键盘 ", ValidKey) : conflict;
}

int KeyAssignment::Slot() const {
  return kRows[row_].slots[column_];
}

int KeyAssignment::Value(int slot) const {
  return controller_ ? draft_.buttons[slot] : int(draft_.keys[slot]);
}

void KeyAssignment::Set(int slot, int value) {
  if (controller_)
    draft_.buttons[slot] = value;
  else
    draft_.keys[slot] = value;
}

void KeyAssignment::CancelPrompt() {
  prompt_ = Prompt::kNone;
  message_.clear();
}

// 611570 先在当前设备内查重，确认之前两边均不写入。选中原键直接结束捕获。
void KeyAssignment::Capture(int value) {
  if (controller_ ? !ValidButton(value, true) : !CanCaptureKey(value)) {
    message_ = "此按键不可分配，请重新选择或按 Esc 取消。";
    return;
  }
  CancelPrompt();
  for (int i = 0; i < InputMapping::kSlotCount; ++i) {
    if (i == Slot() || Value(i) != value)
      continue;
    conflict_ = i;
    confirm_ = true;
    prompt_ = Prompt::kExchange;
    message_ = BindingName(controller_, value) + " 已用于 " + SlotName(i) +
               "，要与 " + SlotName(Slot()) + " 交换吗？";
    return;
  }
  Set(Slot(), value);
}

// 原槽为空时确认交换会清空另一槽，允许用户先补足缺失行再提交。
void KeyAssignment::Answer(bool accept) {
  if (accept && prompt_ == Prompt::kExchange) {
    const int old = Value(Slot());
    Set(Slot(), Value(conflict_));
    Set(conflict_, old);
  } else if (accept && prompt_ == Prompt::kReset) {
    draft_ = InputMapping::Defaults();
  }
  CancelPrompt();
}

// 只提交整份合法草稿。左右设备都要检查，即使手柄暂时离线。
void KeyAssignment::Apply() {
  message_ = draft_.Conflicts();
  if (message_.empty())
    closed_ = applied_ = true;
}

// 编辑器的快捷键只在浏览时生效，避免 T、R、方向键等无法实际绑定。
void KeyAssignment::Navigate(SDL_Keycode command) {
  const bool back = command == SDLK_ESCAPE;
  const bool enter = command == SDLK_RETURN || command == SDLK_KP_ENTER;
  const bool vertical = command == SDLK_UP || command == SDLK_DOWN;
  const bool horizontal = command == SDLK_LEFT || command == SDLK_RIGHT;
  if (prompt_ != Prompt::kNone) {
    if (back)
      Answer(false);
    else if (enter)
      Answer(confirm_);
    else if (vertical || horizontal)
      confirm_ = !confirm_;
    return;
  }
  message_.clear();
  if (back) {
    Apply();
  } else if (enter) {
    prompt_ = Prompt::kCapture;
  } else if (command == SDLK_T || command == SDLK_DELETE ||
             command == SDLK_BACKSPACE) {
    Set(Slot(), 0);
  } else if (command == SDLK_R) {
    prompt_ = Prompt::kReset;
    confirm_ = true;
    message_ = "恢复键盘和手柄两页的默认分配吗？";
  } else if (command == SDLK_Q || command == SDLK_E) {
    controller_ = !controller_;
  } else if (vertical) {
    row_ = (row_ + (command == SDLK_UP ? -1 : 1) + kRowsCount) % kRowsCount;
    column_ = std::min(column_, kRows[row_].Size() - 1);
    scroll_to_row_ = true;
  } else if (horizontal) {
    int n = kRows[row_].Size();
    column_ = (column_ + (command == SDLK_LEFT ? -1 : 1) + n) % n;
  }
}

void KeyAssignment::Process(const SDL_Event& event) {
  const bool pad = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  if (pad && event.gbutton.button >= SDL_GAMEPAD_BUTTON_COUNT)
    return;
  if (!pad && (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat))
    return;
  if (prompt_ == Prompt::kCapture) {
    if ((!pad && event.key.key == SDLK_ESCAPE) ||
        (pad && event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK)) {
      CancelPrompt();
    } else if (controller_ == pad) {
      Capture(pad ? int(event.gbutton.button) + 1 : int(event.key.key));
    }
    return;
  }
  Navigate(pad ? MenuCommand(event.gbutton.button) : event.key.key);
}

void KeyAssignment::Trigger(int code) {
  if (controller_ && prompt_ == Prompt::kCapture)
    Capture(code);
}

// 常规六行之后才是组合键。
void KeyAssignment::FocusChords() {
  row_ = kRequired;
  column_ = 0;
  scroll_to_row_ = true;
}

// 按当前有效列数绘制，滑动行有四槽。捕获或确认期间锁定页签、槽和滚动焦点。
void KeyAssignment::DrawTable(float height) {
  const auto flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                     ImGuiTableFlags_ScrollY |
                     ImGuiTableFlags_SizingStretchProp;
  if (!ImGui::BeginTable("mapping", 5, flags, {0, height}))
    return;
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("演奏动作", ImGuiTableColumnFlags_WidthStretch, 1.6f);
  for (const char* title : {"按键 1", "按键 2", "按键 3", "按键 4"})
    ImGui::TableSetupColumn(title, ImGuiTableColumnFlags_WidthStretch, 1.f);
  ImGui::TableHeadersRow();
  for (int row = 0; row < kRowsCount; ++row) {
    const auto& entry = kRows[row];
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(entry.label);
    if (scroll_to_row_ && row == row_) {
      ImGui::SetScrollHereY(.5f);
      scroll_to_row_ = false;
    }
    for (int col = 0; col < entry.Size(); ++col) {
      ImGui::TableNextColumn();
      const int slot = entry.slots[col];
      const bool selected = slot == Slot();
      auto name = BindingName(controller_, Value(slot));
      if (selected && prompt_ == Prompt::kCapture)
        name = "等待输入";
      ImGui::PushID(slot);
      if (selected)
        ImGui::PushStyleColor(ImGuiCol_Button,
                              ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
      if (ImGui::Button(name.c_str(), {-1.f, 0})) {
        row_ = row;
        column_ = col;
        Navigate(SDLK_RETURN);
      }
      if (selected)
        ImGui::PopStyleColor();
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", name.c_str());
      ImGui::PopID();
    }
  }
  ImGui::EndTable();
}

// 冲突确认只交换当前设备的两项。放弃修改始终可用，避免空行校验困住用户。
void KeyAssignment::DrawActions() {
  if (!message_.empty())
    ImGui::TextColored({1, .72f, .32f, 1}, "%s", message_.c_str());
  if (prompt_ == Prompt::kCapture) {
    ImGui::TextUnformatted(controller_
                               ? "请按下手柄按钮或扳机，Back 或 Esc 取消。"
                               : "请按下演奏键，Esc 取消。");
    if (ImGui::Button("取消"))
      CancelPrompt();
    ImGui::SameLine();
    if (ImGui::Button("清空当前槽")) {
      CancelPrompt();
      Navigate(SDLK_T);
    }
    return;
  }
  if (prompt_ != Prompt::kNone) {
    if (ImGui::Button(confirm_ ? "▶ 确认" : "确认"))
      Answer(true);
    ImGui::SameLine();
    if (ImGui::Button(!confirm_ ? "▶ 取消" : "取消"))
      Answer(false);
    ImGui::SameLine();
    ImGui::TextUnformatted("方向键选择，Enter 确认，Esc 取消");
    return;
  }
  if (ImGui::Button("清空当前槽  T"))
    Navigate(SDLK_T);
  ImGui::SameLine();
  if (ImGui::Button("恢复默认  R"))
    Navigate(SDLK_R);
  ImGui::SameLine();
  if (ImGui::Button("应用并返回  Esc"))
    Apply();
  ImGui::SameLine();
  if (ImGui::Button("放弃修改"))
    closed_ = true;
}

void KeyAssignment::Draw(int devices, const char* name) {
  auto size = ImGui::GetIO().DisplaySize;
  const float width = std::clamp(size.x - 24.f, 300.f, 740.f);
  const float height = std::clamp(size.y - 24.f, 240.f, 800.f);
  ImGui::SetNextWindowSize({width, height});
  ImGui::SetNextWindowPos({size.x * .5f, size.y * .5f}, ImGuiCond_Appearing,
                          {.5f, .5f});
  bool open = true;
  if (ImGui::Begin("输入与手柄设置", &open,
                   ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse)) {
    ImGui::BeginDisabled(prompt_ != Prompt::kNone);
    if (ImGui::RadioButton("键盘", !controller_) && controller_)
      Navigate(SDLK_Q);
    ImGui::SameLine();
    if (ImGui::RadioButton("手柄", controller_) && !controller_)
      Navigate(SDLK_E);
    ImGui::SameLine();
    ImGui::Text("Q / E 切换    手柄 %d 个    %s", devices,
                name ? name : "未连接");
    ImGui::TextWrapped("方向键选择，Enter 分配。前六行每行至少保留一个按键。");
    ImGui::TextWrapped(
        "手柄方向键移动，A 确认，B 返回，X 清空，Y 重置，LB / RB 切页。");
    if (ImGui::CollapsingHeader("手柄快捷键")) {
      ImGui::TextWrapped(
          "演奏时 Start 暂停，左右摇杆横向滑动。选曲时 LB 切换菜单，RB 选择服装，L3 编辑歌单，R3 试听。");
      ImGui::TextWrapped(
          "MV 或演奏暂停时 X 切换 MM / FT，Y 打开阵容，RB 选择服装，LB 切换 ImGui。");
      ImGui::TextWrapped(
          "阵容中 Start 切换位置，X 切换角色与服装，LB / RB 翻页，A 选择，Y 应用，L3 试穿或返回，R3 切换画风。");
    }
    const float footer = ImGui::GetFrameHeightWithSpacing() * 3;
    DrawTable(std::max(96.f, ImGui::GetContentRegionAvail().y - footer));
    ImGui::EndDisabled();
    DrawActions();
  }
  ImGui::End();
  if (!open) {
    closed_ = true;
    applied_ = false;
  }
}
}  // namespace anydiva
