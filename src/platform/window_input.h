#ifndef ANYDIVA_SRC_PLATFORM_WINDOW_INPUT_H_
#define ANYDIVA_SRC_PLATFORM_WINDOW_INPUT_H_

#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>

#include "platform/native_window.h"

namespace anydiva::platform {

// ImGui 的 SDL2 后端只读取按键状态。窗口换屏或切换全屏后，原来的光标位置
// 可能已经失效。先按同一窗口和设备送入点击当时的逻辑坐标，再送按键边沿。
inline void ProcessUiEvent(const SDL_Event& event) {
  if ((event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) &&
      !SDL_GetRelativeMouseMode()) {
    SDL_Event position{};
    position.type = SDL_MOUSEMOTION;
    position.motion.windowID = event.button.windowID;
    position.motion.which = event.button.which;
    position.motion.x = event.button.x;
    position.motion.y = event.button.y;
    ImGui_ImplSDL2_ProcessEvent(&position);
  }
  ImGui_ImplSDL2_ProcessEvent(&event);
}

inline void PrepareUiFrame(SDL_Window* window, const WindowMetrics& size) {
  ImGui_ImplSDL2_NewFrame();
  auto& io = ImGui::GetIO();
  // 视口、投影和裁剪都使用交换链重设时的同一份窗口快照。
  io.DisplaySize = {float(size.width), float(size.height)};
  io.DisplayFramebufferScale = {size.ScaleX(), size.ScaleY()};
#ifdef SDL_VIDEO_DRIVER_COCOA
  // 全屏窗口的位置由 SDL 固定为屏幕原点，可能与避开摄像头的内容区原点不同。
  // 覆盖后端通过全局鼠标位置相减得到的悬停坐标。按下和拖动仍按事件顺序处理。
  constexpr auto mask = SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS;
  if ((SDL_GetWindowFlags(window) & mask) &&
      SDL_GetMouseFocus() == window && !SDL_GetRelativeMouseMode()) {
    int x, y;
    if (!SDL_GetMouseState(&x, &y))
      io.AddMousePosEvent(float(x), float(y));
  }
#endif
}

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_WINDOW_INPUT_H_
