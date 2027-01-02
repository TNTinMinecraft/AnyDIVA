#include "app/input.h"

#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <SDL3/SDL_main.h>
#include <imgui.h>

#include "app/touch_pad.h"
#include "menu/timing_adjust.h"

using namespace anydiva;

namespace {
namespace fs = std::filesystem;
constexpr auto kPlaying = InputContext::kPlaying;
constexpr Uint64 kTimestamp = 12'345'678'901ULL;

void Check(bool condition, const char* why) {
  if (!condition)
    throw std::runtime_error(why);
}

void Expect(const std::vector<SDL_KeyboardEvent>& out, SDL_Keycode key,
            SDL_EventType type, const char* why) {
  Check(out.size() == 1 && out.front().key == key && out.front().type == type &&
            out.front().down == (type == SDL_EVENT_KEY_DOWN),
        why);
}

SDL_Event Key(SDL_Keycode code, bool down = true, SDL_Keymod mods = 0,
              bool repeat = false) {
  SDL_Event e{};
  e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
  e.key.key = code;
  e.key.mod = mods;
  e.key.repeat = repeat;
  e.key.down = down;
  return e;
}

SDL_Event Button(SDL_JoystickID id, int b, bool down = true) {
  SDL_Event e{};
  e.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
  e.gbutton.button = b;
  e.gbutton.which = id;
  e.gbutton.down = down;
  return e;
}

SDL_Event Stick(SDL_JoystickID id, SDL_GamepadAxis axis, int value) {
  SDL_Event e{};
  e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
  e.gaxis.axis = axis;
  e.gaxis.value = value;
  e.gaxis.which = id;
  return e;
}

SDL_Event Disconnect(SDL_JoystickID id) {
  SDL_Event e{};
  e.type = SDL_EVENT_GAMEPAD_REMOVED;
  e.gdevice.which = id;
  return e;
}

SDL_Event Focus(bool gained) {
  SDL_Event e{};
  e.type = gained ? SDL_EVENT_WINDOW_FOCUS_GAINED : SDL_EVENT_WINDOW_FOCUS_LOST;
  return e;
}

// 菜单确认和失焦可能发生在同一轮 SDL 事件中，此时演出尚未创建，须由输入状态阻止首帧自动播放。
void QueuedLaunchFocus() {
  Input input;
  constexpr auto menu = InputContext::kMenu;
  Expect(input.Process(Key(SDLK_RETURN), menu), SDLK_RETURN, SDL_EVENT_KEY_DOWN,
         "queue launch");
  Check(!input.BlocksPlayback(), "focused menu blocked launch");
  input.Process(Focus(false), menu);
  Check(input.BlocksPlayback(), "queued launch ignored lost focus");
  input.Process(Focus(true), menu);
  Check(!input.BlocksPlayback(),
        "next launch remained blocked after focus returned");
  input.Open();
  Check(input.BlocksPlayback(), "queued launch ignored remapping");
  input.Process(Key(SDLK_ESCAPE), menu);
  Check(!input.BlocksPlayback(),
        "next launch remained blocked after remapping");
}

void Bindings() {
  Input input;
  auto custom = input.Mapping();
  // 首版偏好直接写入 SDL2 键码和按钮序号加一。使用原始数值检验升级兼容性。
  constexpr std::array<SDL_Keycode, 16> saved_keys{
      'w', 'd', 's', 'a', 'q',        'e',        'i', 'l',
      'k', 'j', 'u', 'o', 0x40000050, 0x4000004f, 'r', 'y'};
  constexpr std::array<int, 12> saved_buttons{12, 15, 13, 14, 10,    11,
                                              4,  2,  1,  3,  0x100, 0x101};
  Check(std::equal(saved_keys.begin(), saved_keys.end(), custom.keys.begin()) &&
            std::equal(saved_buttons.begin(), saved_buttons.end(),
                       custom.buttons.begin()),
        "default bindings changed their saved numeric values");
  Check(!custom.buttons[12] && !custom.buttons[13], "unassigned slide buttons");
  custom.keys[0] = SDLK_Z;
  custom.buttons[0] = 0;
  input.SetMapping(custom);
  Check(input.Mapping().buttons[0] == 0, "unbound gamepad button lost");
  Expect(input.Process(Key(SDLK_Z), kPlaying), SDLK_W, SDL_EVENT_KEY_DOWN,
         "keyboard remap");
  Check(input.Process(Key(SDLK_Z, true, 0, true), kPlaying).empty(),
        "mapped key repeated");
  Check(input.Process(Key(SDLK_Z), kPlaying).empty(), "duplicate key down");
  Check(input.Process(Key(SDLK_W), kPlaying).empty(), "old keyboard binding");
  Check(input.Process(Button(10, SDL_GAMEPAD_BUTTON_DPAD_UP), kPlaying).empty(),
        "old pad binding");
  Expect(input.Process(Key(SDLK_Z, false), kPlaying), SDLK_W, SDL_EVENT_KEY_UP,
         "keyboard release");
  for (auto reserved : {SDLK_F2, SDLK_F3, SDLK_F4, SDLK_F7, SDLK_F11,
                        SDLK_ESCAPE, SDLK_CAPSLOCK, SDLK_PAUSE, SDLK_SCROLLLOCK,
                        SDLK_NUMLOCKCLEAR, SDLK_D}) {
    auto bad = custom;
    bad.keys[0] = reserved;
    input.SetMapping(bad);
    Check(input.Status().find("冲突") != std::string::npos &&
              input.Mapping().keys == custom.keys,
          "reserved key");
  }
  for (auto b : {SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK,
                 SDL_GAMEPAD_BUTTON_GUIDE}) {
    auto bad = custom;
    bad.buttons[0] = int(b) + 1;
    input.SetMapping(bad);
    Check(input.Mapping().buttons == custom.buttons, "reserved pad button");
  }
  auto duplicate = custom;
  duplicate.buttons[0] = custom.buttons[1];
  input.SetMapping(duplicate);
  Check(input.Mapping().buttons == custom.buttons,
        "overlapping controller binding");
  auto old = custom;
  old.buttons[12] = int(SDL_GAMEPAD_BUTTON_BACK) + 1;
  old.buttons[13] = int(SDL_GAMEPAD_BUTTON_START) + 1;
  Input previous(old);
  Check(previous.Mapping().keys == custom.keys &&
            previous.Mapping().buttons == custom.buttons,
        "legacy migration");
  Expect(
      input.Process(Button(2, SDL_GAMEPAD_BUTTON_SOUTH), InputContext::kMenu),
      SDLK_RETURN, SDL_EVENT_KEY_DOWN, "menu confirm");
  Expect(input.Process(Button(2, SDL_GAMEPAD_BUTTON_START), kPlaying),
         SDLK_SPACE, SDL_EVENT_KEY_DOWN, "game pause");
  Expect(input.Process(Button(2, SDL_GAMEPAD_BUTTON_BACK), kPlaying),
         SDLK_ESCAPE, SDL_EVENT_KEY_DOWN, "game back");
  Check(input.Process(Key(SDLK_F3, true, SDL_KMOD_CTRL), kPlaying).empty() &&
            input.Opened(),
        "editor open");
  Check(input.Process(Key(SDLK_RETURN), InputContext::kMenu).empty(),
        "editor keyboard leak");
  Check(input.Process(Button(2, SDL_GAMEPAD_BUTTON_SOUTH), InputContext::kMenu)
            .empty(),
        "editor pad leak");
  Check(input.Process(Key(SDLK_ESCAPE), InputContext::kMenu).empty() &&
            input.Opened(),
        "capture cancellation should return to editor");
  Check(input.Process(Key(SDLK_ESCAPE), InputContext::kMenu).empty() &&
            !input.Opened(),
        "editor close");
}

// 使用不经过圆形限幅的 HID 字节对，检查初触、方向、离手及恢复，不依赖实体手柄。
void ArcadeControls() {
  Input input;
  input.SetArcadeController(true, {});
  const auto left = SDL_GAMEPAD_AXIS_LEFTX;
  const auto right = SDL_GAMEPAD_AXIS_RIGHTX;
  for (auto y : {SDL_GAMEPAD_AXIS_LEFTY, SDL_GAMEPAD_AXIS_RIGHTY})
    Check(input.Process(Stick(42, y, -32768), kPlaying).empty(),
          "unpaired slider generated an input");
  auto x = [&](SDL_GamepadAxis axis, int bits) {
    return input.Process(Stick(42, axis, (bits << 8) - 32768), kPlaying);
  };
  Check(x(left, 1).empty() && input.ArcadeTouch(), "slider contact");
  Check(x(left, 3).empty() && !input.ArcadeTouch(), "contact width jitter");
  Expect(x(left, 2), SDLK_E, SDL_EVENT_KEY_DOWN, "slider moved right");
  Check(x(left, 4).empty(), "moving in same direction retriggered slide");
  Check(x(right, 8).empty() && input.ArcadeTouch(), "second slider contact");
  Expect(x(right, 4), SDLK_U, SDL_EVENT_KEY_DOWN, "second slider moved left");
  const auto reverse = x(left, 2);
  Check(reverse.size() == 2 && reverse[0].key == SDLK_E &&
            reverse[0].type == SDL_EVENT_KEY_UP && reverse[1].key == SDLK_Q &&
            reverse[1].type == SDL_EVENT_KEY_DOWN,
        "slider reversal edge order");
  Expect(x(right, 0), SDLK_U, SDL_EVENT_KEY_UP, "second slider release");
  Expect(input.Process(Focus(false), kPlaying), SDLK_Q, SDL_EVENT_KEY_UP,
         "slider release at focus loss");
  input.Process(Focus(true), kPlaying);
  Check(x(left, 4).empty() && !input.ArcadeTouch(), "held slider refocused");
  Check(x(left, 0).empty() && x(left, 8).empty() && input.ArcadeTouch(),
        "slider failed to rearm");
  Expect(x(left, 4), SDLK_Q, SDL_EVENT_KEY_DOWN, "slider after rearm");
  input.SetArcadeController(false, {});
  Expect(input.Process(Stick(42, SDL_GAMEPAD_AXIS_LEFTY, 32000), kPlaying),
         SDLK_Q, SDL_EVENT_KEY_UP, "slider mode did not release a direction");
  Expect(input.Process(Stick(42, left, 24000), kPlaying), SDLK_E,
         SDL_EVENT_KEY_DOWN, "normal stick not restored");
}

// 使用用户 ROM 中实测的弧形限幅点。相同掩码可能对应多个驱动值。
void ArcadeRom(const fs::path& root) {
  ArcadeSlider slider;
  Check(slider.Load(root), "missing ROM slider calibration");
  Check(slider.Contacts(-23078, -23260) == 0 &&
            slider.Contacts(-22988, -23351) == 1 &&
            slider.Contacts(-23170, -23170) == 0x100 &&
            slider.Contacts(-26437, 19359) == 0xed00 &&
            slider.Contacts(-24865, 21340) == 0xed00 &&
            slider.Contacts(0, 0) == 0,
        "touch slider ROM coordinates");
}

void HeldSources() {
  Input input;
  const auto pad_up = SDL_GAMEPAD_BUTTON_DPAD_UP;
  Expect(input.Process(Key(SDLK_W), kPlaying), SDLK_W, SDL_EVENT_KEY_DOWN,
         "W pressed");
  Check(input.Process(Key(SDLK_W, true, 0, true), kPlaying).empty(),
        "keyboard repeat");
  Check(input.Process(Button(91, pad_up), kPlaying).empty(),
        "controller retriggered W");
  Check(input.Process(Key(SDLK_W, false), kPlaying).empty(),
        "keyboard broke controller hold");
  Expect(input.Process(Button(91, pad_up, false), kPlaying), SDLK_W,
         SDL_EVENT_KEY_UP, "last controller release");
  Expect(input.Process(Button(91, pad_up), kPlaying), SDLK_W,
         SDL_EVENT_KEY_DOWN, "controller pressed");
  Check(input.Process(Key(SDLK_W), kPlaying).empty(),
        "W retriggered controller");
  Check(input.Process(Button(91, pad_up, false), kPlaying).empty(),
        "controller broke keyboard hold");
  Expect(input.Process(Key(SDLK_W, false), kPlaying), SDLK_W, SDL_EVENT_KEY_UP,
         "last keyboard release");
  Expect(input.Process(Button(91, pad_up), kPlaying), SDLK_W,
         SDL_EVENT_KEY_DOWN, "pad 1 pressed");
  Check(input.Process(Button(92, pad_up), kPlaying).empty(),
        "pad 2 retriggered");
  Check(input.Process(Disconnect(91), kPlaying).empty(),
        "pad 1 disconnect broke pad 2 hold");
  Expect(input.Process(Disconnect(92), kPlaying), SDLK_W, SDL_EVENT_KEY_UP,
         "pad 2 disconnect");
  for (auto axis : {SDL_GAMEPAD_AXIS_LEFTY, SDL_GAMEPAD_AXIS_RIGHTY})
    Check(input.Process(Stick(91, axis, 30800), kPlaying).empty(),
          "non-horizontal axis");
  Expect(input.Process(Stick(91, SDL_GAMEPAD_AXIS_LEFTX, -9200), kPlaying),
         SDLK_Q, SDL_EVENT_KEY_DOWN, "left slide");
  Check(
      input.Process(Stick(91, SDL_GAMEPAD_AXIS_LEFTX, -7900), kPlaying).empty(),
      "threshold jitter");
  Check(input.Process(Button(91, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), kPlaying)
            .empty(),
        "slide overlap");
  Check(input.Process(Stick(91, SDL_GAMEPAD_AXIS_LEFTX, 0), kPlaying).empty(),
        "stick cleared digital slide");
  Expect(input.Process(Button(91, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false),
                       kPlaying),
         SDLK_Q, SDL_EVENT_KEY_UP, "digital slide release");
  Expect(input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, 26000), kPlaying),
         SDLK_O, SDL_EVENT_KEY_DOWN, "right slide");
  auto flip =
      input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, -26000), kPlaying);
  Check(flip.size() == 2 && flip[0].type == SDL_EVENT_KEY_UP &&
            flip[0].key == SDLK_O && flip[1].type == SDL_EVENT_KEY_DOWN &&
            flip[1].key == SDLK_U,
        "stick reversal order");
  Expect(input.Process(Disconnect(92), kPlaying), SDLK_U, SDL_EVENT_KEY_UP,
         "disconnect stick");
  input.Process(Key(SDLK_W), kPlaying);
  input.Process(Button(91, pad_up), kPlaying);
  input.Process(Stick(92, SDL_GAMEPAD_AXIS_LEFTX, 26000), kPlaying);
  auto lost = Focus(false);
  lost.window.timestamp = kTimestamp;
  auto out = input.Process(lost, kPlaying);
  Check(out.size() == 2 && out[0].type == SDL_EVENT_KEY_UP &&
            out[1].type == SDL_EVENT_KEY_UP,
        "focus release");
  Check(out[0].timestamp == kTimestamp && out[1].timestamp == kTimestamp,
        "focus loss delayed key releases");
  Check(input.Process(Disconnect(91), kPlaying).empty(),
        "duplicate focus release");
  Check(input.Process(Key(SDLK_W), kPlaying).empty(), "background note");
  Check(input.Process(Key(SDLK_F2), InputContext::kMovie).empty(),
        "background style change");
  Check(input.Process(Key(SDLK_F3, true, SDL_KMOD_CTRL), kPlaying).empty() &&
            !input.Opened(),
        "background editor");
  Check(
      input.Process(Button(92, SDL_GAMEPAD_BUTTON_START), InputContext::kPaused)
          .empty(),
      "background resume");
  Check(input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, 24500), kPlaying)
            .empty(),
        "background slide");
  Check(input.Process(Focus(true), kPlaying).empty(),
        "focus gain generated input");
  Check(input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, 24700), kPlaying)
            .empty(),
        "held stick after focus");
  Check(input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, 0), kPlaying).empty(),
        "stick centering after focus");
  Expect(input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, 22000), kPlaying),
         SDLK_O, SDL_EVENT_KEY_DOWN, "stick rearmed");
  Check(input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, 21500),
                      InputContext::kPaused)
                .empty() &&
            input.TakeRhythmInput().down == (1 << 11),
        "pause released held slide");
  Check(input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, 22000), kPlaying)
            .empty(),
        "held stick after pause");
  auto reversed =
      input.Process(Stick(92, SDL_GAMEPAD_AXIS_RIGHTX, -20000), kPlaying);
  Check(reversed.size() == 2 && reversed[0].type == SDL_EVENT_KEY_UP &&
            reversed[0].key == SDLK_O &&
            reversed[1].type == SDL_EVENT_KEY_DOWN && reversed[1].key == SDLK_U,
        "reversed stick after pause");
  Expect(input.Process(Disconnect(92), kPlaying), SDLK_U, SDL_EVENT_KEY_UP,
         "rearmed stick unplug");
  Expect(input.Process(Key(SDLK_W), kPlaying), SDLK_W, SDL_EVENT_KEY_DOWN,
         "keyboard after focus");
  Expect(input.Process(Key(SDLK_F3, true, SDL_KMOD_CTRL), kPlaying), SDLK_W,
         SDL_EVENT_KEY_UP, "editor interrupted hold");
}

