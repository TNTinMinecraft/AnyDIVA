#include "app/input.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <memory>
#include <utility>

#include "menu/key_assignment.h"

namespace anydiva {
namespace {
// 手柄枚举从零起，存档统一加一，使 INVALID 对应未绑定值零。
constexpr int Button(SDL_GamepadButton b) {
  return int(b) + 1;
}

// 1DA7A0 默认恢复表。先方向键后面键，肩键和扳机各负责同侧滑动。
// 未确认的四个设备输入码不硬绑到 L3/R3。双摇杆横轴由 Stick 单独处理。
constexpr int kDefaultButtons[] = {Button(SDL_GAMEPAD_BUTTON_DPAD_UP),
                                   Button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT),
                                   Button(SDL_GAMEPAD_BUTTON_DPAD_DOWN),
                                   Button(SDL_GAMEPAD_BUTTON_DPAD_LEFT),
                                   Button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER),
                                   Button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER),
                                   Button(SDL_GAMEPAD_BUTTON_NORTH),
                                   Button(SDL_GAMEPAD_BUTTON_EAST),
                                   Button(SDL_GAMEPAD_BUTTON_SOUTH),
                                   Button(SDL_GAMEPAD_BUTTON_WEST),
                                   InputMapping::kLeftTrigger,
                                   InputMapping::kRightTrigger};

constexpr uint16_t kMelodyKeys = 0x0f | (0x0f << 6);
constexpr uint16_t kSlideLeft = (1 << 4) | (1 << 10) | (1 << 12) | (1 << 14);
constexpr uint16_t kSlideRight = kSlideLeft << 1;

// 判定层只接收固定的 16 个键码，物理按键映射仅在输入层生效。
SDL_Keycode VirtualKey(int lane) {
  return lane >= 0 && lane < 16 ? kLaneKeys[lane] : SDLK_UNKNOWN;
}

// 区分原始判定键和应透传给播放器的普通按键。
bool LaneKey(SDL_Keycode key) {
  return std::find(std::begin(kLaneKeys), std::end(kLaneKeys), key) !=
         std::end(kLaneKeys);
}

// 以实际配置查找存档槽，0 表示未映射。暂停时也用同一槽回收先前按下的来源。
uint64_t BindingBit(const auto& bindings, auto code) {
  if (!code)
    return 0;
  const auto first = std::begin(bindings), end = std::end(bindings);
  const auto it = std::find(first, end, code);
  return it == end ? 0 : uint64_t{1} << (it - first);
}

// 屏幕图标表示固定音符，实体设备改键不应改变触屏的含义。
uint64_t ButtonBit(const InputMapping& mapping, SDL_JoystickID instance,
                   int code) {
  return instance == Input::kTouchPadID ? BindingBit(kDefaultButtons, code)
                                        : BindingBit(mapping.buttons, code);
}

// 仅补全 SDL 没有映射的常见双摇杆 12 键布局。后续仍由 SDL 产生标准手柄事件，
// 不同时读取原始按钮和控制器按钮。不能把方向盘、飞行摇杆等设备当作手柄。
bool MapGenericPad(SDL_JoystickID instance) {
  const auto type = SDL_GetJoystickTypeForID(instance);
  if (type != SDL_JOYSTICK_TYPE_UNKNOWN && type != SDL_JOYSTICK_TYPE_GAMEPAD)
    return false;
  auto* joystick = SDL_OpenJoystick(instance);
  if (!joystick)
    return false;
  const int axes = SDL_GetNumJoystickAxes(joystick);
  const int hats = SDL_GetNumJoystickHats(joystick);
  const int buttons = SDL_GetNumJoystickButtons(joystick);
  SDL_CloseJoystick(joystick);
  if (axes != 4)
    return false;
  // SDL3 用实例 ID 查找 GUID，星号占位保留设备自身的名称。
  if (buttons == 12 && hats == 1)
    return SDL_SetGamepadMapping(
        instance,
        "*,*,leftx:a0,lefty:a1,rightx:a2,righty:a3,"
        "x:b0,a:b1,b:b2,y:b3,leftshoulder:b4,rightshoulder:b5,"
        "lefttrigger:b6,righttrigger:b7,back:b8,start:b9,"
        "leftstick:b10,rightstick:b11,dpup:h0.1,dpright:h0.2,"
        "dpdown:h0.4,dpleft:h0.8,");
#ifdef __ANDROID__
  // SDL Android 将 KEYCODE_BUTTON_1..12 放入按钮 20..31，并将方向帽转为按钮。
  if (buttons == 32 && hats == 0)
    return SDL_SetGamepadMapping(
        instance,
        "*,*,leftx:a0,lefty:a1,rightx:a2,righty:a3,"
        "x:b20,a:b21,b:b22,y:b23,leftshoulder:b24,rightshoulder:b25,"
        "lefttrigger:b26,righttrigger:b27,back:b28,start:b29,"
        "leftstick:b30,rightstick:b31,dpup:b11,dpright:b14,"
        "dpdown:b12,dpleft:b13,");
#endif
  return false;
}

}  // namespace

