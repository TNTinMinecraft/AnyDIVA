#include <SDL.h>

#include "app/system_settings.h"
#include "pipeline/render.h"

namespace anydiva {
// 桌面全屏标志本身含有 FULLSCREEN 位，必须先检查完整掩码。
WindowChoice Renderer::CurrentWindow() const {
  WindowChoice state;
  state.display = SDL_GetWindowDisplayIndex(window_);
  const auto flags = SDL_GetWindowFlags(window_);
  if ((flags & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN_DESKTOP)
    state.mode = 1;
  else if (flags & SDL_WINDOW_FULLSCREEN)
    state.mode = 2;
  SDL_GetWindowSize(window_, &state.width, &state.height);
  return state;
}

bool Renderer::ChangeWindow(WindowChoice choice) {
  // 验证目标后才离开独占模式。过期的显示器索引或不支持的分辨率不应触发窗口重建。
  if (!window_ || choice.mode < 0 || choice.mode > 2 || choice.display < 0 ||
      choice.display >= SDL_GetNumVideoDisplays() || choice.width < 920 ||
      choice.height < 560 || choice.width > 16384 || choice.height > 16384)
    return false;
  const auto before = CurrentWindow();
  if (before == choice)
    return true;
  SDL_DisplayMode mode{};
  if (choice.mode == 2) {
    SDL_DisplayMode desired{};
    desired.w = choice.width;
    desired.h = choice.height;
    if (!SDL_GetClosestDisplayMode(choice.display, &desired, &mode) ||
        mode.w != desired.w || mode.h != desired.h)
      return false;
  }

  int x = 0, y = 0;
  SDL_GetWindowPosition(window_, &x, &y);
  SDL_DisplayMode previous{};
  if (before.mode == 2 && SDL_GetWindowDisplayMode(window_, &previous) != 0)
    return false;

  // SDL 的移动和缩放接口没有返回值。先核验目标屏幕再申请独占，避免改到其他显示器。
  auto apply = [&](const WindowChoice& next, const SDL_DisplayMode& target) {
    if (SDL_SetWindowFullscreen(window_, 0) != 0)
      return false;
    SDL_SetWindowSize(window_, next.width, next.height);
    const int center = SDL_WINDOWPOS_CENTERED_DISPLAY(next.display);
    SDL_SetWindowPosition(window_, center, center);
    if (SDL_GetWindowDisplayIndex(window_) != next.display ||
        SDL_SetWindowDisplayMode(window_, next.mode == 2 ? &target : nullptr) !=
            0)
      return false;
    if (next.mode) {
      const auto flags = next.mode == 1 ? SDL_WINDOW_FULLSCREEN_DESKTOP
                                        : SDL_WINDOW_FULLSCREEN;
      if (SDL_SetWindowFullscreen(window_, flags) != 0)
        return false;
    }
    const auto actual = CurrentWindow();
    // 无边框桌面由系统决定像素尺寸，只校验显示器与模式。
    return actual.display == next.display && actual.mode == next.mode &&
           (next.mode == 1 ||
            (actual.width == next.width && actual.height == next.height));
  };

  const bool ok = apply(choice, mode);
  if (!ok) {
    // 原显示器也可能已经拔出。此时退出全屏并居中，避免恢复到不可见的旧坐标。
    if (before.display < 0 || before.display >= SDL_GetNumVideoDisplays() ||
        !apply(before, previous)) {
      SDL_SetWindowFullscreen(window_, 0);
      SDL_SetWindowDisplayMode(window_, nullptr);
      SDL_SetWindowSize(window_, 1280, 720);
      SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED,
                            SDL_WINDOWPOS_CENTERED);
    } else if (!before.mode) {
      SDL_SetWindowPosition(window_, x, y);
    }
  }
  fullscreen_ = CurrentWindow().mode != 0;
  return ok;
}
}  // namespace anydiva
