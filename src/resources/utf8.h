#ifndef ANYDIVA_SRC_RESOURCES_UTF8_H_
#define ANYDIVA_SRC_RESOURCES_UTF8_H_

#include <string_view>

namespace anydiva::unicode {

/// 从 UTF-8 字节串取一个码点，并移动只读视图。非空输入至少消费一个字节。
/// 空串和非法序列返回 0x110000，借此与 ROM 正常出现的 U+FFFD 区分。
inline char32_t NextCodepoint(std::string_view& text) noexcept {
  constexpr char32_t invalid = 0x110000;
  if (text.empty())
    return invalid;
  const auto first = static_cast<unsigned char>(text.front());
  text.remove_prefix(1);
  if (first < 0x80)
    return first;
  if (first < 0xc2 || first > 0xf4)
    return invalid;
  const int count = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
  char32_t code = first & (0x3f >> count);
  for (int i = 0; i < count; ++i) {
    if (text.empty() || (text.front() & 0xc0) != 0x80)
      return invalid;
    code = (code << 6) | (text.front() & 0x3f);
    text.remove_prefix(1);
  }
  if ((count == 2 && code < 0x800) || (count == 3 && code < 0x10000) ||
      (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff)
    return invalid;
  return code;
}
}  // namespace anydiva::unicode

#endif  // ANYDIVA_SRC_RESOURCES_UTF8_H_