bool InputMapping::ReservedButton(int code) {
  return code == Button(SDL_GAMEPAD_BUTTON_START) ||
         code == Button(SDL_GAMEPAD_BUTTON_BACK) ||
         code == Button(SDL_GAMEPAD_BUTTON_GUIDE);
}

// 默认布局同时用于首次启动和手动恢复默认值。
InputMapping InputMapping::Defaults() {
  InputMapping out;
  std::copy(std::begin(kLaneKeys), std::end(kLaneKeys), out.keys.begin());
  std::copy(std::begin(kDefaultButtons), std::end(kDefaultButtons),
            out.buttons.begin());
  return out;
}

// 仅在外层未初始化手柄子系统时接管其生命周期。
Input::Input(const InputMapping* mapping) : map_(InputMapping::Defaults()) {
  if (mapping)
    SetMapping(*mapping);
  if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
      message_ = SDL_GetError();
      return;
    }
    initialized_controller_ = true;
  }
  previous_events_ = SDL_GamepadEventsEnabled();
  SDL_SetGamepadEventsEnabled(true);
  // 还需为无 SDL 映射的双摇杆设备补表，因此枚举所有摇杆。
  int count = 0;
  auto* devices = SDL_GetJoysticks(&count);
  if (!devices) {
    message_ = SDL_GetError();
    return;
  }
  for (int i = 0; i < count; ++i)
    OpenDevice(devices[i]);
  SDL_free(devices);
}

