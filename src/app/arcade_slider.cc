#include "app/arcade_slider.h"

#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace anydiva {
namespace {

// 仅接受形如 0x0001,-22988,-23351 的三列，不允许把溢出数字截断成触点。
bool Number(std::string_view& line, int& value, int base, char separator) {
  const auto end = line.data() + line.size();
  const auto result = std::from_chars(line.data(), end, value, base);
  if (result.ec != std::errc{})
    return false;
  if (!separator)
    return result.ptr == end;
  if (result.ptr == end || *result.ptr != separator)
    return false;
  line.remove_prefix(static_cast<std::size_t>(result.ptr - line.data()) + 1);
  return true;
}

}  // namespace

bool ArcadeSlider::Load(const std::filesystem::path& root) {
  points_.clear();
  const auto path = root / "touch_slider_data.csv";
  std::error_code ec;
  if (root.empty() || std::filesystem::file_size(path, ec) > 256 * 1024 || ec)
    return false;
  std::ifstream input(path);
  std::vector<Point> points;
  std::string text;
  while (std::getline(input, text)) {
    std::string_view line = text;
    if (line.ends_with('\r'))
      line.remove_suffix(1);
    if (line.empty())
      continue;
    if (!line.starts_with("0x") || points.size() >= 4096)
      return false;
    line.remove_prefix(2);
    int bits, x, y;
    if (!Number(line, bits, 16, ',') || !Number(line, x, 10, ',') ||
        !Number(line, y, 10, 0) || bits < 0 || bits > 65535 || x < -32768 ||
        x > 32767 || y < -32768 || y > 32767)
      return false;
    // ROM 含同一掩码对应多组坐标的记录，保留全部坐标，不能先按掩码去重。
    points.push_back({x, y, static_cast<std::uint16_t>(bits)});
  }
  if (!input.eof() || points.empty())
    return false;
  points_.swap(points);
  return true;
}

std::uint16_t ArcadeSlider::Contacts(int x, int y) const {
  // 单个 SDL 摇杆的静止中心不能解释为两根手指。表中的曲线仅用于驱动圆形限幅后
  // 丢失原始字节值的组合，允许轴归一化出现少量舍入差。
  if (std::abs(x) < 256 && std::abs(y) < 256)
    return 0;
  for (const auto& point : points_)
    if (std::abs(x - point.x) <= 2 && std::abs(y - point.y) <= 2)
      return point.contacts;
  // 不限幅的硬件以 X 为低字节、Y 为高字节。SDL 将无符号 HID 范围平移到有符号轴。
  return static_cast<std::uint16_t>(((x + 32768) >> 8) |
                                    ((y + 32768) & 0xff00));
}

void ArcadeSlider::Half::Release() {
  blocked |= center >= 0;
  direction = 0;
  center = -1;
}

int ArcadeSlider::Half::Move(std::uint16_t contacts, bool playing) {
  if (!contacts || !playing || blocked) {
    Release();
    blocked = contacts != 0;
    return 0;
  }
  // 触点宽度改变时半格漂移不代表反向滑动。用两倍格坐标记录中心，
  // 至少移动一整格才触发，保持至离手或反向。原机手势阈值尚待专用硬件核验。
  int sum = 0, count = 0;
  for (int i = 0; i < 16; ++i) {
    if (contacts & (1u << i)) {
      sum += 2 * i;
      ++count;
    }
  }
  const int next = (sum + count / 2) / count;
  if (center < 0)
    center = next;
  else if (std::abs(next - center) >= 2) {
    direction = next > center ? 1 : -1;
    center = next;
  }
  return direction;
}

}  // namespace anydiva
