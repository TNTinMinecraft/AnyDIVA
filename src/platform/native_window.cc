#include "platform/native_window.h"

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

void ConfigureNativeWindow(SDL_Window* window, const std::string& backend,
                           bgfx::Init& init) {
  init.type = RendererType(backend);
  init.fallback = init.type == bgfx::RendererType::Count;
  SDL_SysWMinfo info{};
  SDL_VERSION(&info.version);
  if (!SDL_GetWindowWMInfo(window, &info))
    throw std::runtime_error(SDL_GetError());

  // 同一份 SDL 可以同时启用 X11 和 Wayland，按当前窗口的实际驱动读取联合体。
  init.platformData.type = bgfx::NativeWindowHandleType::Default;
  init.swapChain.ndt = nullptr;
  switch (info.subsystem) {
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