void LiveShortcuts() {
  Input input;
  constexpr auto movie = InputContext::kMovie, cast = InputContext::kCast;
  for (auto context : {movie, kPlaying, InputContext::kPaused, cast}) {
    for (auto k : {SDLK_F2, SDLK_F3, SDLK_F4, SDLK_F7}) {
      Expect(input.Process(Key(k), context), k, SDL_EVENT_KEY_DOWN,
             "keyboard Live shortcut");
      Expect(input.Process(Key(k, false), context), k, SDL_EVENT_KEY_UP,
             "keyboard Live release");
    }
  }
  // A press can change context before the matching release arrives.
  auto rb = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
  Expect(input.Process(Button(3, rb), movie), SDLK_F4, SDL_EVENT_KEY_DOWN,
         "open wardrobe");
  Check(input.Process(Button(3, rb), cast).empty(),
        "held shoulder turned a page");
  Expect(input.Process(Button(3, rb, false), cast), SDLK_F4, SDL_EVENT_KEY_UP,
         "changed key on release");
  Expect(input.Process(Button(3, rb), cast), SDLK_PAGEDOWN, SDL_EVENT_KEY_DOWN,
         "wardrobe page");
  Expect(input.Process(Button(3, rb, false), movie), SDLK_PAGEDOWN,
         SDL_EVENT_KEY_UP, "page release after close");
  Check(input.Process(Key(SDLK_F3, true, SDL_KMOD_CTRL), cast).empty() &&
            !input.Opened(),
        "editor behind Cast popup");
  const auto left = SDL_GAMEPAD_BUTTON_DPAD_LEFT;
  Expect(input.Process(Button(3, left), cast), SDLK_LEFT, SDL_EVENT_KEY_DOWN,
         "cast left");
  Expect(input.Process(Key(SDLK_LEFT), kPlaying), SDLK_LEFT, SDL_EVENT_KEY_DOWN,
         "slide after cast");
  Check(input.Process(Button(3, left, false), kPlaying).empty(),
        "cast navigation released a live slide");
  Expect(input.Process(Key(SDLK_LEFT, false), kPlaying), SDLK_LEFT,
         SDL_EVENT_KEY_UP, "real slide release");
}

