#ifndef ANYDIVA_SRC_PLATFORM_WINDOW_INPUT_H_
#define ANYDIVA_SRC_PLATFORM_WINDOW_INPUT_H_

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include "platform/native_window.h"

namespace anydiva::platform {

// ImGui 的 SDL3 后端只读取按键状态。窗口换屏或切换全屏后，原来的光标位置
// 可能已经失效。先按同一窗口和设备送入点击当时的逻辑坐标，再送按键边沿。
inline void ProcessUiEvent(const SDL_Event& event) {
  if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
      event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
    auto* window = SDL_GetWindowFromID(event.button.windowID);
    if (window && !SDL_GetWindowRelativeMouseMode(window)) {
      SDL_Event position{};
      position.type = SDL_EVENT_MOUSE_MOTION;
      position.motion.timestamp = event.button.timestamp;
      position.motion.windowID = event.button.windowID;
      position.motion.which = event.button.which;
      position.motion.x = event.button.x;
      position.motion.y = event.button.y;
      ImGui_ImplSDL3_ProcessEvent(&position);
    }
  }
  ImGui_ImplSDL3_ProcessEvent(&event);
}

inline void PrepareUiFrame(const WindowMetrics& size) {
  // SDL3 在 Cocoa 全屏时也返回实际窗口原点，保留 ImGui 后端的悬停坐标。
  ImGui_ImplSDL3_NewFrame();
  auto& io = ImGui::GetIO();
  // 视口、投影和裁剪都使用交换链重设时的同一份窗口快照。
  io.DisplaySize = {float(size.width), float(size.height)};
  io.DisplayFramebufferScale = {size.ScaleX(), size.ScaleY()};
}

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_WINDOW_INPUT_H_
