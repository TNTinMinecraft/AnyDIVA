#include "resources/cp932.h"

#include <cstdint>
#include <stdexcept>

namespace anydiva::unicode {
namespace {
// 行对应 81..9F、E0..FC，列对应 40..7E、80..FC。未分配的组合为零。
constexpr std::uint16_t kDoubleByte[60][188] = {
#include "cpk/cp932_table.inc"
};

// CP932 的所有映射都在基本多文种平面内，不产生代理码点。
void AppendBmp(std::string& out, unsigned code) {
  if (code < 0x80) {
    out.push_back(static_cast<char>(code));
    return;
  }
  if (code < 0x800) {
    out.push_back(static_cast<char>(0xc0 | (code >> 6)));
  } else {
    out.push_back(static_cast<char>(0xe0 | (code >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
  }
  out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
}
}  // namespace

std::string Cp932ToUtf8(std::string_view bytes) {
  std::string result;
  result.reserve(bytes.size());
  for (std::size_t pos = 0; pos < bytes.size();) {
    const auto lead = static_cast<unsigned char>(bytes[pos++]);
    // 保留既有读取器对单字节 80 的处理。A0 和 FD..FF 不作私用字符。
    if (lead <= 0x80) {
      AppendBmp(result, lead);
    } else if (lead >= 0xa1 && lead <= 0xdf) {
      AppendBmp(result, 0xff61 + lead - 0xa1);
    } else {
      if (lead == 0xa0 || lead > 0xfc)
        throw std::runtime_error("Invalid CP932 lead byte");
      if (pos == bytes.size())
        throw std::runtime_error("Truncated CP932 character");
      const auto trail = static_cast<unsigned char>(bytes[pos++]);
      if (trail < 0x40 || trail == 0x7f || trail > 0xfc)
        throw std::runtime_error("Invalid CP932 trail byte");
      const auto row = lead < 0xa0 ? lead - 0x81 : 31 + lead - 0xe0;
      const auto column = trail - 0x40 - (trail > 0x7f);
      const auto code = kDoubleByte[row][column];
      if (!code)
        throw std::runtime_error("Unassigned CP932 character");
      AppendBmp(result, code);
    }
  }
  return result;
}
}  // namespace anydiva::unicode