// 暂停保留仍在按住的演奏来源。Start 和 F2 等导航键归按下时的页面所有，直到抬起或失焦。
void InterruptedShortcuts() {
  Input input;
  constexpr auto pause = InputContext::kPaused, movie = InputContext::kMovie;
  const auto start = SDL_GAMEPAD_BUTTON_START, x = SDL_GAMEPAD_BUTTON_WEST;
  Expect(input.Process(Key(SDLK_W), kPlaying), SDLK_W, SDL_EVENT_KEY_DOWN,
         "hold before Start");
  Expect(input.Process(Button(7, start), kPlaying), SDLK_SPACE,
         SDL_EVENT_KEY_DOWN, "pause on held lane");
  auto released = input.Process(Button(7, start, false), pause);
  Expect(released, SDLK_SPACE, SDL_EVENT_KEY_UP,
         "pause discarded Start release");
  auto sample = input.TakeRhythmInput();
  Check(sample.down == 1 && sample.slots == 1 && !sample.Changed(),
        "pause discarded or re-pressed held key");
  Check(input.Process(Key(SDLK_W), kPlaying).empty(),
        "hold before paused keyup");
  auto up = Key(SDLK_W, false);
  up.key.timestamp = 31415;
  auto once = input.Process(up, pause);
  Expect(once, SDLK_W, SDL_EVENT_KEY_UP, "duplicate release on entering pause");
  Check(once[0].timestamp == up.key.timestamp, "pause dropped key timestamp");
  Expect(input.Process(Button(7, x), movie), SDLK_F2, SDL_EVENT_KEY_DOWN,
         "style before editor");
  input.Open();
  Check(input.Process(Button(7, x, false), movie).empty(),
        "style release leaked into editor");
  Check(input.Process(Key(SDLK_ESCAPE), movie).empty() && !input.Opened(),
        "editor did not close");
  Expect(input.Process(Button(7, x), movie), SDLK_F2, SDL_EVENT_KEY_DOWN,
         "editor left style button latched");
  Check(input.Process(Focus(false), movie).empty(),
        "focus loss triggered command");
  Check(input.Process(Button(7, x, false), movie).empty(),
        "background style released twice");
  Check(input.Process(Focus(true), movie).empty(),
        "focus restore triggered command");
  Expect(input.Process(Button(7, x), movie), SDLK_F2, SDL_EVENT_KEY_DOWN,
         "style after focus loss");
  Expect(input.Process(Button(7, x, false), movie), SDLK_F2, SDL_EVENT_KEY_UP,
         "style release after focus loss");
}

void Remapping() {
  Input input;
  const auto pad_up = SDL_GAMEPAD_BUTTON_DPAD_UP;
  Expect(input.Process(Key(SDLK_W), kPlaying), SDLK_W, SDL_EVENT_KEY_DOWN,
         "held before mapping");
  Check(input.Process(Button(12, pad_up), kPlaying).empty(),
        "pad shared hold before mapping");
  auto custom = input.Mapping();
  custom.keys[0] = SDLK_Z;
  input.SetMapping(custom);
  Check(input.Process(Key(SDLK_W, false), kPlaying).empty(),
        "rebinding broke pad hold");
  Expect(input.Process(Button(12, pad_up, false), kPlaying), SDLK_W,
         SDL_EVENT_KEY_UP, "rebinding left key held");
  Expect(input.Process(Button(12, pad_up), kPlaying), SDLK_W,
         SDL_EVENT_KEY_DOWN, "pad held before unbinding");
  custom.buttons[0] = 0;
  input.SetMapping(custom);
  Expect(input.Process(Button(12, pad_up, false), kPlaying), SDLK_W,
         SDL_EVENT_KEY_UP, "unbinding left pad held");
  SDL_Event remap{};
  remap.type = SDL_EVENT_GAMEPAD_REMAPPED;
  remap.gdevice.which = 12;
  Expect(input.Process(Button(12, SDL_GAMEPAD_BUTTON_DPAD_LEFT), kPlaying),
         SDLK_A, SDL_EVENT_KEY_DOWN, "before SDL remap");
  Check(
      input.Process(Button(13, SDL_GAMEPAD_BUTTON_DPAD_LEFT), kPlaying).empty(),
      "second pad retriggered");
  Check(input.Process(remap, kPlaying).empty(),
        "SDL remap broke second pad hold");
  Expect(input.Process(Disconnect(13), kPlaying), SDLK_A, SDL_EVENT_KEY_UP,
         "SDL remap left pad held");
  // 映射刷新时仍然偏转的摇杆需要回中，不能把轻微抖动当成新音符。
  const auto axis = SDL_GAMEPAD_AXIS_LEFTX;
  Expect(input.Process(Stick(12, axis, -17400), kPlaying), SDLK_Q,
         SDL_EVENT_KEY_DOWN, "before remap left");
  Expect(input.Process(remap, kPlaying), SDLK_Q, SDL_EVENT_KEY_UP,
         "remap left slide release");
  Check(input.Process(Stick(12, axis, -17500), kPlaying).empty(),
        "SDL remap retriggered tilted stick");
  Check(input.Process(Stick(12, axis, 0), kPlaying).empty(),
        "remapped stick centering");
  Expect(input.Process(Stick(12, axis, -17500), kPlaying), SDLK_Q,
         SDL_EVENT_KEY_DOWN, "remapped stick did not rearm");
}

// 按真实编辑器的入口和导航顺序操作。草稿不能提前进入演奏输入或存档快照。
void AssignmentDraft() {
  Input input;
  const auto original = input.Mapping();
  auto send = [&](SDL_Keycode key) {
    Check(input.Process(Key(key), InputContext::kMenu).empty(),
          "assignment leaked a menu shortcut");
  };
  input.Open();
  send(SDLK_T);
  send(SDLK_RIGHT);
  send(SDLK_T);
  send(SDLK_ESCAPE);
  Check(input.Opened() && input.Status().find("至少") != std::string::npos &&
            input.Mapping().keys == original.keys,
        "required keyboard row accepted or draft leaked");
  send(SDLK_RETURN);
  send(SDLK_I);
  send(SDLK_ESCAPE);
  Check(!input.Opened() && !input.Mapping().keys[0] &&
            input.Mapping().keys[6] == SDLK_I,
        "valid empty single slot was not committed");
  Input reloaded(input.Mapping());
  Check(!reloaded.Mapping().keys[0] &&
            reloaded.Process(Key(SDLK_UNKNOWN), kPlaying).empty(),
        "empty slot was rebound to default or unknown key");

  // 空槽抢占 D，先取消，再确认。被占用的槽应与原来的空槽交换。
  input.Open();
  send(SDLK_RETURN);
  send(SDLK_D);
  Check(input.Status().find("交换") != std::string::npos, "no conflict notice");
  send(SDLK_ESCAPE);
  send(SDLK_ESCAPE);
  Check(!input.Opened() && input.Mapping().keys[1] == SDLK_D,
        "cancelled exchange changed a slot");
  input.Open();
  send(SDLK_RETURN);
  send(SDLK_D);
  send(SDLK_RETURN);
  send(SDLK_ESCAPE);
  Check(input.Mapping().keys[0] == SDLK_D && !input.Mapping().keys[1],
        "moving a binding from an empty slot failed");
  input.Open();
  send(SDLK_R);
  send(SDLK_ESCAPE);
  send(SDLK_ESCAPE);
  Check(input.Mapping().keys[0] == SDLK_D, "cancelled reset changed bindings");
  input.Open();
  send(SDLK_R);
  send(SDLK_RETURN);
  send(SDLK_ESCAPE);
  Check(input.Mapping().keys == original.keys, "restore default failed");

  // 两个设备分开检查，错误不能用切回键盘页规避。Ctrl+F3 放弃整个草稿。
  input.Open();
  for (auto key : {SDLK_Q, SDLK_T, SDLK_RIGHT, SDLK_T, SDLK_E, SDLK_ESCAPE})
    send(key);
  Check(input.Opened() && input.Status().find("手柄") != std::string::npos,
        "empty gamepad row ignored");
  input.Process(Key(SDLK_F3, true, SDL_KMOD_CTRL), InputContext::kMenu);
  Check(!input.Opened() && input.Mapping().buttons == original.buttons,
        "discard changed active controller mapping");

  // 同一设备的现有两个槽交换，操作顺序与退出前的取消均不影响菜单导航。
  input.Open();
  for (auto key : {SDLK_RETURN, SDLK_D, SDLK_RETURN, SDLK_ESCAPE})
    send(key);
  Check(input.Mapping().keys[0] == SDLK_D && input.Mapping().keys[1] == SDLK_W,
        "occupied keyboard slots did not swap");
  input.Open();
  send(SDLK_RETURN);
  input.Process(Focus(false), InputContext::kMenu);
  input.Process(Focus(true), InputContext::kMenu);
  send(SDLK_Z);
  send(SDLK_ESCAPE);
  Check(!input.Opened() && input.Mapping().keys[0] == SDLK_D,
        "focus loss did not cancel capture");
}

