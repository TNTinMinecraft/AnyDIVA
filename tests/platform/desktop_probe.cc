#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <SDL.h>

#include "platform/native_window.h"

namespace {
// 在同一线程创建窗口和提交帧。即使初始化失败，也先关闭图形设备再释放 SDL。
struct Session {
  SDL_Window* window{};
  bool ready{};
  ~Session() {
    if (ready)
      bgfx::shutdown();
    if (window)
      SDL_DestroyWindow(window);
    SDL_Quit();
  }
};
}  // namespace

int main(int argc, char** argv) {
  if (argc != 1 && (argc != 3 || std::string_view(argv[1]) != "--backend")) {
    std::cerr << "Usage: desktop_probe [--backend "
                 "auto|d3d11|d3d12|vulkan|opengl|gles|metal|noop]\n";
    return 2;
  }
  try {
    const std::string backend = argc == 3 ? argv[2] : "auto";
    Session session;
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) < 0)
      throw std::runtime_error(SDL_GetError());
    session.window = SDL_CreateWindow("AnyDIVA desktop probe",
                                      SDL_WINDOWPOS_CENTERED,
                                      SDL_WINDOWPOS_CENTERED, 320, 180,
                                      SDL_WINDOW_HIDDEN);
    if (!session.window)
      throw std::runtime_error(SDL_GetError());

    // Wayland 在显示时才配置顶层窗口，图形后端需要它接收帧回调。
    if (backend != "noop" &&
        std::string_view(SDL_GetCurrentVideoDriver()) == "wayland")
      SDL_ShowWindow(session.window);
    bgfx::Init init;
    anydiva::platform::ConfigureNativeWindow(session.window, backend, init);
    init.swapChain.width = 320;
    init.swapChain.height = 180;
    std::cout << "SDL driver=" << SDL_GetCurrentVideoDriver()
              << " requested=" << backend << std::endl;
    session.ready = bgfx::init(init);
    if (!session.ready)
      throw std::runtime_error("bgfx initialization failed");
    const auto actual = bgfx::getRendererType();
    if ((!init.fallback && actual != init.type) ||
        (actual == bgfx::RendererType::Noop && backend != "noop"))
      throw std::runtime_error("Requested graphics backend unavailable");

    bgfx::setViewRect(0, 0, 0, 320, 180);
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x142839ff);
    for (int i = 0; i < 3; ++i) {
      SDL_PumpEvents();
      bgfx::touch(0);
      bgfx::frame();
    }
    std::cout << "bgfx renderer=" << bgfx::getRendererName(actual)
              << " frames=3\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Desktop probe failed: " << error.what() << '\n';
    return 1;
  }
}