// 先关闭所有实例，再恢复 SDL 的全局事件开关。
Input::~Input() {
  for (auto& d : controllers_)
    if (d.handle)
      SDL_CloseGamepad(d.handle);
  if (SDL_WasInit(SDL_INIT_GAMEPAD))
    SDL_SetGamepadEventsEnabled(previous_events_);
  if (initialized_controller_)
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// SDL 热插拔只保证连接期间实例 ID 稳定，不能以枚举序号跟踪已打开设备。
SDL_Gamepad* Input::ControllerForInstance(SDL_JoystickID instance) const {
  for (const auto& d : controllers_)
    if (d.instance == instance)
      return d.handle;
  return nullptr;
}

// 启动枚举与添加通知可能重复，已存在的实例只保留一份引用。
void Input::OpenDevice(SDL_JoystickID instance) {
  if (!instance || instance == kTouchPadID || ControllerForInstance(instance) ||
      (!SDL_IsGamepad(instance) && !MapGenericPad(instance)))
    return;
  auto* c = SDL_OpenGamepad(instance);
  if (!c) {
    message_ = SDL_GetError();
    return;
  }
  controllers_.push_back({c, instance});
  auto name = SDL_GetGamepadName(c);
  message_ = std::string("手柄已连接  ") + (name ? name : "");
}

// 只移除指定设备的持键状态，调用方随后汇总剩余来源。
void Input::CloseInstance(SDL_JoystickID instance) {
  held_.erase(instance);
  for (auto it = controllers_.begin(); it != controllers_.end(); ++it)
    if (it->instance == instance) {
      if (it->handle)
        SDL_CloseGamepad(it->handle);
      controllers_.erase(it);
      message_ = "手柄已断开";
      return;
    }
}

// 274765 按槽采集来源，26C31A 将新增旋律来源与逻辑新按合并。
// 两个物理设备命中同槽只计一次，同方向不同槽或已有单键再按合键则重新判定。
void Input::CollectRhythmInput(uint64_t bindings, uint16_t down) {
  const uint64_t fresh = bindings & ~bindings_;
  rhythm_.fresh |= InputMapping::SourceSlots(fresh);
  rhythm_.released |= InputMapping::SourceSlots(bindings_ & ~bindings);
  rhythm_.slots = InputMapping::SourceSlots(bindings);
  bindings_ = bindings;
  rhythm_.pressed |= InputMapping::Lanes(fresh) & kMelodyKeys;
  rhythm_.lifted |= pressed_ & ~down;
  rhythm_.down = down;
  // 滑动取方向边沿，保持一个左滑再按另一个不重复触发。单轮内的快速按放
  // 仍保留第一次按下，交接时若此方向原本就在按住则保持原来的连滑。
  for (auto mask : {kSlideLeft, kSlideRight})
    if (!((sampled_down_ | rhythm_.pressed) & mask))
      rhythm_.pressed |= down & mask;
}

// 输出同一轮完整来源快照，后续空轮只返回持键，不重发短按。
RhythmInput Input::TakeRhythmInput() {
  const auto sample = rhythm_;
  ResetRhythmInput();
  return sample;
}

// 在下一次边沿计算时以此刻的持键为准，不改变现有映射或设备状态。
void Input::ResetRhythmInput() {
  sampled_down_ = pressed_;
  rhythm_.touch_pulse = false;
  rhythm_.fresh = rhythm_.released = 0;
  rhythm_.pressed = rhythm_.lifted = 0;
}

// 合并所有物理来源后，按先松开再按下的顺序生成变化，避免摇杆反向时误判双押。
void Input::UpdateEdges(std::vector<SDL_KeyboardEvent>& out, Uint64 t) {
  uint64_t slots = keyboard_;
  uint16_t axes = 0;
  for (const auto& [_, pad] : held_) {
    slots |= pad.buttons;
    axes |= pad.axes;
  }
  const uint16_t now = InputMapping::Lanes(slots) | axes;
  // 触屏纵轴与同侧面键共用来源。二者交接时仍然按住的 HOLD 不能提前释放。
  slots |= axes & kMelodyKeys;
  // 将左、右摇杆分别记在两行滑动的第三、第四列。此处是 SDL 适配，
  // 不用手柄实例号或操作系统键码充当来源。旧 16 路的摇杆输出保持不变。
  const uint16_t sticks = ((axes & 0x30u) << 8) | ((axes & 0xc00u) << 4);
  CollectRhythmInput(slots | sticks, now);
  if (now == pressed_)
    return;
  for (int lane = 0; lane < 16; ++lane)
    if ((pressed_ & ~now) & (1u << lane))
      out.push_back(KeyEvent(VirtualKey(lane), false, t));
  for (int lane = 0; lane < 16; ++lane)
    if ((now & ~pressed_) & (1u << lane))
      out.push_back(KeyEvent(VirtualKey(lane), true, t));
  pressed_ = now;
}

// 合成按键沿用原 SDL 纳秒时间戳，不携带重复标志或键盘修饰键。
SDL_KeyboardEvent Input::KeyEvent(SDL_Keycode key, bool down,
                                  Uint64 timestamp) {
  SDL_KeyboardEvent e{};
  e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
  e.timestamp = timestamp;
  e.down = down;
  e.key = key;
  e.scancode = SDL_GetScancodeFromKey(key, nullptr);
  e.mod = SDL_KMOD_NONE;
  return e;
}

// 只有导航和保留按钮走这张表。阵容编辑时肩键翻页，L3/R3 分别发送 F7 和 F2。
static SDL_Keycode Navigation(uint8_t b, InputContext context) {
  if (context == InputContext::kMenu) {
    if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)
      return SDLK_F7;
    if (b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)
      return SDLK_F4;
    if (b == SDL_GAMEPAD_BUTTON_LEFT_STICK)
      return SDLK_A;
    if (b == SDL_GAMEPAD_BUTTON_RIGHT_STICK)
      return SDLK_P;
  } else if (context == InputContext::kMovie ||
             context == InputContext::kPaused) {
    if (b == SDL_GAMEPAD_BUTTON_WEST)
      return SDLK_F2;
    if (b == SDL_GAMEPAD_BUTTON_NORTH)
      return SDLK_F3;
    if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)
      return SDLK_F7;
    if (b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)
      return SDLK_F4;
  } else if (context == InputContext::kCast) {
    if (b == SDL_GAMEPAD_BUTTON_LEFT_STICK)
      return SDLK_F7;
    if (b == SDL_GAMEPAD_BUTTON_RIGHT_STICK)
      return SDLK_F2;
    if (b == SDL_GAMEPAD_BUTTON_WEST)
      return SDLK_F4;
    if (b == SDL_GAMEPAD_BUTTON_NORTH)
      return SDLK_F3;
    if (b == SDL_GAMEPAD_BUTTON_START)
      return SDLK_TAB;
    if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)
      return SDLK_PAGEUP;
    if (b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)
      return SDLK_PAGEDOWN;
  }
  switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH:
      return SDLK_RETURN;
    case SDL_GAMEPAD_BUTTON_BACK:
    case SDL_GAMEPAD_BUTTON_EAST:
      return SDLK_ESCAPE;
    case SDL_GAMEPAD_BUTTON_WEST:
      return SDLK_G;
    case SDL_GAMEPAD_BUTTON_NORTH:
      return SDLK_T;
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
      return SDLK_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
      return SDLK_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
      return SDLK_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
      return SDLK_RIGHT;
    case SDL_GAMEPAD_BUTTON_START:
      return SDLK_SPACE;
    default:
      return SDLK_UNKNOWN;
  }
}