// 原版键表放行小键盘和主键盘 Enter、空格以及修饰键。这些绑定只作用于演奏页面。
void AssignmentKeys() {
  for (auto key :
       {SDLK_RETURN, SDLK_KP_ENTER, SDLK_SPACE, SDLK_LCTRL, SDLK_TAB}) {
    Input input;
    input.Open();
    for (auto pressed :
         {SDL_Keycode(SDLK_RETURN), SDL_Keycode(key), SDL_Keycode(SDLK_ESCAPE)})
      input.Process(Key(pressed), InputContext::kMenu);
    Check(!input.Opened() && input.Mapping().keys[0] == key,
          "permitted key was not captured");
    Expect(input.Process(Key(key), kPlaying), SDLK_W, SDL_EVENT_KEY_DOWN,
           "gameplay key also fired a shortcut");
    Expect(input.Process(Key(key, false), kPlaying), SDLK_W, SDL_EVENT_KEY_UP,
           "gameplay key not released");
    Expect(input.Process(Key(key), InputContext::kMenu), key,
           SDL_EVENT_KEY_DOWN, "gameplay mapping changed menu navigation");
  }
}

// 校验原版横向槽、两列合键和共享按住来源。单次物理事件的所有虚拟键必须同一时间戳。
void MultiPress() {
  Input input;
  constexpr unsigned masks[]{9, 5, 3, 12, 10, 6, 13, 11, 7, 14, 15};
  for (int slot = 16; slot < InputMapping::kSlotCount; ++slot) {
    auto mapping = InputMapping::Defaults();
    mapping.keys[slot] = SDLK_Z;
    input.SetMapping(mapping);
    const unsigned expected = masks[(slot - 16) / 2] << (slot % 2 ? 6 : 0);
    for (bool down : {true, false}) {
      auto command = Key(SDLK_Z, down);
      command.key.timestamp = 8765;
      unsigned got = 0;
      for (const auto& event : input.Process(command, kPlaying)) {
        Check(event.timestamp == 8765 &&
                  event.type == (down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP),
              "multi-press edge or timestamp changed");
        for (int lane = 0; lane < 16; ++lane)
          if (kLaneKeys[lane] == event.key)
            got |= 1u << lane;
      }
      Check(got == expected, "multi-press row emitted wrong lanes");
    }
  }
  auto mapping = InputMapping::Defaults();
  mapping.keys[16] = SDLK_Z;
  mapping.buttons[11] = 0;
  mapping.buttons[36] = InputMapping::kRightTrigger;
  input.SetMapping(mapping);
  Expect(input.Process(Key(SDLK_W), kPlaying), SDLK_W, SDL_EVENT_KEY_DOWN,
         "single before chord");
  Expect(input.Process(Key(SDLK_Z), kPlaying), SDLK_A, SDL_EVENT_KEY_DOWN,
         "duplicate chord edge");
  const auto rt = SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
  Check(input.Process(Stick(1, rt, 21000), kPlaying).size() == 2,
        "trigger and keyboard chord were not merged");
  Check(input.Process(Key(SDLK_Z, false), kPlaying).empty(),
        "chord released another source");
  Check(input.Process(Disconnect(1), kPlaying).size() == 3,
        "pad chord unplug leaked a lane");
  Expect(input.Process(Key(SDLK_W, false), kPlaying), SDLK_W, SDL_EVENT_KEY_UP,
         "chord released single early");
}

// 一次暂停中，旧来源可减少，不能增加。菜单方向键、确认键仍使用原始导航映射。
void PausedSources() {
  constexpr auto pause = InputContext::kPaused;
  constexpr auto up = SDL_GAMEPAD_BUTTON_DPAD_UP;
  constexpr auto face = SDL_GAMEPAD_BUTTON_SOUTH;
  auto mapping = InputMapping::Defaults();
  mapping.keys[16] = SDLK_Z;
  Input input(mapping);
  input.Process(Key(SDLK_Z), kPlaying);
  input.Process(Button(2, up), kPlaying);
  input.Process(Key(SDLK_W), kPlaying);
  input.Process(Button(3, face), kPlaying);
  const auto initial = input.TakeRhythmInput();
  Check(initial.slots == (1u | (1u << 16) | (1u << 5)), "Initial mixed hold");
  Check(input.Process(Button(3, face), pause).empty(),
        "Held face activated pause item");
  Check(input.Process(Key(SDLK_W, false), pause).empty(),
        "Keyboard released pad owner during pause");
  Expect(input.Process(Button(3, face, false), pause), SDLK_K, SDL_EVENT_KEY_UP,
         "Paused face was not released");
  Expect(input.Process(Button(3, face), pause), SDLK_RETURN, SDL_EVENT_KEY_DOWN,
         "Pause confirm did not use navigation");
  Expect(input.Process(Button(3, face, false), kPlaying), SDLK_RETURN,
         SDL_EVENT_KEY_UP, "Unpaused confirmation key release changed lanes");
  auto s = input.TakeRhythmInput();
  Check(s.slots == (1u | (1u << 16)) && s.down == 9 && !s.Changed(),
        "Resume added or discarded mixed sources");
  Expect(input.Process(Key(SDLK_Z, false), pause), SDLK_A, SDL_EVENT_KEY_UP,
         "Paused remapped chord released wrong lane");
  Expect(input.Process(Key(SDLK_Z), pause), SDLK_Z, SDL_EVENT_KEY_DOWN,
         "Paused key should reach menu only");
  Expect(input.Process(Button(3, up), pause), SDLK_UP, SDL_EVENT_KEY_DOWN,
         "Pause navigation lost second controller");
  Expect(input.Process(Disconnect(2), pause), SDLK_W, SDL_EVENT_KEY_UP,
         "Disconnected hold survived pause");
  input.Process(Key(SDLK_SPACE), pause);
  s = input.TakeRhythmInput();
  Check(!s.down && !s.slots && !s.Changed(),
        "Paused replacement restored a released HOLD");
  Check(input.Process(Key(SDLK_Z, true, 0, true), kPlaying).empty(),
        "Paused chord leaked from key repeat");
  input.Process(Key(SDLK_Z, false), kPlaying);
  Expect(input.Process(Button(3, up, false), kPlaying), SDLK_UP,
         SDL_EVENT_KEY_UP, "Second controller release changed after resume");
  Check(!input.TakeRhythmInput().Changed(),
        "Release of paused input changed rhythm state");
}

// 扳机和摇杆按来源分别持有。暂停期间反向、松开再偏转不能向下一帧补发滑动。
void PausedAxes() {
  constexpr auto pause = InputContext::kPaused;
  constexpr auto axis = SDL_GAMEPAD_AXIS_LEFTX;
  constexpr auto trigger = SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
  Input input;
  input.Process(Stick(8, axis, -23000), kPlaying);
  input.Process(Stick(8, trigger, 21000), kPlaying);
  auto initial = input.TakeRhythmInput();
  input.Process(Stick(8, axis, -7100), pause);
  input.Process(Stick(8, trigger, 6800), pause);
  auto s = input.TakeRhythmInput();
  Check(s.down == initial.down && s.slots == initial.slots && !s.Changed(),
        "Paused axis or trigger lost at hysteresis threshold");
  Expect(input.Process(Stick(8, axis, 18000), pause), SDLK_Q, SDL_EVENT_KEY_UP,
         "Paused axis reversal created a fresh edge");
  Expect(input.Process(Stick(8, trigger, 0), pause), SDLK_U, SDL_EVENT_KEY_UP,
         "Paused trigger release");
  input.Process(Stick(8, trigger, 21000), pause);
  input.Process(Stick(8, axis, 0), pause);
  input.Process(Stick(8, axis, -21000), pause);
  input.Process(Stick(8, trigger, 22000), kPlaying);
  input.Process(Stick(8, axis, -21500), kPlaying);
  s = input.TakeRhythmInput();
  Check(!s.down && !s.slots && !s.Changed(),
        "Paused axes reactivated on resume");
  input.Process(Stick(8, axis, 0), kPlaying);
  input.Process(Stick(8, trigger, 0), kPlaying);
  input.Process(Stick(8, axis, -22000), kPlaying);
  input.Process(Stick(8, trigger, 22000), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.fresh == initial.slots && s.down == initial.down,
        "Axes did not rearm");
  Input arcade;
  arcade.SetArcadeController(true, {});
  arcade.Process(Stick(46, SDL_GAMEPAD_AXIS_LEFTY, -32768), kPlaying);
  auto move = [&](int bits, InputContext context) {
    return arcade.Process(Stick(46, axis, (bits << 8) - 32768), context);
  };
  move(1, kPlaying);
  move(2, kPlaying);
  initial = arcade.TakeRhythmInput();
  move(4, pause);
  s = arcade.TakeRhythmInput();
  Check(initial.down && s.down == initial.down && !s.Changed() &&
            !arcade.ArcadeTouch(),
        "Paused arcade continuity");
  Expect(move(2, pause), SDLK_E, SDL_EVENT_KEY_UP, "Paused arcade reversal");
  move(1, kPlaying);
  Check(!arcade.TakeRhythmInput().down && !arcade.ArcadeTouch(),
        "Arcade reversal leaked after resume");
}

