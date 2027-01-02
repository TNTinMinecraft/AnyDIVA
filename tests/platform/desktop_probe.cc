#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#ifdef ANYDIVA_PROBE_IMGUI
#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include "menu/rom_menu_art.h"
#include "platform/window_input.h"
#endif

#include "pipeline/screenshot.h"
#include "platform/native_window.h"

namespace {
using namespace anydiva::platform;

// 在同一线程创建窗口和提交帧。即使初始化失败，也先关闭图形设备再释放 SDL。
struct Session {
  SDL_Window* window{};
  bool ready{};
#ifdef ANYDIVA_PROBE_IMGUI
  bool imgui_ready{};

  void StartUi() {
    ImGui::CreateContext();
    if (!ImGui_ImplSDL3_InitForOther(window))
      throw std::runtime_error("ImGui SDL3 init failed");
    imgui_ready = true;
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.Fonts->Build();
  }
#endif
  ~Session() {
#ifdef ANYDIVA_PROBE_IMGUI
    if (imgui_ready)
      ImGui_ImplSDL3_Shutdown();
    if (ImGui::GetCurrentContext())
      ImGui::DestroyContext();
#endif
    if (ready)
      bgfx::shutdown();
    if (window)
      SDL_DestroyWindow(window);
    SDL_Quit();
  }
};

#ifdef ANYDIVA_PROBE_IMGUI
// 模拟切换全屏后尚未收到移动事件的第一次点击。坐标取自画幅而非菜单逆变换，
// 故能同时查出图层拉伸、全局鼠标回退覆盖局部坐标、DPI 重复缩放。
void CheckClicks(SDL_Window* window, const WindowMetrics& size) {
  const auto area = ContentViewport(size.pixel_width, size.pixel_height);
  for (int step : {1, 4, 7}) {
    const float u = step / 8.f;
    SDL_Event event{};
    event.button.windowID = SDL_GetWindowID(window);
    event.button.button = SDL_BUTTON_LEFT;
    event.button.clicks = 1;
    event.button.x = std::round((area.x + area.width * u) / size.ScaleX());
    event.button.y = std::round((area.y + area.height * u) / size.ScaleY());
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(event.button.x, event.button.y + 44.f);
    for (bool down : {true, false}) {
      event.button.type =
          down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
      event.button.timestamp = SDL_GetTicksNS();
      event.button.down = down;
      ProcessUiEvent(event);
      PrepareUiFrame(size);
      ImGui::NewFrame();
      const anydiva::rom_menu_internal::MenuOverlay ui;
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) != down ||
          ImGui::IsMouseReleased(ImGuiMouseButton_Left) == down ||
          io.MousePos.x != event.button.x || io.MousePos.y != event.button.y ||
          std::abs(ui.mouse_x - 1920 * u) * ui.scale > 1.5f ||
          std::abs(ui.mouse_y - 1080 * u) * ui.scale > 1.5f)
        throw std::runtime_error("SDL click missed the ROM canvas");
      ImGui::EndFrame();
    }
  }
}

