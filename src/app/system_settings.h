#ifndef ANYDIVA_SRC_APP_SYSTEM_SETTINGS_H_
#define ANYDIVA_SRC_APP_SYSTEM_SETTINGS_H_

#include <algorithm>
#include <string>

namespace anydiva {

/// 保存用户选定的屏幕和 SDL 窗口逻辑大小。display 为 -1 时沿用启动器的窗口位置和大小。
struct WindowChoice {
  int display = -1;
  int mode = 0;  // 0 窗口，1 无边框桌面，2 独占全屏。
  int width = 0;
  int height = 0;
  bool operator==(const WindowChoice&) const = default;
};

/// 3D 渲染分辨率相对内容视口，F5 超采样另计。
struct SceneQuality {
  static constexpr int kMinPercent = 50, kMaxPercent = 100;
  int percent = kMaxPercent;
  int shadow = 4;
  int reflection = 4;
  bool operator==(const SceneQuality&) const = default;

  /// 4A5AA6 按比例截断缩图尺寸。超采样档位 0、1、2 对应 1、1.5、2 倍。
  constexpr int RenderPixels(int pixels, int scale = 0) const {
    const int ratio = std::clamp(percent, kMinPercent, kMaxPercent);
    return std::max(ratio < 100 ? 4 : 1, pixels * (scale + 2) * ratio / 200);
  }

  /// CBBEC0 的五档为 4/8 到 8/8。MM 非 SSS 使用较小的阴影基准图。
  constexpr int ShadowSize(bool compact) const {
    return (compact ? 128 : 256) * (4 + std::clamp(shadow, 0, 4));
  }

  constexpr int ReflectionWidth() const {
    return 64 * (4 + std::clamp(reflection, 0, 4));
  }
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
