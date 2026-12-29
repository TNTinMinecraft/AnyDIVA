#ifndef ANYDIVA_SRC_RESOURCES_CAMERA_SETTINGS_H_
#define ANYDIVA_SRC_RESOURCES_CAMERA_SETTINGS_H_

#include <filesystem>
#include <string_view>

namespace anydiva {

/// CameraSetterMM+ 的仰角控制。阈值单位为度，兼容标志仅用于选择已有演员状态。
struct CameraSettings {
  bool enabled = false;
  float actor_angle = 11.8f;
  float camera_angle = 5.f;
  bool old_address = false;
};

/// 从本次挂载的 ROM 根取只读设置。未挂载或禁用模组时保持关闭。
CameraSettings ReadCameraSettings(const std::filesystem::path& root);

/// 仅供已确认启用的组件解析 [general]。缺少 mmp_mode 时沿用原组件缺省值零。
CameraSettings ParseCameraSettings(std::string_view ini);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_CAMERA_SETTINGS_H_
