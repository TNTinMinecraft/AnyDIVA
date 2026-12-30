#include "resources/camera_settings.h"

#include <cmath>
#include <string>

#include "platform/number.h"

namespace anydiva {
namespace {
using std::string_view;

// 配置项只包含 ASCII。逐行处理，不解释快捷键、DSC 替换表或其他节。
string_view Trim(string_view value) {
  constexpr string_view spaces = " \t\r\n";
  const auto first = value.find_first_not_of(spaces);
  if (first == value.npos)
    return {};
  return value.substr(first, value.find_last_not_of(spaces) - first + 1);
}

// INI 键不区分大小写，不依赖当前操作系统的语言区域。
bool Matches(string_view text, string_view lower) {
  if (text.size() != lower.size())
    return false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    char c = text[i];
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
    if (c != lower[i])
      return false;
  }
  return true;
}

// 跳过初始正号和可选的一对引号。绝不将无效或非有限的角度传给镜头计算。
template <typename T>
T Number(string_view value, T fallback) {
  if (value.size() > 1 && (value.front() == '"' || value.front() == '\'') &&
      value.front() == value.back())
    value = Trim(value.substr(1, value.size() - 2));
  if (value.starts_with('+')) {
    value.remove_prefix(1);
    if (value.starts_with('-'))
      return fallback;
  }
  if (value.empty())
    return fallback;
  T result{};
  const auto* end = value.data() + value.size();
  const auto parsed = platform::FromChars(value.data(), end, result);
  return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(result)
             ? result
             : fallback;
}
}  // namespace

CameraSettings ParseCameraSettings(std::string_view ini) {
  // Windows 配置文件可以是 UTF-16LE。仅配置键及数值需要转成 ASCII，
  // 非 ASCII 码元用占位符保留边界，不能误读成另一个有效的键。
  std::string narrow;
  if (ini.starts_with("\xff\xfe")) {
    narrow.reserve(ini.size() / 2);
    for (std::size_t i = 2; i + 1 < ini.size(); i += 2)
      narrow += !ini[i + 1] && static_cast<unsigned char>(ini[i]) < 128 ? ini[i]
                                                                        : '?';
    ini = narrow;
  } else if (ini.starts_with("\xef\xbb\xbf")) {
    ini.remove_prefix(3);
  }

  CameraSettings result;
  result.enabled = true;
  bool general = false;
  bool manual = false;
  while (!ini.empty()) {
    const auto end = ini.find('\n');
    auto line = ini.substr(0, end);
    ini.remove_prefix(end == ini.npos ? ini.size() : end + 1);
    line = Trim(line.substr(0, line.find_first_of(";#")));
    if (line.starts_with('[')) {
      general = line.ends_with(']') &&
                Matches(Trim(line.substr(1, line.size() - 2)), "general");
      continue;
    }
    const auto equal = line.find('=');
    if (!general || equal == line.npos)
      continue;
    const auto key = Trim(line.substr(0, equal));
    const auto value = Trim(line.substr(equal + 1));
    if (Matches(key, "mmp_mode"))
      result.enabled = Number(value, 0) == 0;
    else if (Matches(key, "enable_by_toggle"))
      manual = Number(value, 0) > 0;
    else if (Matches(key, "soundness_angle_p"))
      result.actor_angle = Number(value, result.actor_angle);
    else if (Matches(key, "soundness_angle_c"))
      result.camera_angle = Number(value, result.camera_angle);
    else if (Matches(key, "old_address"))
      result.old_address = Number(value, 0) != 0;
  }
  // 手动模式启动时没有收到插件的切换键，不能自动进入仰角判断。
  result.enabled = result.enabled && !manual;
  return result;
}

}  // namespace anydiva