void Input::SetArcadeController(bool enabled,
                                const std::filesystem::path& root) {
  if (enabled == arcade_)
    return;
  arcade_ = enabled;
  touch_edge_ = false;
  if (enabled && !slider_loaded_) {
    slider_loaded_ = true;
    if (!slider_.Load(root))
      message_ = "触摸滑条标定表不可用，仅接受原始轴值";
  }
  // 只收回摇杆，键盘和手柄按钮持有的同一通道仍由 UpdateEdges 合并。
  for (auto& [id, pad] : held_) {
    if (id == kTouchPadID)
      continue;
    pad.axes = pad.blocked_axes = 0;
    pad.slider = {};
    pad.tilt = {};
    pad.navigation = SDLK_UNKNOWN;
  }
  mapping_changed_ = true;
}

// 每次拨动只移动一项，斜向不连发。记录非导航页的偏转，避免暂停时误选下一项。
void Input::NavigateStick(const SDL_GamepadAxisEvent& e, bool active,
                          std::vector<SDL_KeyboardEvent>& out) {
  auto& pad = held_[e.which];
  const bool vertical = e.axis == SDL_GAMEPAD_AXIS_LEFTY;
  if (pad.axes & 0x30u)  // 暂停时仍由左摇杆持有的滑动必须先释放。
    active = false;
  auto& tilt = pad.tilt[vertical];
  const int negative = tilt < 0 ? -10000 : -16000;
  const int positive = tilt > 0 ? 10000 : 16000;
  const int next = e.value < negative ? -1 : e.value > positive ? 1 : 0;
  if (!active)
    pad.navigation = SDLK_UNKNOWN;
  if (next == tilt)
    return;
  const auto direction = [vertical](int value) {
    if (vertical)
      return value < 0 ? SDLK_UP : SDLK_DOWN;
    return value < 0 ? SDLK_LEFT : SDLK_RIGHT;
  };
  if (tilt && pad.navigation == direction(tilt)) {
    out.push_back(KeyEvent(pad.navigation, false, e.timestamp));
    pad.navigation = SDLK_UNKNOWN;
  }
  tilt = next;
  if (active && tilt && !pad.tilt[!vertical]) {
    pad.navigation = direction(tilt);
    out.push_back(KeyEvent(pad.navigation, true, e.timestamp));
  }
}

