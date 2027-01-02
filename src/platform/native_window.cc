#include "platform/native_window.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>

#include <SDL3/SDL.h>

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

bool AndroidSurfaceChanged(SDL_Window* window) {
  const auto props = SDL_GetWindowProperties(window);
  const auto* bound =
      SDL_GetPointerProperty(props, kAndroidRenderWindow, nullptr);
  return bound &&
         bound != SDL_GetPointerProperty(
                      props, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
}

SDL_Window* CreateNativeWindow(const char* title, int width, int height,
                               std::uint64_t flags, bool high_dpi) {
  // bgfx 负责图形上下文。显式禁用 SDL3 的默认图形后端，避免 Cocoa
  // 窗口自动启用 OpenGL 或 Android 提前占用 EGL Surface。
  const auto props = SDL_CreateProperties();
  if (!props)
    throw std::runtime_error(SDL_GetError());
  const bool configured =
      SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING,
                            title) &&
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER,
                            width) &&
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER,
                            height) &&
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER,
                            SDL_WINDOWPOS_CENTERED) &&
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER,
                            SDL_WINDOWPOS_CENTERED) &&
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER,
                            flags) &&
      SDL_SetBooleanProperty(
          props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, high_dpi) &&
      SDL_SetBooleanProperty(
          props, SDL_PROP_WINDOW_CREATE_EXTERNAL_GRAPHICS_CONTEXT_BOOLEAN,
          true);
  auto* window = configured ? SDL_CreateWindowWithProperties(props) : nullptr;
  SDL_DestroyProperties(props);
  if (!window)
    throw std::runtime_error(SDL_GetError());
  return window;
}

WindowMetrics MeasureWindow(SDL_Window* window, int test_scale) {
  WindowMetrics size;
  if (!SDL_GetWindowSize(window, &size.width, &size.height))
    throw std::runtime_error(SDL_GetError());
  if (test_scale == 0) {
    if (!SDL_GetWindowSizeInPixels(window, &size.pixel_width,
                                   &size.pixel_height))
      throw std::runtime_error(SDL_GetError());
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
  const auto props = SDL_GetWindowProperties(window);
  const char* driver = SDL_GetCurrentVideoDriver();
  if (!props || !driver)
    throw std::runtime_error(SDL_GetError());

  // SDL3 的窗口属性由 SDL 持有。按运行时驱动区分同一构建中的 X11 和 Wayland。
  const std::string_view system(driver);
  const auto pointer = [props](const char* key) {
    return SDL_GetPointerProperty(props, key, nullptr);
  };
  init.platformData.type = bgfx::NativeWindowHandleType::Default;
  auto& chain = init.swapChain;
  chain.ndt = nullptr;
  if (system == "windows") {
    chain.nwh = pointer(SDL_PROP_WINDOW_WIN32_HWND_POINTER);
  } else if (system == "cocoa") {
    // bgfx 从 NSWindow 的 contentView 获取或创建 CAMetalLayer。
    chain.nwh = pointer(SDL_PROP_WINDOW_COCOA_WINDOW_POINTER);
  } else if (system == "android") {
    // Surface 重建可能替换 SDL 的指针，优先使用宿主为此设备保留的那一代。
    chain.nwh = pointer(kAndroidRenderWindow);
    if (!chain.nwh)
      chain.nwh = pointer(SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER);
  } else if (system == "x11") {
    const auto xid =
        SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    chain.nwh = reinterpret_cast<void*>(std::uintptr_t(xid));
    chain.ndt = pointer(SDL_PROP_WINDOW_X11_DISPLAY_POINTER);
  } else if (system == "wayland") {
    init.platformData.type = bgfx::NativeWindowHandleType::Wayland;
    chain.nwh = pointer(SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER);
    chain.ndt = pointer(SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER);
  } else if (init.type == bgfx::RendererType::Noop &&
             (system == "dummy" || system == "offscreen")) {
    // 无显示器的窗口测试只允许显式请求 Noop。
    chain.nwh = nullptr;
    return;
  } else {
    throw std::runtime_error(std::string("Unsupported SDL video driver: ") +
                             driver);
  }
  if (!chain.nwh || ((system == "x11" || system == "wayland") && !chain.ndt))
    throw std::runtime_error(std::string("Missing SDL native handle for ") +
                             driver);
}

}  // namespace anydiva::platform
