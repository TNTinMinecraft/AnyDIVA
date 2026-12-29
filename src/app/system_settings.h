#ifndef ANYDIVA_SRC_APP_SYSTEM_SETTINGS_H_
#define ANYDIVA_SRC_APP_SYSTEM_SETTINGS_H_

#include <string>

namespace anydiva {

/// 保存用户选定的屏幕和窗口像素大小。display 为 -1 时沿用启动器的窗口位置和大小。
struct WindowChoice {
  int display = -1;
  int mode = 0;  // 0 窗口，1 无边框桌面，2 独占全屏。
  int width = 0;
  int height = 0;
  bool operator==(const WindowChoice&) const = default;
};

/// 菜单分辨率百分比独立于 F5 超采样。默认档保留旧版自适应阴影和 512×256 反射。
struct SceneQuality {
  int percent = 100;
  int shadow = 3;
  int reflection = 3;
  bool operator==(const SceneQuality&) const = default;
};

/// 设备名按 SDL 返回的 UTF-8 原文存储，空名称代表跟随系统默认设备。
struct SystemSettings {
  std::string audio_device;
  WindowChoice window;
  SceneQuality quality;
  bool auto_save = true;
  bool operator==(const SystemSettings&) const = default;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_APP_SYSTEM_SETTINGS_H_