// 演奏短按可能在同轮切页前已经松开。清空的是累积边沿，不能只看当前持键。
void PausedInterrupts() {
  constexpr auto pause = InputContext::kPaused;
  Input input;
  std::vector<SDL_KeyboardEvent> out;
  for (auto context : {pause, InputContext::kMenu, InputContext::kResult,
                       InputContext::kCast}) {
    input.Process(Key(SDLK_W), kPlaying);
    input.Process(Key(SDLK_W, false), kPlaying);
    input.Process(Key(SDLK_SPACE), context);
    Check(!input.TakeRhythmInput().Changed(),
          "Short tap crossed a pause or page boundary");
  }
  input.Process(Key(SDLK_I), kPlaying);
  input.Process(Key(SDLK_I, false), kPlaying);
  input.ReleaseAll(out);
  Check(out.empty() && !input.TakeRhythmInput().Changed(),
        "Short tap crossed retry");
  input.Process(Key(SDLK_W), kPlaying);
  input.Process(Key(SDLK_SPACE), pause);
  Expect(input.Process(Focus(false), pause), SDLK_W, SDL_EVENT_KEY_UP,
         "Paused focus loss");
  input.Process(Focus(true), pause);
  Check(!input.TakeRhythmInput().down, "Focus restored a paused key");
  input.Process(Key(SDLK_W), kPlaying);
  Expect(input.Process(Key(SDLK_F3, true, SDL_KMOD_CTRL), pause), SDLK_W,
         SDL_EVENT_KEY_UP, "Paused remap retained a held key");
  input.Process(Key(SDLK_ESCAPE), pause);
  Check(!input.TakeRhythmInput().down, "Remap reactivated a paused key");
  input.Process(Key(SDLK_W), kPlaying);
  input.Process(Key(SDLK_SPACE), pause);
  input.ReleaseAll(out);
  Expect(out, SDLK_W, SDL_EVENT_KEY_UP, "Retry retained a paused hold");
  const auto s = input.TakeRhythmInput();
  Check(!s.down && !s.slots && !s.Changed(), "Retry inherited paused input");
}

// 逐槽复核原版 defaults.csv 和 channels.csv。前三十八个来源是配置槽，
// 同一槽无论由哪一台设备激活都不能多算一次。
void SourceLayout() {
  const auto defaults = InputMapping::Defaults();
  constexpr SDL_Keycode keys[] = {
      SDLK_W, SDLK_I, SDLK_A,    SDLK_J, SDLK_S, SDLK_K, SDLK_D,     SDLK_L,
      SDLK_Q, SDLK_U, SDLK_LEFT, SDLK_R, SDLK_E, SDLK_O, SDLK_RIGHT, SDLK_Y};
  constexpr int masks[] = {1,  8,  4, 2,  16, 32, 9,  5, 3,
                           12, 10, 6, 13, 11, 7,  14, 15};
  int original = 0;
  for (int mask : masks) {
    const int columns = mask == 16 || mask == 32 ? 4 : 2;
    for (int column = 0; column < columns; ++column, ++original) {
      uint64_t bit = uint64_t{1} << original;
      if (original < 16) {
        const auto it = std::find(defaults.keys.begin(), defaults.keys.end(),
                                  keys[original]);
        Check(it != defaults.keys.end() &&
                  InputMapping::SourceSlots(
                      uint64_t{1} << (it - defaults.keys.begin())) == bit,
              "Default keyboard slot changed");
      } else {
        Check(InputMapping::SourceSlots(bit) == bit &&
                  !defaults.keys[original] && !defaults.buttons[original],
              "Chord slot was moved or bound by default");
      }
      for (int lane = 0; lane < 6; ++lane)
        Check(
            bool(InputMapping::Sources(lane) & bit) == bool(mask & (1 << lane)),
            "Original source projected onto wrong channel");
    }
  }
  Check(original == 38 && !InputMapping::Sources(-1) &&
            !InputMapping::Sources(6) &&
            InputMapping::SourceSlots(~uint64_t{}) == (uint64_t{1} << 38) - 1,
        "Invalid canonical source range");
  for (int lane = 0; lane < 6; ++lane)
    Check(std::popcount(InputMapping::Sources(lane)) == (lane < 4 ? 16 : 4),
          "Wrong original source count");
}

// 三份输入参考表均为无转义的 UTF-8 CSV。最后一个字段可能为空。
std::vector<std::vector<std::string>> InputTable(const fs::path& file,
                                                 size_t rows, size_t columns) {
  std::ifstream stream(file);
  std::string row;
  Check(bool(std::getline(stream, row)), "Missing input reference table");
  std::vector<std::vector<std::string>> result;
  while (std::getline(stream, row)) {
    if (!row.empty() && row.back() == '\r')
      row.pop_back();
    std::istringstream fields(row + ',');
    auto& values = result.emplace_back();
    for (std::string field; std::getline(fields, field, ',');)
      values.push_back(field);
    Check(values.size() == columns, "Wrong input reference column count");
  }
  Check(result.size() == rows, "Wrong input reference row count");
  return result;
}

// 对照原版设备表注入键盘和已确认的手柄键。0x9a 等四个未确认的查询码不推断。
void DefaultSources(const fs::path& file) {
  constexpr int buttons[] = {
      SDL_GAMEPAD_BUTTON_DPAD_UP,       SDL_GAMEPAD_BUTTON_DPAD_DOWN,
      SDL_GAMEPAD_BUTTON_DPAD_LEFT,     SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
      SDL_GAMEPAD_BUTTON_NORTH,         SDL_GAMEPAD_BUTTON_WEST,
      SDL_GAMEPAD_BUTTON_SOUTH,         SDL_GAMEPAD_BUTTON_EAST,
      SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER};
  Input input;
  int index = 0;
  for (const auto& row : InputTable(file, 38, 9)) {
    int slot = std::stoi(row[0]), button = std::stoi(row[3]);
    Check(slot == index++, "Unexpected default source slot");
    if (slot >= 16) {
      Check(button == 65535 && row[6] == "65535" &&
                !input.Mapping().keys[slot] && !input.Mapping().buttons[slot],
            "Original unbound chord differs");
      continue;
    }
    const uint64_t bit = uint64_t{1} << slot;
    SDL_Keycode key = row[7] == "←"   ? SDLK_LEFT
                      : row[7] == "→" ? SDLK_RIGHT
                                      : SDL_GetKeyFromName(row[7].c_str());
    input.Process(Key(key), kPlaying);
    Check(input.TakeRhythmInput().fresh == bit, "Original keyboard slot");
    input.Process(Key(key, false), kPlaying);
    Check(input.TakeRhythmInput().released == bit, "Original keyboard release");
    if (row[5] == "-1")
      continue;
    Check(button >= 0 && button < 12, "Unexpected original button code");
    auto axis = button == 10 ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER
                             : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
    input.Process(
        button < 10 ? Button(8, buttons[button]) : Stick(8, axis, 32767),
        kPlaying);
    Check(input.TakeRhythmInput().fresh == bit, "Original gamepad slot");
    input.Process(
        button < 10 ? Button(8, buttons[button], false) : Stick(8, axis, 0),
        kPlaying);
    Check(input.TakeRhythmInput().released == bit, "Original gamepad release");
  }
}

// 复算原版自动校准的三轮样本，保留超窗、重复确认和没有按键的轮次。
void CalibrationReference(const fs::path& file) {
  using menu_settings::TimingAdjust;
  for (const auto& row : InputTable(file, 8, 8)) {
    TimingAdjust timing;
    for (int round = 1; round <= TimingAdjust::kRounds; ++round) {
      std::istringstream taps(row[round]);
      for (std::string entry; std::getline(taps, entry, '|');) {
        timing.Advance(std::stoi(entry) - timing.ElapsedUs(), true);
      }
      timing.Advance(TimingAdjust::kEndUs - timing.ElapsedUs(), false);
      Check(!timing.Finished() && timing.Round() == round,
            "Calibration round closed early");
      timing.Advance(1, false);
    }
    Check(timing.Finished() && timing.Valid() == std::stoi(row[4]) &&
              timing.ResultMs() == std::stoi(row[7]),
          "Three-round calibration mismatch");
  }
}