void CheckFullscreen(Session& session, bgfx::Init init) {
  session.StartUi();
  if (!SDL_ShowWindow(session.window))
    throw std::runtime_error(SDL_GetError());
  for (bool fullscreen : {true, false}) {
    // SDL3 默认使用桌面全屏。Cocoa、Wayland 需等窗口管理器完成异步过渡。
    if (!SDL_SetWindowFullscreen(session.window, fullscreen) ||
        !SDL_SyncWindow(session.window))
      throw std::runtime_error(SDL_GetError());
    SDL_PumpEvents();
    if (bool(SDL_GetWindowFlags(session.window) & SDL_WINDOW_FULLSCREEN) !=
        fullscreen)
      throw std::runtime_error("SDL fullscreen transition failed");
    const auto size = MeasureWindow(session.window);
    if (size.width <= 0 || size.height <= 0 || size.pixel_width <= 0 ||
        size.pixel_height <= 0)
      throw std::runtime_error("Empty window after fullscreen transition");
    size.Resize(init.swapChain, init.reset);
    const auto area = ContentViewport(size.pixel_width, size.pixel_height);
    bgfx::setViewRect(0, 0, 0, size.pixel_width, size.pixel_height);
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x000000ff);
    bgfx::setViewRect(1, area.x, area.y, area.width, area.height);
    bgfx::setViewClear(1, BGFX_CLEAR_COLOR, 0x142839ff);
    for (int i = 0; i < 3; ++i) {
      bgfx::touch(0);
      bgfx::touch(1);
      bgfx::frame();
    }
    const auto* stats = bgfx::getStats();
    if (stats->width != size.pixel_width || stats->height != size.pixel_height)
      throw std::runtime_error("Fullscreen backbuffer size mismatch");
    CheckClicks(session.window, size);
    std::cout << (fullscreen ? "fullscreen" : "windowed")
              << " window=" << size.width << "x" << size.height
              << " backbuffer=" << size.pixel_width << "x" << size.pixel_height
              << " content=" << area.width << "x" << area.height << "+"
              << area.x << "+" << area.y << " clicks=ok\n";
  }
}
#endif

// 逻辑边界为 (16.75, 24.25) 到 (208.25, 110.75)。独立给出向外取整后的期望值。
PixelRect Expected(int scale) {
  return scale == 2 ? PixelRect{33, 48, 384, 174}
                    : PixelRect{16, 24, 193, 87};
}

// 仅模拟模式下在内存中逐像素核对回读，不写文件。回调运行在渲染线程。
struct Readback final : bgfx::CallbackI {
  std::atomic<int> verified{};

  void fatal(const char* file, uint16_t line, bgfx::Fatal::Enum,
             const char* message) override {
    std::cerr << file << '(' << line << ") " << message << std::endl;
    std::abort();
  }

  void traceVargs(const char*, uint16_t, const char* format,
                  va_list args) override {
    std::vfprintf(stderr, format, args);
  }

  void screenShot(const char*, uint32_t width, uint32_t height, uint32_t pitch,
                  bgfx::TextureFormat::Enum format, const void* data,
                  uint32_t size, bool flip) override {
    const int scale = verified == 1 ? 2 : 1;
    const anydiva::pipeline_detail::ScreenshotLayout layout{width, height, pitch};
    if (width != 320u * scale || height != 180u * scale || !data ||
        !layout.Fits(size) ||
        (format != bgfx::TextureFormat::BGRA8 &&
         format != bgfx::TextureFormat::RGBA8))
      return;
    const auto expected = Expected(scale);
    for (int y = 0; y < int(height); ++y) {
      const auto* row = static_cast<const uint8_t*>(data) +
                        (flip ? height - 1 - y : y) * pitch;
      for (int x = 0; x < int(width); ++x) {
        const bool inside = x >= expected.x && x < expected.x + expected.width &&
                            y >= expected.y && y < expected.y + expected.height;
        const auto* rgb = row + x * 4;
        const int value = inside ? 255 : 0;
        if (rgb[0] != value || rgb[1] != value || rgb[2] != value) {
          std::cerr << "Unexpected pixel at " << x << ',' << y << '\n';
          return;
        }
      }
    }
    ++verified;
  }
};

