#ifndef ANYDIVA_TESTS_PLAYER_INPUT_EVENTS_H_
#define ANYDIVA_TESTS_PLAYER_INPUT_EVENTS_H_

#include <cstdint>

#include <SDL3/SDL.h>
#include <imgui.h>

namespace anydiva::player::test_input {

// ImGui 的 SDL3 后端按 windowID 筛选输入。注入主视口，避免依赖系统焦点。
inline SDL_WindowID WindowId() {
  return static_cast<SDL_WindowID>(reinterpret_cast<std::uintptr_t>(
      ImGui::GetMainViewport()->PlatformHandle));
}

inline SDL_KeyboardEvent Key(SDL_Keycode code, bool down = true,
                             SDL_Keymod mods = SDL_KMOD_NONE) {
  SDL_KeyboardEvent event{};
  event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
  event.timestamp = SDL_GetTicksNS();
  event.windowID = WindowId();
  event.scancode = SDL_GetScancodeFromKey(code, nullptr);
  event.key = code;
  event.mod = mods;
  event.down = down;
  return event;
}

}  // namespace anydiva::player::test_input

#endif  // ANYDIVA_TESTS_PLAYER_INPUT_EVENTS_H_