// 左、右摇杆分别占用 4/5 与 10/11 两对滑动键，触发和回中使用不同的阈值。
void Input::Stick(const SDL_GamepadAxisEvent& e, InputContext context,
                  std::vector<SDL_KeyboardEvent>& out) {
  const bool enabled = focused_ && !editor_;
  const bool playing = enabled && context == InputContext::kPlaying;
  if (e.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ||
      e.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
    const bool right = e.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
    auto& held = held_[e.which].triggers[right];
    const bool down = e.value > (held ? 6000 : 8000);
    if (down == held)
      return;
    held = down;
    const int code =
        right ? InputMapping::kRightTrigger : InputMapping::kLeftTrigger;
    if (editor_ && focused_ && down)
      editor_->Trigger(code);
    else if (playing || !down)
      PadLane(e.which, code, down, e.timestamp, out);
    return;
  }
  if (e.axis > SDL_GAMEPAD_AXIS_RIGHTY)
    return;
  const bool right_stick = e.axis >= SDL_GAMEPAD_AXIS_RIGHTX;
  const bool vertical =
      e.axis == SDL_GAMEPAD_AXIS_LEFTY || e.axis == SDL_GAMEPAD_AXIS_RIGHTY;
  const bool physical = e.which != kTouchPadID;
  const bool slider = physical && arcade_;
  if (physical && !slider && !right_stick)
    NavigateStick(e, enabled && !playing && context != InputContext::kMovie,
                  out);
  if (vertical && physical && !slider)
    return;
  auto& pad = held_[e.which];
  const bool melody = vertical && !physical;
  const int lane = (right_stick ? 6 : 0) + (melody ? 0 : 4);
  const uint16_t negative = 1u << lane;
  const uint16_t positive = negative << (melody ? 2 : 1);
  const uint16_t mask = negative | positive;
  if (slider) {
    auto& half = pad.slider[right_stick];
    if (auto* controller = ControllerForInstance(e.which)) {
      // SDL 分两次投递同一报告的 X、Y。查询同一时刻的完整轴对，避免把中间值误判为滑动。
      half.x =
          SDL_GetGamepadAxis(controller, right_stick ? SDL_GAMEPAD_AXIS_RIGHTX
                                                     : SDL_GAMEPAD_AXIS_LEFTX);
      half.y =
          SDL_GetGamepadAxis(controller, right_stick ? SDL_GAMEPAD_AXIS_RIGHTY
                                                     : SDL_GAMEPAD_AXIS_LEFTY);
      half.have_x = half.have_y = true;
    } else if (vertical) {
      half.y = e.value;
      half.have_y = true;
    } else {
      half.x = e.value;
      half.have_x = true;
    }
    if (!half.have_x || !half.have_y)
      return;
    const bool first = half.center < 0;
    // 暂停期间只允许原来的滑动继续。新触点或反向动作必须先离手才可重新触发。
    const int prior = half.direction;
    int direction =
        half.Move(slider_.Contacts(half.x, half.y), playing || prior != 0);
    if (!playing && direction && direction != prior) {
      half.Release();
      direction = 0;
    }
    touch_edge_ = playing && first && half.center >= 0;
    pad.axes &= ~mask;
    if (direction)
      pad.axes |= (direction < 0 ? 1u : 2u) << lane;
    UpdateEdges(out, e.timestamp);
    return;
  }
  // 正常暂停保留一直按住的方向。失焦或切页已清空 axes，持续偏转不能重新触发。
  const auto prior = pad.axes | pad.blocked_axes;
  // 触屏斜向可同时产生滑动与旋律。扩大死区，防止水平拨动时轻微的纵向抖动误判。
  const int engage = physical ? 8000 : 12500;
  const int release = physical ? 6000 : 9800;
  const int low = (prior & negative) ? -release : -engage;
  const int high = (prior & positive) ? release : engage;
  const uint16_t next = e.value < low    ? negative
                        : e.value > high ? positive
                                         : 0;
  if (!playing) {
    pad.axes &= ~mask | next;
    pad.blocked_axes = (pad.blocked_axes & ~mask) | (next & ~pad.axes);
    UpdateEdges(out, e.timestamp);
    return;
  }
  pad.blocked_axes &= ~mask | next;
  pad.axes = (pad.axes & ~mask) | (next & ~pad.blocked_axes);
  UpdateEdges(out, e.timestamp);
}

