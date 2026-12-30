#ifndef ANYDIVA_SRC_PLATFORM_NATIVE_WINDOW_H_
#define ANYDIVA_SRC_PLATFORM_NATIVE_WINDOW_H_

#include <string>

#include <bgfx/bgfx.h>

struct SDL_Window;

namespace anydiva::platform {

// 在 SDL 视频线程调用。窗口和显示连接由 SDL 持有，必须存活到 bgfx 关闭。
// 仅 auto 允许回退。后端名或窗口系统不受支持时抛出异常。
void ConfigureNativeWindow(SDL_Window* window, const std::string& backend,
                           bgfx::Init& init);

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_NATIVE_WINDOW_H_
