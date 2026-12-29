#include "resources/camera_settings.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "resources/asset_io.h"
#include "resources/mod_plan.h"

namespace {
namespace fs = std::filesystem;
using anydiva::CameraSettings;
using anydiva::MountAssets;
using anydiva::ParseCameraSettings;
using anydiva::ReadCameraSettings;

void Require(bool value, const char* message) {
  if (!value)
    throw std::runtime_error(message);
}

// 配置键不受语言区域影响。其他节中的同名项与系统默认镜头无关。
void CheckIni() {
  const auto defaults = ParseCameraSettings("[general]\n");
  Require(defaults.enabled && defaults.actor_angle == 11.8f &&
              defaults.camera_angle == 5.f && !defaults.old_address,
          "unexpected INI defaults");
  Require(
      !ParseCameraSettings("[general]\nenable_by_toggle=1\nmmp_mode=0").enabled,
      "toggle must not auto-activate");
  const auto mixed = ParseCameraSettings(
      "\xef\xbb\xbf [GENERAL] ; comment\r\n"
      "MMP_MODE= 0\r\n soundness_angle_p = +12.25 ; degrees\r\n"
      "Soundness_Angle_C='-2.5'\r\nOLD_ADDRESS = 1\n"
      "[DATA]\nmmp_mode=1\nsoundness_angle_c=42");
  Require(mixed.enabled && mixed.actor_angle == 12.25f &&
              mixed.camera_angle == -2.5f && mixed.old_address,
          "wrong section, sign or key case");
  const auto invalid = ParseCameraSettings(
      "[general]\nsoundness_angle_p=NaN\nsoundness_angle_c=3x\n"
      "old_address=1.5\nmmp_mode=2");
  Require(!invalid.enabled && !invalid.old_address &&
              invalid.actor_angle == 11.8f && invalid.camera_angle == 5.f,
          "invalid threshold escaped validation");
  std::string wide("\xff\xfe");
  for (char c : std::string_view("[general]\nsoundness_angle_c=8.25")) {
    wide += c;
    wide += '\0';
  }
  Require(ParseCameraSettings(wide).camera_angle == 8.25f, "UTF-16LE INI");
}

// 全部合成内容写入独占的临时树。即使断言失败也只清理本次创建的文件。
struct Fixture {
  fs::path root =
      fs::temp_directory_path() /
      ("anydiva-camera-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));

  Fixture() { Require(fs::create_directory(root), "temporary path exists"); }

  ~Fixture() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

// 测试只创建配置和普通资源，组件声明仅作 INI 定位标记。
void Write(const fs::path& path, std::string_view data) {
  fs::create_directories(path.parent_path());
  std::ofstream file(path, std::ios::binary);
  Require(bool(file << data), "fixture write failed");
}

// 同时验证白名单、禁用、外接目录、父路径拒绝和热切换时新旧挂载的独立性。
void CheckMounts() {
  const Fixture fixture;
  const auto game = fixture.root / "game";
  const auto mods = game / "custom";
  const auto a = mods / "renamed";
  const auto b = mods / "second";
  const auto ini = a / "settings/CameraSetterMM+.ini";
  Write(game / "rom/pv_db.txt", "empty");
  Write(game / "config.toml",
        "enabled=true\nmods='custom'\npriority=['renamed','second']");
  Write(a / "config.toml",
        "enabled=true\nmmp_mode=1\ndll=['settings/CAMERASETTERMM+.DLL']");
  Write(ini, "[general]\nmmp_mode=0\nsoundness_angle_p=9.5");
  Write(b / "config.toml", "enabled=true\ndll=['CameraSetterMM+.dll']");
  Write(b / "CameraSetterMM+.ini",
        "[general]\nsoundness_angle_p=15\nold_address=1");
  auto first = MountAssets(game);
  const auto original = ReadCameraSettings(first->Root());
  Require(
      original.enabled && original.actor_angle == 9.5f && !original.old_address,
      "TOML mode, lower priority or missing include won over active INI");
  Require(!ReadCameraSettings(game / "rom").enabled,
          "unmounted ROM inherited unrelated settings");
  anydiva::AssetOptions options;
  options.mods = false;
  const auto plain = MountAssets(game, options);
  Require(!ReadCameraSettings(plain->Root()).enabled,
          "disabled mods still applied");
  Write(ini, "[general]\nmmp_mode=1");
  const auto updated = MountAssets(game);
  Require(!ReadCameraSettings(updated->Root()).enabled &&
              ReadCameraSettings(first->Root()).enabled,
          "INI off lost priority or changed old mount");
  Write(a / "config.toml", "enabled=false\ndll=['CameraSetterMM+.dll']");
  options.mods = true;
  options.mods_dir = mods;
  const auto external = MountAssets(game / "rom", options);
  const auto second = ReadCameraSettings(external->Root());
  Require(second.enabled && second.actor_angle == 15.f && second.old_address,
          "disabled or external mod resolution");
  Write(game / "config.toml", "mods='custom'\npriority=['renamed']");
  Write(a / "config.toml", "dll=['../second/CameraSetterMM+.dll']");
  const auto unsafe = anydiva::ReadModPlan(game, "cn");
  Require(!unsafe.camera.enabled && !unsafe.warnings.empty(),
          "parent path or excluded plugin was accepted");
  Write(a / "config.toml", "include=['.']\ndll=['unrelated.dll']");
  Write(a / "CameraSetterMM+.ini", "[general]\nmmp_mode=0");
  Require(!anydiva::ReadModPlan(game, "cn").camera.enabled,
          "stray INI activated a component");
  Write(game / "config.toml", "enabled=false\nmods='custom'");
  Require(!anydiva::ReadModPlan(game, "cn").camera.enabled,
          "global enable switch ignored");
  const auto old_root = first->Root();
  first.reset();
  Require(!ReadCameraSettings(old_root).enabled, "unmounted camera leaked");
}

// 独立只读抽查，供安装布局验证。用户改过的阈值只打印，不要求特定数值。
void Inspect(const fs::path& game) {
  const auto mount = MountAssets(game);
  const CameraSettings settings = ReadCameraSettings(mount->Root());
  const auto plan = anydiva::ReadModPlan(game, "cn");
  Require(settings.enabled == plan.camera.enabled &&
              settings.actor_angle == plan.camera.actor_angle &&
              settings.camera_angle == plan.camera.camera_angle &&
              settings.old_address == plan.camera.old_address,
          "mounted settings differ from the active mod plan");
  std::cout << "Camera settings enabled=" << settings.enabled
            << " actor_angle=" << settings.actor_angle
            << " camera_angle=" << settings.camera_angle
            << " old_address=" << settings.old_address << '\n';
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Require(argc <= 2, "usage: camera_settings_test [game-root]");
    CheckIni();
    CheckMounts();
    if (argc == 2)
      Inspect(argv[1]);
    std::cout << "Camera settings checks passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