// 记录按下那一刻的快捷键。打开阵容后松开 RB 仍是松开 F4，不能变成向下翻页。
void Input::PadButton(const SDL_GamepadButtonEvent& e, InputContext context,
                      std::vector<SDL_KeyboardEvent>& out) {
  const bool down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  const auto b = e.button;
  if (b >= SDL_GAMEPAD_BUTTON_COUNT)
    return;
  auto& pad = held_[e.which];
  auto& shortcut = pad.shortcuts[b];
  // 按下时归演奏所有的键，不能在暂停时借同一按压触发导航。
  if (context == InputContext::kPaused &&
      (pad.buttons & ButtonBit(map_, e.which, int(b) + 1))) {
    if (!down)
      PadLane(e.which, int(b) + 1, false, e.timestamp, out);
    return;
  }
  if (shortcut != SDLK_UNKNOWN || context != InputContext::kPlaying ||
      InputMapping::ReservedButton(int(b) + 1)) {
    if (down) {
      if (shortcut != SDLK_UNKNOWN)
        return;
      shortcut = Navigation(b, context);
    }
    // 退出导航后松开的方向键不能释放演奏中由键盘持有的滑动键。
    if (shortcut != SDLK_UNKNOWN &&
        (down || context != InputContext::kPlaying || !LaneKey(shortcut)))
      out.push_back(KeyEvent(shortcut, down, e.timestamp));
    if (!down)
      shortcut = SDLK_UNKNOWN;
    return;
  }
  PadLane(e.which, int(b) + 1, down, e.timestamp, out);
}

// 保留各物理来源持有的槽，组合键抬起不能同时松开仍由单键按住的音符。
void Input::PadLane(SDL_JoystickID instance, int code, bool down,
                    Uint64 timestamp, std::vector<SDL_KeyboardEvent>& out) {
  const auto bit = ButtonBit(map_, instance, code);
  if (!bit)
    return;
  auto& slots = held_[instance].buttons;
  if (down)
    slots |= bit;
  else
    slots &= ~bit;
  UpdateEdges(out, timestamp);
}

// 演奏时将自定义按键转换为判定层约定的键码，并屏蔽已被替换的默认键。
void Input::Key(const SDL_KeyboardEvent& e, InputContext context,
                std::vector<SDL_KeyboardEvent>& out) {
  const auto bit = BindingBit(map_.keys, e.key);
  if (context == InputContext::kPaused && (keyboard_ & bit)) {
    if (e.type == SDL_EVENT_KEY_UP) {
      keyboard_ &= ~bit;
      UpdateEdges(out, e.timestamp);
    }
    return;
  }
  if (context != InputContext::kPlaying) {
    // 切出演奏后的首个事件本身可能就是松键，ReleaseLanes 已经补过一次时不要重复转发。
    if (e.type == SDL_EVENT_KEY_UP &&
        std::any_of(out.begin(), out.end(), [&](const auto& sent) {
          return sent.type == SDL_EVENT_KEY_UP && sent.key == e.key;
        }))
      return;
    out.push_back(e);
    return;
  }
  if (e.key == SDLK_UNKNOWN)
    return;
  if (!bit) {
    if (!LaneKey(e.key))
      out.push_back(e);
    return;
  }
  if (e.type == SDL_EVENT_KEY_DOWN && e.repeat)
    return;
  if (e.type == SDL_EVENT_KEY_DOWN)
    keyboard_ |= bit;
  else
    keyboard_ &= ~bit;
  UpdateEdges(out, e.timestamp);
}