PixelRect CheckOverlay(const WindowMetrics& size, int scale) {
  FramebufferScale transform{size.ScaleX(), size.ScaleY(), size.pixel_width,
                             size.pixel_height};
  constexpr float x = 16.75f, y = 24.25f, right = 208.25f, bottom = 110.75f;
#ifdef ANYDIVA_PROBE_IMGUI
  PrepareUiFrame(size);
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent(175.f, 90.f);
  ImGui::NewFrame();
  if (io.DisplaySize.x != 320 || io.DisplaySize.y != 180 ||
      !ImGui::IsMouseHoveringRect({x, y}, {right, bottom}, false))
    throw std::runtime_error("ImGui logical mouse position mismatch");
  auto* list = ImGui::GetForegroundDrawList();
  list->PushClipRect({x, y}, {right, bottom});
  list->AddRectFilled({0, 0}, io.DisplaySize, IM_COL32_WHITE);
  list->PopClipRect();
  ImGui::Render();
  const auto* data = ImGui::GetDrawData();
  if (!data || data->CmdListsCount != 1 || !data->TotalVtxCount ||
      data->FramebufferScale.x != scale || data->FramebufferScale.y != scale)
    throw std::runtime_error("ImGui framebuffer scale mismatch");
  const auto& r = data->CmdLists[0]->CmdBuffer[0].ClipRect;
  const auto clip = transform.Clip(r.x, r.y, r.z, r.w);
#else
  const auto clip = transform.Clip(x, y, right, bottom);
#endif
  if (clip != Expected(scale) ||
      transform.Clip(-10, -10, 350, 200) !=
          PixelRect{0, 0, 320 * scale, 180 * scale} ||
      transform.Clip(320, 0, 330, 5) != PixelRect{} ||
      transform.Clip(.5f, 1, .5f, 12) != PixelRect{})
    throw std::runtime_error("Logical to pixel clipping mismatch");
  return clip;
}

void SimulateRetina(Session& session, const Readback& capture, bgfx::Init init) {
  const auto actual = bgfx::getRendererType();
  const bool readback = actual != bgfx::RendererType::Noop;
#ifdef ANYDIVA_PROBE_IMGUI
  session.StartUi();
  if (ContentViewport(2880, 1800) != PixelRect{0, 90, 2880, 1620} ||
      ContentViewport(2560, 1080) != PixelRect{320, 0, 1920, 1080})
    throw std::runtime_error("Uncentered 16:9 content");
  CheckClicks(session.window, {1440, 900, 2880, 1800});
  CheckClicks(session.window, {2560, 1080, 2560, 1080});
  std::cout << "16:10 and ultrawide clicks=ok\n";
#endif
  int pass = 0;
  for (int scale : {1, 2, 1}) {
    // OpenGL 的默认帧缓冲跟随原生窗口，单独重设 bgfx 尺寸不会增加可读像素。
    // 让原生客户区匹配模拟的物理尺寸，ImGui 仍使用 320×180 的逻辑视口。
    const bool gl = actual == bgfx::RendererType::OpenGL ||
                    actual == bgfx::RendererType::OpenGLES;
    if (gl && (!SDL_SetWindowSize(session.window, 320 * scale, 180 * scale) ||
               !SDL_SyncWindow(session.window)))
      throw std::runtime_error(SDL_GetError());
    SDL_PumpEvents();
    auto size = MeasureWindow(session.window, gl ? 0 : scale);
    if (gl) {
      size.width = 320;
      size.height = 180;
    }
    if (size.width != 320 || size.height != 180 ||
        size.pixel_width != 320 * scale || size.pixel_height != 180 * scale)
      throw std::runtime_error("Unexpected simulated window size");
    size.Resize(init.swapChain, init.reset);
    const auto clip = CheckOverlay(size, scale);
    // 背景清黑，前景仅在计算出的物理裁剪框中清白。
    bgfx::setViewRect(0, 0, 0, size.pixel_width, size.pixel_height);
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x000000ff);
    bgfx::setViewRect(1, clip.x, clip.y, clip.width, clip.height);
    bgfx::setViewClear(1, BGFX_CLEAR_COLOR, 0xffffffff);
    for (int i = 0; i < 3; ++i) {
      bgfx::touch(0);
      bgfx::touch(1);
      // D3D12 读上一张交换链图像。先画一张，再请求回读。
      if (i == (actual == bgfx::RendererType::Direct3D12 ? 1 : 0) && readback)
        bgfx::requestScreenShot(BGFX_INVALID_HANDLE, "retina");
      bgfx::frame();
    }
    ++pass;
    const auto* stats = bgfx::getStats();
    if (stats->width != size.pixel_width || stats->height != size.pixel_height)
      throw std::runtime_error("bgfx backbuffer did not resize");
    if (readback && capture.verified != pass)
      throw std::runtime_error("Backbuffer readback missing or incorrect");
    std::cout << "simulated=" << scale << "x backbuffer=" << stats->width
              << "x" << stats->height << " clip=ok";
#ifdef ANYDIVA_PROBE_IMGUI
    std::cout << " imgui=ok";
#endif
    if (readback)
      std::cout << " readback=ok";
    std::cout << '\n';
  }
}
}  // namespace

