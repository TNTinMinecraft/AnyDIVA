#include "video/android/SDL_androidvideo.h"
#include "video/android/SDL_androidwindow.h"

// SDL 2.32.8 的 onNativeSurfaceDestroyed 总是等待 backup_done，但外部
// 上下文不会走 SDL 的 EGL 备份路径。由 bgfx 线程完成同步关闭后再允许释放窗口。
void AnyDivaSetSurfaceIdle(SDL_bool idle) {
  Android_ActivityMutex_Lock();
  if (Android_Window && Android_Window->driverdata) {
    SDL_WindowData* data = (SDL_WindowData*)Android_Window->driverdata;
    data->backup_done = idle;
  }
  Android_ActivityMutex_Unlock();
}