// 提示音阈值与确认窗各自独立。首次有效点击不能被后来的点击覆盖。
void Calibration() {
  menu_settings::TimingAdjust timing;
  Check(!timing.Advance(547'999, false) && timing.Advance(1, false) &&
            !timing.Advance(481'999, false) && timing.Advance(1, false),
        "Calibration metronome");
  timing.Advance(1'849'999 - timing.ElapsedUs(), true);
  Check(!timing.Taken(), "Calibration accepted an early tap");
  timing.Advance(1, true);
  timing.Advance(150'000, true);
  Check(timing.Taken() && timing.Valid() == 1 && timing.ResultMs() == -150,
        "Calibration first valid tap");
  timing.Advance(400'001, false);
  timing.Advance(2'400'001, false);
  timing.Advance(2'150'000, true);
  timing.Advance(250'001, false);
  Check(timing.Finished() && timing.Valid() == 2 && timing.ResultMs() == -18,
        "Calibration window or rounding");
}

// 原版八个判定通道按右、下、上、左和双滑排列。按位交叉核对两份独立导出表。
void CheckReferences(const fs::path& directory) {
  DefaultSources(directory / "defaults.csv");
  CalibrationReference(directory / "latency/calibration.csv");
  constexpr int lanes[] = {1, 2, 0, 3, 4, 5, 4, 5};
  std::array<uint64_t, 8> masks{};
  for (const auto& row : InputTable(directory / "sources.csv", 80, 10)) {
    int channel = std::stoi(row[0]), slot = std::stoi(row[2]);
    auto bit = std::stoull(row[6], nullptr, 0);
    Check(slot >= 0 && slot < 38 && bit == (uint64_t{1} << slot) &&
              !(masks.at(channel) & bit),
          "Invalid original source bit");
    masks.at(channel) |= bit;
  }
  int index = 0;
  for (const auto& row : InputTable(directory / "channels.csv", 8, 7)) {
    int channel = std::stoi(row[0]);
    Check(channel == index++, "Unexpected channel order");
    std::istringstream slots(row[5]);
    uint64_t mask = 0;
    for (int slot; slots >> slot;) {
      Check(slot >= 0 && slot < 38, "Invalid original channel slot");
      mask |= uint64_t{1} << slot;
    }
    Check(
        mask == masks[channel] && mask == InputMapping::Sources(lanes[channel]),
        "Original input channel mask differs");
  }
}

// 同方向的物理来源与逻辑按键是两层状态。W 和十字键上同槽，I 和面键上另占一槽。
void RhythmSources() {
  auto map = InputMapping::Defaults();
  map.keys[16] = SDLK_Z;
  map.keys[36] = SDLK_C;
  Input input(map);
  input.Process(Key(SDLK_W), kPlaying);
  input.Process(Button(13, SDL_GAMEPAD_BUTTON_DPAD_UP), kPlaying);
  auto s = input.TakeRhythmInput();
  Check(s.down == 1 && s.pressed == 1 && s.fresh == 1 && s.slots == 1,
        "Shared slot submitted twice");
  input.Process(Key(SDLK_W, false), kPlaying);
  Check(!input.TakeRhythmInput().Changed(), "Shared slot released too early");
  input.Process(Button(13, SDL_GAMEPAD_BUTTON_NORTH), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.down == 65 && s.pressed == 64 && s.fresh == 2 && s.slots == 3,
        "New source on a held direction did not retrigger");
  input.Process(Button(13, SDL_GAMEPAD_BUTTON_NORTH), kPlaying);
  Check(!input.TakeRhythmInput().Changed(), "Duplicate pad packet retriggered");
  // 虚拟 W 已经按住，组合键仍应给出上、左两个新方向。
  input.Process(Key(SDLK_Z), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.pressed == 9 && s.down == 73 && s.fresh == (1ULL << 16) &&
            s.slots == (3 | s.fresh),
        "Chord was split or lost one of its directions");
  input.Process(Key(SDLK_C), kPlaying);
  input.Process(Key(SDLK_C, false), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.pressed == 15 && s.fresh == (1ULL << 36) && s.released == s.fresh &&
            s.down == 73 && s.slots == (3 | (1ULL << 16)),
        "Short four-way press lost during a single poll");
  input.Process(Key(SDLK_Z, false), kPlaying);
  input.Process(Disconnect(13), kPlaying);
  input.Process(Key(SDLK_I), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.down == 64 && s.pressed == 64 && s.slots == 2 &&
            s.released == (3 | (1ULL << 16)),
        "Same-poll handoff lost the surviving source");
  input.Process(Key(SDLK_W), kPlaying);
  input.ResetRhythmInput();
  s = input.TakeRhythmInput();
  Check(s.slots == 3 && s.down == 65 && !s.Changed(),
        "Edge reset dropped current hold");
  input.Process(Focus(false), kPlaying);
  s = input.TakeRhythmInput();
  Check(!s.slots && !s.down && !s.Changed(), "Focus loss replayed stale input");
}

// 滑动按方向边沿触发。换手、越过扳机门限和断连都不应把同方向重复判定。
void RhythmSlides() {
  Input input;
  constexpr auto lt = SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
  constexpr auto rt = SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
  input.Process(Button(1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), kPlaying);
  auto s = input.TakeRhythmInput();
  Check(s.fresh == (1 << 8) && s.pressed == (1 << 4), "L1 is not left slide");
  input.Process(Button(1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false), kPlaying);
  input.Process(Stick(1, lt, 21000), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.fresh == (1 << 9) && s.down == (1 << 10) && !s.pressed,
        "Same-direction trigger handoff retriggered slide");
  input.Process(Stick(1, rt, 21000), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.fresh == (1 << 13) && s.down == (3 << 10) && s.pressed == (1 << 11),
        "Right trigger failed during left slide");
  input.Process(Stick(1, rt, 7600), kPlaying);
  Check(!input.TakeRhythmInput().Changed(),
        "Analog threshold retriggered slide");
  input.Process(Disconnect(1), kPlaying);
  s = input.TakeRhythmInput();
  Check(!s.down && !s.slots && s.released == ((1 << 9) | (1 << 13)),
        "Disconnect retained trigger input");
  input.Process(Key(SDLK_LEFT), kPlaying);
  input.Process(Key(SDLK_LEFT, false), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.pressed == (1 << 12) && !s.down && s.fresh == (1 << 10) &&
            s.released == s.fresh,
        "Short slide dropped");
  input.Process(Stick(2, SDL_GAMEPAD_AXIS_RIGHTX, 26000), kPlaying);
  s = input.TakeRhythmInput();
  Check(s.pressed == (1 << 11) && s.fresh == (1 << 15),
        "Analog right source missing");
  input.Process(Stick(2, SDL_GAMEPAD_AXIS_RIGHTX, -26000), kPlaying);
  s = input.TakeRhythmInput();
  Check(
      s.pressed == (1 << 10) && s.fresh == (1 << 11) && s.released == (1 << 15),
      "Stick reversal mixed both directions");
}

// 扳机为连续轴。只捕获一次越阈值的按下，保持按住退出时必须等待回中。
void TriggerCapture() {
  Input input;
  input.Open();
  constexpr auto menu = InputContext::kMenu;
  input.Process(Button(9, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER), menu);
  input.Process(Button(9, SDL_GAMEPAD_BUTTON_SOUTH), menu);
  input.Process(Button(9, SDL_GAMEPAD_BUTTON_LEFT_STICK), menu);
  Check(!input.Status().empty(), "L3 was newly assignable");
  constexpr auto lt = SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
  input.Process(Stick(9, lt, 15000), menu);
  // 新默认的 LT 已在第二左滑槽。确认交换后再退出。
  input.Process(Key(SDLK_RETURN), menu);
  input.Process(Button(9, SDL_GAMEPAD_BUTTON_EAST), menu);
  Check(!input.Opened() &&
            input.Mapping().buttons[0] == InputMapping::kLeftTrigger,
        "trigger not captured");
  Check(input.Process(Stick(9, lt, 30000), kPlaying).empty(),
        "capture retriggered in gameplay");
  input.Process(Stick(9, lt, 0), kPlaying);
  Expect(input.Process(Stick(9, lt, 17000), kPlaying), SDLK_W,
         SDL_EVENT_KEY_DOWN, "LT down");
  Check(input.Process(Stick(9, lt, 7200), kPlaying).empty(),
        "LT threshold jitter");
  Expect(input.Process(Stick(9, lt, 1000), kPlaying), SDLK_W, SDL_EVENT_KEY_UP,
         "LT up");
}

// 只建立 ImGui CPU 字形表。捕获、交换和重置中都应有可用按钮，无需窗口和显卡。
void AssignmentDraw() {
  auto* context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {960, 540};
  unsigned char* pixels;
  int width, height;
  io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
  Input input;
  input.Open();
  for (auto key : {SDLK_RETURN, SDLK_PRINTSCREEN, SDLK_D, SDLK_ESCAPE, SDLK_R,
                   SDLK_ESCAPE, SDLK_Q}) {
    input.Process(Key(key), InputContext::kMenu);
    ImGui::NewFrame();
    input.Draw();
    ImGui::Render();
    Check(input.Opened() && ImGui::GetDrawData()->TotalVtxCount > 0,
          "empty assignment editor");
    if (key == SDLK_PRINTSCREEN)
      Check(!input.Status().empty(), "unsupported system key captured");
  }
  ImGui::DestroyContext(context);
}

// 以短边 1000 的横屏窗口测试落点。触摸先规范化，再经过与真机相同的手柄映射。
void TouchControls(float width) {
  TouchPad pad;
  Input input;
  auto finger = [&](SDL_EventType type, SDL_FingerID id, float x, float y,
                    SDL_TouchID device = 1) {
    SDL_TouchFingerEvent e{};
    e.type = type;
    e.touchID = device;
    e.fingerID = id;
    e.timestamp = kTimestamp;
    e.x = x / width;
    e.y = y / 1000;
    const auto size =
        type == SDL_EVENT_FINGER_CANCELED ? ImVec2{} : ImVec2{width, 1000};
    for (const auto& event : pad.Process(e, size)) {
      Check(event.common.timestamp == kTimestamp, "lost touch timestamp");
      for (const auto& key : input.Process(event, kPlaying))
        Check(key.timestamp == kTimestamp, "lost virtual button timestamp");
    }
    return input.TakeRhythmInput();
  };
  finger(SDL_EVENT_FINGER_DOWN, 0, 211, 573, SDL_MOUSE_TOUCHID);
  Check(!pad.Active(), "mouse synthesized a finger");
  Check(finger(SDL_EVENT_FINGER_DOWN, 0, 211, 573).pressed == 1, "left up");
  Check(!finger(SDL_EVENT_FINGER_DOWN, 0, 211, 573, 2).Changed(),
        "two fingers retriggered the same note");
  auto chord = finger(SDL_EVENT_FINGER_DOWN, 1, width - 211, 819);
  Check(chord.down == 0x101 && chord.pressed == 0x100, "touch chord");
  Check(!finger(SDL_EVENT_FINGER_UP, 0, 0, 0).Changed(), "early release");
  Check(finger(SDL_EVENT_FINGER_UP, 0, 0, 0, 2).down == 0x100,
        "lost second finger");
  auto drag = finger(SDL_EVENT_FINGER_MOTION, 1, width - 88, 696);
  Check(drag.down == 0x80 && drag.lifted == 0x100, "face button drag");
  Check(!finger(SDL_EVENT_FINGER_UP, 1, 0, 0).down && !pad.Active(),
        "stuck button");

  Check(!finger(SDL_EVENT_FINGER_DOWN, 0, 211, 303).Changed(), "stick center");
  finger(SDL_EVENT_FINGER_MOTION, 0, 128, 303);
  auto both = finger(SDL_EVENT_FINGER_DOWN, 1, width - 128, 303);
  Check(both.down == 0x810 && both.pressed == 0x800, "independent slides");
  Check(!finger(SDL_EVENT_FINGER_DOWN, 2, 273, 303).Changed(), "stick stolen");
  Check(finger(SDL_EVENT_FINGER_MOTION, 0, width / 2, 303).down == 0x820,
        "stick reversal outside pad");
  Check(finger(SDL_EVENT_FINGER_UP, 1, 0, 0).down == 0x20, "return one stick");
  auto up = finger(SDL_EVENT_FINGER_MOTION, 0, 211, 185);
  Check(up.down == 1 && up.touch_pulse && up.fresh, "stick up");
  Check(!finger(SDL_EVENT_FINGER_MOTION, 0, 209, 200).touch_pulse,
        "feedback repeated during hold");
  Check(!finger(SDL_EVENT_FINGER_DOWN, 2, 211, 573).Changed(),
        "face button duplicated stick source");
  Check(finger(SDL_EVENT_FINGER_UP, 0, 0, 0).down == 1,
        "stick released held note");
  Check(!finger(SDL_EVENT_FINGER_UP, 2, 0, 0).down, "held button not released");
  auto diagonal = finger(SDL_EVENT_FINGER_DOWN, 1, width - 291, 383);
  Check(diagonal.down == 0x500 && diagonal.touch_pulse, "left and down");
  auto reverse = finger(SDL_EVENT_FINGER_MOTION, 1, width - 131, 223);
  Check(reverse.down == 0x840 && reverse.touch_pulse, "right and up");
  auto release = finger(SDL_EVENT_FINGER_UP, 1, 0, 0);
  Check(!release.down && !release.touch_pulse, "stick released both axes");
  finger(SDL_EVENT_FINGER_DOWN, 0, 211, 573);
  finger(SDL_EVENT_FINGER_DOWN, 1, width - 291, 383);
  Check(finger(SDL_EVENT_FINGER_CANCELED, 1, 0, 0).down == 1 &&
            !finger(SDL_EVENT_FINGER_CANCELED, 0, 0, 0).down && !pad.Active(),
        "cancelled touches left a button or axis held");
  finger(SDL_EVENT_FINGER_DOWN, 0, 128, 303);
  pad.Clear();
  input.Process(Disconnect(Input::kTouchPadID), InputContext::kPaused);
  Check(!finger(SDL_EVENT_FINGER_MOTION, 0, 128, 303).down && !pad.Active(),
        "motion recaptured after pause");
}

void TouchAndPhysicalPad() {
  constexpr auto touch = Input::kTouchPadID;
  constexpr auto a = SDL_GAMEPAD_BUTTON_SOUTH, b = SDL_GAMEPAD_BUTTON_EAST;
  auto mapping = InputMapping::Defaults();
  std::swap(mapping.buttons[7], mapping.buttons[8]);
  Input input(mapping);
  Expect(input.Process(Button(touch, a), kPlaying), SDLK_K, SDL_EVENT_KEY_DOWN,
         "screen A followed controller remap");
  Check(input.TakeRhythmInput().touch_pulse,
        "screen feedback depends on physical rumble");
  input.SetVibration(true);
  Expect(input.Process(Button(7, a), kPlaying), SDLK_L, SDL_EVENT_KEY_DOWN,
         "physical A ignored controller remap");
  Check(!input.TakeRhythmInput().touch_pulse,
        "physical controller triggered phone feedback");
  Check(input.Process(Button(7, b), kPlaying).empty(),
        "physical B retriggered screen A");
  Check(input.Process(Disconnect(touch), kPlaying).empty(),
        "touch cancellation released physical hold");
  Expect(input.Process(Button(7, b, false), kPlaying), SDLK_K, SDL_EVENT_KEY_UP,
         "touch cancellation retained screen A");
  Expect(input.Process(Button(7, a, false), kPlaying), SDLK_L, SDL_EVENT_KEY_UP,
         "physical hold not released");
  input.Process(Button(touch, b), kPlaying);
  input.SetMapping(InputMapping::Defaults());
  Check(input.Process(Button(touch, b), kPlaying).empty(),
        "remap released an active screen button");
  Expect(input.Process(Button(touch, b, false), InputContext::kPaused), SDLK_L,
         SDL_EVENT_KEY_UP, "paused screen release");
}

void StickNavigation() {
  Input input;
  constexpr auto menu = InputContext::kMenu;
  constexpr auto x = SDL_GAMEPAD_AXIS_LEFTX;
  constexpr auto y = SDL_GAMEPAD_AXIS_LEFTY;
  Check(input.Process(Stick(7, y, -12000), menu).empty(), "menu stick drift");
  Expect(input.Process(Stick(7, y, -23000), menu), SDLK_UP, SDL_EVENT_KEY_DOWN,
         "menu stick up");
  Check(input.Process(Stick(7, y, -13500), menu).empty() &&
            input.Process(Stick(7, x, 24500), menu).empty(),
        "menu stick jitter or diagonal");
  Expect(input.Process(Stick(7, y, 0), menu), SDLK_UP, SDL_EVENT_KEY_UP,
         "menu stick release");
  Check(input.Process(Stick(7, x, 25700), kPlaying).empty() &&
            !input.TakeRhythmInput().Changed(),
        "menu stick turned into a slide");
  input.Process(Stick(7, x, 0), kPlaying);
  Expect(input.Process(Stick(7, x, 25700), kPlaying), SDLK_E,
         SDL_EVENT_KEY_DOWN, "slide after menu stick rearmed");
  Expect(input.Process(Stick(7, x, 0), InputContext::kPaused), SDLK_E,
         SDL_EVENT_KEY_UP, "release paused slide before navigation");
  Expect(input.Process(Stick(7, y, 22000), InputContext::kPaused), SDLK_DOWN,
         SDL_EVENT_KEY_DOWN, "pause navigation");
  input.Process(Focus(false), menu);
  input.Process(Focus(true), menu);
  Check(input.Process(Stick(7, y, 23200), menu).empty() &&
            input.Process(Stick(7, y, 0), menu).empty(),
        "focus restored a deflected stick");
  input.SetArcadeController(true, {});
  Expect(input.Process(Stick(Input::kTouchPadID, x, -25000), kPlaying), SDLK_Q,
         SDL_EVENT_KEY_DOWN, "arcade mode consumed virtual stick");
  Expect(input.Process(Stick(Input::kTouchPadID, x, 0), kPlaying), SDLK_Q,
         SDL_EVENT_KEY_UP, "virtual stick held in arcade mode");
}

bool SDLCALL Rumble(void* userdata, Uint16 low, Uint16 high) {
  if (low == 0x2800 && high == 0x4800)
    ++*static_cast<int*>(userdata);
  return true;
}

void VirtualPad(bool generic) {
  int pulses = 0;
  Input input;
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = generic ? SDL_JOYSTICK_TYPE_UNKNOWN : SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = generic ? 4 : SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = generic ? 12 : SDL_GAMEPAD_BUTTON_COUNT;
  desc.nhats = generic ? 1 : 0;
  desc.userdata = &pulses;
  desc.Rumble = Rumble;
  const auto id = SDL_AttachVirtualJoystick(&desc);
  Check(id != 0, SDL_GetError());
  SDL_Joystick* joystick = SDL_OpenJoystick(id);
  Check(joystick != nullptr, SDL_GetError());
  Check(SDL_GetJoystickID(joystick) == id, "virtual joystick instance changed");
  if (!generic) {
    // 第一份 Input 等待热插拔通知，第二份应在构造时按同一实例 ID 打开。
    Input startup;
    Check(startup.HasController() && SDL_GetGamepadFromID(id),
          "startup enumeration missed an attached virtual gamepad");
  }
  auto pump = [&](InputContext context = kPlaying) {
    std::vector<SDL_KeyboardEvent> all;
    SDL_Event e{};
    while (SDL_PollEvent(&e)) {
      if ((e.type == SDL_EVENT_GAMEPAD_ADDED ||
           e.type == SDL_EVENT_GAMEPAD_REMOVED) &&
          e.gdevice.which != id)
        continue;
      if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
           e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
          e.gbutton.which != id)
        continue;
      if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && e.gaxis.which != id)
        continue;
      auto out = input.Process(e, context);
      all.insert(all.end(), out.begin(), out.end());
    }
    return all;
  };
  pump();
  Check(input.HasController() && SDL_GetGamepadFromID(id),
        "virtual device not connected");
  auto tap = [&](InputContext context, int b, SDL_Keycode expected) {
    Check(SDL_SetJoystickVirtualButton(joystick, b, true), SDL_GetError());
    SDL_UpdateJoysticks();
    Expect(pump(context), expected, SDL_EVENT_KEY_DOWN,
           "virtual navigation press");
    Check(SDL_SetJoystickVirtualButton(joystick, b, false), SDL_GetError());
    SDL_UpdateJoysticks();
    Expect(pump(context), expected, SDL_EVENT_KEY_UP,
           "virtual navigation release");
  };
  if (generic) {
    Check(SDL_IsGamepad(id), "missing fallback SDL mapping");
    tap(InputContext::kMenu, 1, SDLK_RETURN);
    tap(kPlaying, 0, SDLK_J);
    tap(kPlaying, 6, SDLK_U);
    tap(kPlaying, 9, SDLK_SPACE);
    Check(SDL_SetJoystickVirtualAxis(joystick, 1, 26000), SDL_GetError());
    SDL_UpdateJoysticks();
    Expect(pump(InputContext::kMenu), SDLK_DOWN, SDL_EVENT_KEY_DOWN,
           "generic menu axis");
    Check(SDL_SetJoystickVirtualAxis(joystick, 1, 0), SDL_GetError());
    SDL_UpdateJoysticks();
    Expect(pump(InputContext::kMenu), SDLK_DOWN, SDL_EVENT_KEY_UP,
           "generic menu axis centered");
    Check(SDL_SetJoystickVirtualHat(joystick, 0, SDL_HAT_LEFT), SDL_GetError());
    SDL_UpdateJoysticks();
    Expect(pump(), SDLK_A, SDL_EVENT_KEY_DOWN, "generic direction hat");
    Check(SDL_DetachVirtualJoystick(id), SDL_GetError());
    Expect(pump(), SDLK_A, SDL_EVENT_KEY_UP, "generic unplug held a note");
    SDL_CloseJoystick(joystick);
    return;
  }
  constexpr auto movie = InputContext::kMovie, cast = InputContext::kCast;
  tap(InputContext::kMenu, SDL_GAMEPAD_BUTTON_WEST, SDLK_G);
  tap(InputContext::kMenu, SDL_GAMEPAD_BUTTON_NORTH, SDLK_T);
  tap(InputContext::kMenu, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDLK_F7);
  tap(InputContext::kMenu, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDLK_F4);
  tap(InputContext::kMenu, SDL_GAMEPAD_BUTTON_LEFT_STICK, SDLK_A);
  tap(InputContext::kMenu, SDL_GAMEPAD_BUTTON_RIGHT_STICK, SDLK_P);
  tap(movie, SDL_GAMEPAD_BUTTON_WEST, SDLK_F2);
  tap(movie, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDLK_F7);
  tap(movie, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDLK_F4);
  tap(movie, SDL_GAMEPAD_BUTTON_START, SDLK_SPACE);
  tap(movie, SDL_GAMEPAD_BUTTON_NORTH, SDLK_F3);
  tap(InputContext::kPaused, SDL_GAMEPAD_BUTTON_WEST, SDLK_F2);
  tap(InputContext::kPaused, SDL_GAMEPAD_BUTTON_NORTH, SDLK_F3);
  tap(InputContext::kPaused, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDLK_F7);
  tap(InputContext::kPaused, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDLK_F4);
  tap(cast, SDL_GAMEPAD_BUTTON_START, SDLK_TAB);
  tap(cast, SDL_GAMEPAD_BUTTON_LEFT_STICK, SDLK_F7);
  tap(cast, SDL_GAMEPAD_BUTTON_RIGHT_STICK, SDLK_F2);
  tap(cast, SDL_GAMEPAD_BUTTON_WEST, SDLK_F4);
  tap(cast, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDLK_PAGEDOWN);
  tap(cast, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDLK_PAGEUP);
  tap(cast, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDLK_RIGHT);
  tap(cast, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDLK_LEFT);
  tap(cast, SDL_GAMEPAD_BUTTON_DPAD_UP, SDLK_UP);
  tap(cast, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDLK_DOWN);
  tap(cast, SDL_GAMEPAD_BUTTON_SOUTH, SDLK_RETURN);
  tap(cast, SDL_GAMEPAD_BUTTON_NORTH, SDLK_F3);
  tap(cast, SDL_GAMEPAD_BUTTON_EAST, SDLK_ESCAPE);
  tap(cast, SDL_GAMEPAD_BUTTON_BACK, SDLK_ESCAPE);
  // 用 SDL 虚拟手柄真实送入按下/松开，失焦期间松开 L3/R3，恢复后首次点击必须生效。
  for (auto b :
       {SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK}) {
    const auto code = b == SDL_GAMEPAD_BUTTON_LEFT_STICK ? SDLK_F7 : SDLK_F2;
    Check(SDL_SetJoystickVirtualButton(joystick, b, true), SDL_GetError());
    SDL_UpdateJoysticks();
    Expect(pump(cast), code, SDL_EVENT_KEY_DOWN,
           "virtual Live shortcut before focus loss");
    auto lost = Focus(false), restored = Focus(true);
    Check(SDL_PushEvent(&lost) && pump(cast).empty(),
          "focus loss generated virtual commands");
    Check(SDL_SetJoystickVirtualButton(joystick, b, false), SDL_GetError());
    SDL_UpdateJoysticks();
    Check(pump(cast).empty(), "virtual shortcut leaked to background");
    Check(SDL_PushEvent(&restored) && pump(cast).empty(),
          "restoring focus generated virtual commands");
    tap(cast, b, code);
  }
  // 同一只手柄切回演奏后恢复谱面映射。菜单按键不振动。
  input.SetVibration(true);
  tap(InputContext::kMenu, SDL_GAMEPAD_BUTTON_SOUTH, SDLK_RETURN);
  Check(!pulses, "navigation rumbled");
  tap(kPlaying, SDL_GAMEPAD_BUTTON_WEST, SDLK_J);
  Check(pulses == 1, "missing gameplay rumble on the connected instance");
  tap(kPlaying, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDLK_Q);
  Check(SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_NORTH, true),
        SDL_GetError());
  SDL_UpdateJoysticks();
  Expect(pump(), SDLK_I, SDL_EVENT_KEY_DOWN, "virtual button down");
  Check(input.Process(Key(SDLK_I), kPlaying).empty(), "virtual pad conflict");
  Check(SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHTX, 22000),
        SDL_GetError());
  SDL_UpdateJoysticks();
  Expect(pump(), SDLK_O, SDL_EVENT_KEY_DOWN, "virtual stick right");
  Check(SDL_DetachVirtualJoystick(id), SDL_GetError());
  Expect(pump(), SDLK_O, SDL_EVENT_KEY_UP, "virtual unplug retained keyboard");
  Expect(input.Process(Key(SDLK_I, false), kPlaying), SDLK_I, SDL_EVENT_KEY_UP,
         "keyboard held after pad unplug");
  SDL_CloseJoystick(joystick);
}
}  // namespace

int main(int argc, char** argv) try {
  SDL_SetMainReady();
  Check(SDL_Init(SDL_INIT_EVENTS | SDL_INIT_GAMEPAD), SDL_GetError());
  QueuedLaunchFocus();
  Bindings();
  HeldSources();
  ArcadeControls();
  if (argc >= 2)
    ArcadeRom(argv[1]);
  if (argc >= 3)
    CheckReferences(argv[2]);
  LiveShortcuts();
  InterruptedShortcuts();
  PausedSources();
  PausedAxes();
  PausedInterrupts();
  Remapping();
  AssignmentDraft();
  AssignmentKeys();
  MultiPress();
  SourceLayout();
  Calibration();
  RhythmSources();
  RhythmSlides();
  TriggerCapture();
  AssignmentDraw();
  TouchControls(1778);
  TouchControls(2147);
  TouchAndPhysicalPad();
  StickNavigation();
  VirtualPad(false);
  VirtualPad(true);
  SDL_Quit();
  std::cout
      << "Input mapping, HOLD ownership, keyboard repeat, Live controls, virtual controller hotplug and focus passed\n";
} catch (const std::exception& e) {
  SDL_Quit();
  std::cerr << "Input test failed: " << e.what() << '\n';
  return 1;
}