int main(int argc, char** argv) {
  std::string backend = "auto";
  bool simulate = false, fullscreen = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--backend" && i + 1 < argc)
      backend = argv[++i];
    else if (arg == "--simulate-retina" && !fullscreen)
      simulate = true;
    else if (arg == "--check-fullscreen" && !simulate)
      fullscreen = true;
    else {
      std::cerr << "Usage: desktop_probe [--backend "
                   "auto|d3d11|d3d12|vulkan|opengl|gles|metal|noop] "
                   "[--simulate-retina | --check-fullscreen]\n";
      return 2;
    }
  }
  try {
#ifndef ANYDIVA_PROBE_IMGUI
    if (fullscreen)
      throw std::runtime_error("Fullscreen clicks require the desktop build");
#endif
    Readback capture;
    Session session;
    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_VIDEO))
      throw std::runtime_error(SDL_GetError());
    session.window = anydiva::platform::CreateNativeWindow(
        "AnyDIVA desktop probe", 320, 180,
        SDL_WINDOW_HIDDEN | (fullscreen ? SDL_WINDOW_RESIZABLE : 0));
    constexpr auto graphics =
        SDL_WINDOW_OPENGL | SDL_WINDOW_METAL | SDL_WINDOW_VULKAN;
    if (SDL_GetWindowFlags(session.window) & graphics)
      throw std::runtime_error("SDL selected a graphics backend before bgfx");

    // Wayland 在显示时才配置顶层窗口，图形后端需要它接收帧回调。
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver)
      throw std::runtime_error(SDL_GetError());
    if (backend != "noop" && std::string_view(driver) == "wayland" &&
        !SDL_ShowWindow(session.window))
      throw std::runtime_error(SDL_GetError());
    bgfx::Init init;
    anydiva::platform::ConfigureNativeWindow(session.window, backend, init,
                                           simulate ? 1 : 0);
    if (simulate)
      init.callback = &capture;
    const auto [width, height, pixels_w, pixels_h] =
        MeasureWindow(session.window);
    std::cout << "SDL driver=" << driver << " window=" << width << "x" << height
              << " drawable=" << pixels_w << "x" << pixels_h
              << " requested=" << backend << std::endl;
    session.ready = bgfx::init(init);
    if (!session.ready)
      throw std::runtime_error("bgfx initialization failed");
    const auto actual = bgfx::getRendererType();
    if ((!init.fallback && actual != init.type) ||
        (actual == bgfx::RendererType::Noop && backend != "noop"))
      throw std::runtime_error("Requested graphics backend unavailable");

#ifdef ANYDIVA_PROBE_IMGUI
    if (fullscreen) {
      CheckFullscreen(session, init);
      return 0;
    }
#endif
    if (simulate) {
      SimulateRetina(session, capture, init);
      std::cout << "bgfx renderer=" << bgfx::getRendererName(actual)
                << " frames=9\n";
      return 0;
    }
    bgfx::setViewRect(0, 0, 0, uint16_t(pixels_w), uint16_t(pixels_h));
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x142839ff);
    for (int i = 0; i < 3; ++i) {
      SDL_PumpEvents();
      bgfx::touch(0);
      bgfx::frame();
    }
    const auto* stats = bgfx::getStats();
    if (stats->width != pixels_w || stats->height != pixels_h)
      throw std::runtime_error("bgfx backbuffer does not match SDL drawable");
    std::cout << "bgfx renderer=" << bgfx::getRendererName(actual)
              << " frames=3\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Desktop probe failed: " << error.what() << '\n';
    return 1;
  }
}
