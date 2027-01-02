#ifndef ANYDIVA_SRC_PLATFORM_NATIVE_WINDOW_H_
#define ANYDIVA_SRC_PLATFORM_NATIVE_WINDOW_H_

#include <cstdint>
#include <string>

#include <bgfx/bgfx.h>

struct SDL_Window;

namespace anydiva::platform {

// Android 宿主持有供当前 bgfx 设备使用的 ANativeWindow 引用，设备关闭后再清除。
inline constexpr char kAndroidRenderWindow[] = "anydiva.android.render_window";

// SDL3 可以合并相邻的暂停、恢复事件，宿主和播放器都要核对实际 Surface。
bool AndroidSurfaceChanged(SDL_Window* window);

// 宽高与 SDL 鼠标坐标均为逻辑单位。离线抽帧可关闭高 DPI 以指定输出像素数。
SDL_Window* CreateNativeWindow(const char* title, int width, int height,
                               std::uint64_t flags, bool high_dpi = true);

struct WindowMetrics {
  int width{}, height{}, pixel_width{}, pixel_height{};

  float ScaleX() const { return float(pixel_width) / width; }
  float ScaleY() const { return float(pixel_height) / height; }

  // 屏幕缩放变化可能只改变像素数。保留交换链的格式、采样和原生句柄。
  void Resize(bgfx::SwapChain& chain, std::uint32_t reset) const;
};

// 逻辑裁剪框向外取整到像素边界，超出交换链的部分不提交。
struct PixelRect {
  int x{}, y{}, width{}, height{};
  bool operator==(const PixelRect&) const = default;
};

// 原版菜单、演出和 HUD 共用居中的 16:9 画幅。参数与返回值均为物理像素。
PixelRect ContentViewport(int width, int height);

struct FramebufferScale {
  float x, y;
  int pixel_width, pixel_height;

  PixelRect Clip(float left, float top, float right, float bottom) const;
};

// 默认向 SDL 读取实际像素数。测试时可在不改变窗口和系统设置的情况下指定倍率。
WindowMetrics MeasureWindow(SDL_Window* window, int test_scale = 0);

// 在 SDL 视频线程调用。窗口和显示连接由 SDL 持有，必须存活到 bgfx 关闭。
// 交换链使用实际像素大小。仅 auto 允许回退。
void ConfigureNativeWindow(SDL_Window* window, const std::string& backend,
                           bgfx::Init& init, int test_scale = 0);

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_NATIVE_WINDOW_H_
