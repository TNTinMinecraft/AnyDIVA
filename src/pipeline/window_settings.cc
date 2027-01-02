#include <memory>

#include <SDL3/SDL.h>

#include "app/system_settings.h"
#include "pipeline/render.h"

namespace anydiva {
namespace {
// 菜单和偏好保存枚举下标。SDL3 的显示器 ID 仅在该设备连接期间有效。
// 一次设置与回滚共用同一张映射，途中拔掉的显示器不能替换成另一块屏幕。
struct Displays {
  int count{};
  std::unique_ptr<SDL_DisplayID[], decltype(&SDL_free)> ids{
      SDL_GetDisplays(&count), SDL_free};

  SDL_DisplayID Get(int index) const {
    return ids && index >= 0 && index < count ? ids[index] : 0;
  }
};

WindowChoice ReadWindow(SDL_Window* window, const Displays& displays) {
  WindowChoice state;
  const auto id = SDL_GetDisplayForWindow(window);
  if (!id || !SDL_GetWindowSize(window, &state.width, &state.height))
    return state;
  for (int i = 0; i < displays.count; ++i)
    if (displays.Get(i) == id) {
      state.display = i;
      break;
    }
  if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN)
    state.mode = SDL_GetWindowFullscreenMode(window) ? 2 : 1;
  return state;
}
}  // namespace

WindowChoice Renderer::CurrentWindow() const {
  return ReadWindow(window_, Displays{});
}

bool Renderer::ChangeWindow(WindowChoice choice) {
  // 验证目标后才离开独占模式。过期的显示器索引或不支持的分辨率不应触发窗口重建。
  const Displays displays;
  const auto display = displays.Get(choice.display);
  if (!window_ || !display || choice.mode < 0 || choice.mode > 2 ||
      choice.width < 920 || choice.height < 560 || choice.width > 16384 ||
      choice.height > 16384)
    return false;
  const auto before = ReadWindow(window_, displays);
  if (before == choice)
    return true;
  if (!OwnsWindow())
    return false;
  SDL_DisplayMode mode{};
  if (choice.mode == 2) {
    // Retina 独占模式的像素密度随显示模式变化。交换链仍按实际像素数创建。
    if (!SDL_GetClosestFullscreenDisplayMode(display, choice.width,
                                             choice.height, 0.f, true, &mode) ||
        mode.w != choice.width || mode.h != choice.height)
      return false;
  }

  int x = 0, y = 0;
  const bool positioned = SDL_GetWindowPosition(window_, &x, &y);
  SDL_DisplayMode previous{};
  if (before.mode == 2) {
    const auto* old = SDL_GetWindowFullscreenMode(window_);
    if (!old)
      return false;
    previous = *old;
  }

  // macOS 和 Wayland 可能异步完成请求。校验尺寸和显示器前等待状态落地。
  auto apply = [&](const WindowChoice& next, const SDL_DisplayMode& target) {
    const auto id = displays.Get(next.display);
    if (!id || (IsFullscreen() && (!SDL_SetWindowFullscreen(window_, false) ||
                                   !SDL_SyncWindow(window_))))
      return false;
    // 全屏由 SDL 决定大小，保留 F11 退出时要恢复的窗口尺寸。
    if (!next.mode && !SDL_SetWindowSize(window_, next.width, next.height))
      return false;
    const bool moving = SDL_GetDisplayForWindow(window_) != id;
    if (moving || !next.mode) {
      const int center = SDL_WINDOWPOS_CENTERED_DISPLAY(id);
      // 部分合成器不支持设置位置。在当前屏幕调整尺寸仍然可用。
      if (!SDL_SetWindowPosition(window_, center, center) && moving)
        return false;
    }
    if (!SDL_SyncWindow(window_) || SDL_GetDisplayForWindow(window_) != id ||
        !SDL_SetWindowFullscreenMode(window_,
                                     next.mode == 2 ? &target : nullptr))
      return false;
    if (next.mode &&
        (!SDL_SetWindowFullscreen(window_, true) || !SDL_SyncWindow(window_)))
      return false;
    const auto actual = ReadWindow(window_, displays);
    // 无边框桌面由系统决定像素尺寸，只校验显示器与模式。
    return actual.display == next.display && actual.mode == next.mode &&
           (next.mode == 1 ||
            (actual.width == next.width && actual.height == next.height));
  };

  const bool ok = apply(choice, mode);
  if (!ok) {
    // 原显示器也可能已经拔出。此时退出全屏并居中，避免恢复到不可见的旧坐标。
    if (!apply(before, previous)) {
      SDL_SetWindowFullscreen(window_, false);
      SDL_SyncWindow(window_);
      SDL_SetWindowFullscreenMode(window_, nullptr);
      SDL_SetWindowSize(window_, 1280, 720);
      SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED,
                            SDL_WINDOWPOS_CENTERED);
    } else if (!before.mode && positioned) {
      SDL_SetWindowPosition(window_, x, y);
    }
    SDL_SyncWindow(window_);
  }
  return ok;
}
}  // namespace anydiva
