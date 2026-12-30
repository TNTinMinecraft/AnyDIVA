#include "platform/native_window.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include <SDL_syswm.h>

namespace anydiva::platform {
namespace {
// 只有 auto 允许 bgfx 回退。指定 API 不可用时由初始化路径报告错误，防止把别的后端当成实测结果。
bgfx::RendererType::Enum RendererType(const std::string& name) {
  using R = bgfx::RendererType;
  if (name == "auto")
    return R::Count;
  if (name == "d3d11")
    return R::Direct3D11;
  if (name == "d3d12")
    return R::Direct3D12;
  if (name == "vulkan")
    return R::Vulkan;
  if (name == "opengl")
    return R::OpenGL;
  if (name == "gles")
    return R::OpenGLES;
  if (name == "metal")
    return R::Metal;
  if (name == "noop")
    return R::Noop;
  throw std::invalid_argument("Unknown bgfx backend: " + name);
}
}  // namespace

SDL_Window* CreateNativeWindow(const char* title, int width, int height,
                               std::uint32_t flags, bool high_dpi) {
#ifdef SDL_VIDEO_DRIVER_COCOA
  if (high_dpi)
    flags |= SDL_WINDOW_ALLOW_HIGHDPI;
#endif
  auto* window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED,
                                  SDL_WINDOWPOS_CENTERED, width, height, flags);
  if (!window)
    throw std::runtime_error(SDL_GetError());
  return window;
}

WindowMetrics MeasureWindow(SDL_Window* window, int test_scale) {
  WindowMetrics size;
  SDL_GetWindowSize(window, &size.width, &size.height);
  if (test_scale == 0) {
    SDL_GetWindowSizeInPixels(window, &size.pixel_width, &size.pixel_height);
  } else {
    if (test_scale != 1 && test_scale != 2)
      throw std::invalid_argument("Expected test scale 1 or 2");
    size.pixel_width = size.width * test_scale;
    size.pixel_height = size.height * test_scale;
  }
  return size;
}

void WindowMetrics::Resize(bgfx::SwapChain& chain, std::uint32_t reset) const {
  if (chain.width == std::uint32_t(pixel_width) &&
      chain.height == std::uint32_t(pixel_height))
    return;
  chain.width = pixel_width;
  chain.height = pixel_height;
  bgfx::reset(reset, &chain);
}

PixelRect ContentViewport(int width, int height) {
  const int w = std::max(1, std::min(width, height * 16 / 9));
  const int h = std::max(1, std::min(height, width * 9 / 16));
  return {(width - w) / 2, (height - h) / 2, w, h};
}

PixelRect FramebufferScale::Clip(float left, float top, float right,
                                 float bottom) const {
  if (!(left < right && top < bottom && x > 0 && y > 0))
    return {};
  const int l = int(std::clamp(left * x, 0.f, float(pixel_width)));
  const int t = int(std::clamp(top * y, 0.f, float(pixel_height)));
  const int r = int(std::ceil(std::clamp(right * x, 0.f, float(pixel_width))));
  const int b =
      int(std::ceil(std::clamp(bottom * y, 0.f, float(pixel_height))));
  if (l >= r || t >= b)
    return {};
  return {l, t, r - l, b - t};
}

void ConfigureNativeWindow(SDL_Window* window, const std::string& backend,
                           bgfx::Init& init, int test_scale) {
  init.type = RendererType(backend);
  init.fallback = init.type == bgfx::RendererType::Count;
  const auto size = MeasureWindow(window, test_scale);
  if (size.pixel_width <= 0 || size.pixel_height <= 0)
    throw std::runtime_error("Invalid drawable size");
  init.swapChain.width = size.pixel_width;
  init.swapChain.height = size.pixel_height;
  SDL_SysWMinfo info{};
  SDL_VERSION(&info.version);
  if (!SDL_GetWindowWMInfo(window, &info))
    throw std::runtime_error(SDL_GetError());

  // 同一份 SDL 可以同时启用 X11 和 Wayland，按当前窗口的实际驱动读取联合体。
  init.platformData.type = bgfx::NativeWindowHandleType::Default;
  init.swapChain.ndt = nullptr;
  switch (info.subsystem) {
#ifdef SDL_VIDEO_DRIVER_ANDROID
    case SDL_SYSWM_ANDROID:
      init.swapChain.nwh = info.info.android.window;
      break;
#endif
#ifdef SDL_VIDEO_DRIVER_WINDOWS
    case SDL_SYSWM_WINDOWS:
      init.swapChain.nwh = info.info.win.window;
      break;
#endif
#ifdef SDL_VIDEO_DRIVER_COCOA
    case SDL_SYSWM_COCOA:
      init.swapChain.nwh = info.info.cocoa.window;
      break;
#endif
#ifdef SDL_VIDEO_DRIVER_X11
    case SDL_SYSWM_X11:
      init.swapChain.nwh = reinterpret_cast<void*>(info.info.x11.window);
      init.swapChain.ndt = info.info.x11.display;
      break;
#endif
#ifdef SDL_VIDEO_DRIVER_WAYLAND
    case SDL_SYSWM_WAYLAND:
      init.platformData.type = bgfx::NativeWindowHandleType::Wayland;
      init.swapChain.nwh = info.info.wl.surface;
      init.swapChain.ndt = info.info.wl.display;
      break;
#endif
    default:
      throw std::runtime_error("Unsupported SDL native window system");
  }
  if (!init.swapChain.nwh)
    throw std::runtime_error("SDL did not provide a native window handle");
}

}  // namespace anydiva::platform