// 只反馈本设备新按下的演奏通道。摇杆持续偏转、重复包、菜单键和松键都不振动。
// SDL 不支持振动时仍正常送出按键。强度与 35 ms 时长为本机默认值。
void Input::Pulse(SDL_JoystickID instance, uint16_t previous) {
  if (!(pressed_ & ~previous))
    return;
  if (instance == kTouchPadID) {
    rhythm_.touch_pulse = true;
    return;
  }
  if (!vibration_)
    return;
  if (auto* gamepad = ControllerForInstance(instance))
    SDL_RumbleGamepad(gamepad, 0x2800, 0x4800, 35);
}

// 热插拔和焦点事件优先于改键和页面快捷键，否则拔掉正在按住的手柄会留下卡键。
std::vector<SDL_KeyboardEvent> Input::Process(const SDL_Event& e,
                                              InputContext context) {
  std::vector<SDL_KeyboardEvent> out;
  touch_edge_ = false;
  if (mapping_changed_) {
    UpdateEdges(out, e.common.timestamp);
    mapping_changed_ = false;
  }
  // 一轮内可能短按、暂停、恢复。即使所有键已松开，也不能把旧边沿带回演奏。
  if (context == InputContext::kPaused && !editor_ && focused_)
    ResetRhythmInput();
  else if ((context != InputContext::kPlaying || editor_) &&
           (pressed_ || arcade_ || rhythm_.Changed()))
    ReleaseLanes(out, e.common.timestamp);
  if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
    OpenDevice(e.gdevice.which);
    return out;
  }
  // SDL 尚未识别的手柄只会发出 JOYSTICK_ADDED。
  if (e.type == SDL_EVENT_JOYSTICK_ADDED) {
    OpenDevice(e.jdevice.which);
    return out;
  }
  if (e.type == SDL_EVENT_GAMEPAD_REMOVED ||
      e.type == SDL_EVENT_JOYSTICK_REMOVED) {
    CloseInstance(e.type == SDL_EVENT_GAMEPAD_REMOVED ? e.gdevice.which
                                                      : e.jdevice.which);
    UpdateEdges(out, e.common.timestamp);
    return out;
  }
  if (e.type == SDL_EVENT_GAMEPAD_REMAPPED) {
    // SDL 更新映射后仍是同一个手柄。若丢弃回中状态，摇杆微小抖动会多判一次滑动。
    if (auto it = held_.find(e.gdevice.which); it != held_.end()) {
      it->second.ReleaseLanes();
      it->second.shortcuts.fill(SDLK_UNKNOWN);
      it->second.navigation = SDLK_UNKNOWN;
      UpdateEdges(out, e.gdevice.timestamp);
    }
    return out;
  }
  // 合成松键使用使输入中断的事件时间。事件在队列中滞留时也不会被推迟到本帧。
  auto interrupt = [&] {
    ClearShortcuts();
    ReleaseLanes(out, e.common.timestamp);
    if (editor_)
      editor_->CancelPrompt();
  };
  if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
    focused_ = false;
    interrupt();
    return out;
  }
  if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
    focused_ = true;
    return out;
  }
  const auto previous = pressed_;
  if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
    Stick(e.gaxis, context, out);
    Pulse(e.gaxis.which, previous);
    return out;
  }
  if (!focused_)
    return out;
  if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F3 &&
      (e.key.mod & SDL_KMOD_CTRL)) {
    // 阵容弹窗会挡住改键窗口，避免进入无法操作的编辑状态。
    if (!editor_ && context == InputContext::kCast)
      return out;
    interrupt();
    if (editor_)
      editor_.reset();
    else
      Open();
    return out;
  }
  if (editor_) {
    editor_->Process(e);
    FinishEditing();
    return out;
  }
  switch (e.type) {
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
      PadButton(e.gbutton, context, out);
      Pulse(e.gbutton.which, previous);
      break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
      Key(e.key, context, out);
      break;
    default:
      break;
  }
  return out;
}

// 阵容和结算只收回判定键，避免覆盖触发这次切页的手柄导航键。
void Input::ReleaseLanes(std::vector<SDL_KeyboardEvent>& out,
                         Uint64 timestamp) {
  keyboard_ = 0;
  for (auto& [_, pad] : held_)
    pad.ReleaseLanes();
  UpdateEdges(out, timestamp);
  ResetRhythmInput();
}

// 失焦或编辑期间可能收不到配对的松键，恢复后允许下一次导航按下。
void Input::ClearShortcuts() {
  for (auto& [_, pad] : held_) {
    pad.shortcuts.fill(SDLK_UNKNOWN);
    pad.navigation = SDLK_UNKNOWN;
  }
}

// 外部直接重置时没有触发事件，使用当前 SDL 纳秒时钟生成松键。
void Input::ReleaseAll(std::vector<SDL_KeyboardEvent>& out) {
  ClearShortcuts();
  ReleaseLanes(out, SDL_GetTicksNS());
}

// 代码直接打开编辑器时也要取消快捷键归属，判定键在下一次 Process() 中输出松键。
void Input::Open(bool chords) {
  if (editor_)
    return;
  ClearShortcuts();
  editor_ = std::make_unique<KeyAssignment>(map_);
  if (chords)
    editor_->FocusChords();
}

std::string Input::Conflicts() const {
  return map_.Conflicts();
}

std::string Input::Status() const {
  return editor_ ? editor_->Message() : message_;
}

// 先在副本中补全键盘默认值和旧配置，再一次性提交有效映射。
void Input::SetMapping(const InputMapping& next) {
  auto normalized = next;
  // 只有两页全空代表首次启动。单个空槽是用户主动解绑，不能自动补回。
  if (next.keys == InputMapping{}.keys &&
      next.buttons == InputMapping{}.buttons)
    normalized = InputMapping::Defaults();
  else if (next.keys == InputMapping{}.keys)
    normalized.keys = InputMapping::Defaults().keys;
  // 旧版将 Back 和 Start 分配给备用滑键，现迁移为未绑定以保留暂停和返回。
  if (normalized.buttons[12] == Button(SDL_GAMEPAD_BUTTON_BACK) &&
      normalized.buttons[13] == Button(SDL_GAMEPAD_BUTTON_START))
    normalized.buttons[12] = normalized.buttons[13] = 0;
  auto bad = normalized.Conflicts(false);
  if (!bad.empty()) {
    message_ = "键位冲突，未修改  " + bad;
    return;
  }
  // 旧键抬起时可能找不到原映射。只撤销被改绑的来源，下一次事件再合并松键。
  if (pressed_) {
    for (int i = 0; i < InputMapping::kSlotCount; ++i) {
      if (normalized.keys[i] != map_.keys[i])
        keyboard_ &= ~(uint64_t{1} << i);
      if (normalized.buttons[i] != map_.buttons[i])
        for (auto& [id, pad] : held_)
          if (id != kTouchPadID)
            pad.buttons &= ~(uint64_t{1} << i);
    }
    mapping_changed_ = true;
  }
  map_ = normalized;
  message_.clear();
}

// 先移走窗口所有权。取消、关闭或无效草稿都不能把半套映射写入存档。
void Input::FinishEditing() {
  if (!editor_->Closed())
    return;
  auto editor = std::move(editor_);
  if (const auto* result = editor->Result())
    SetMapping(*result);
}

// 绘制期间只借用已连接设备的名称，设备热插拔仍由 Process 负责。
void Input::Draw() {
  if (!editor_)
    return;
  const auto* name = controllers_.empty()
                         ? nullptr
                         : SDL_GetGamepadName(controllers_.front().handle);
  editor_->Draw(int(controllers_.size()), name);
  FinishEditing();
}

}  // namespace anydiva
