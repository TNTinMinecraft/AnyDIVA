#ifndef ANYDIVA_SRC_PLATFORM_NUMBER_H_
#define ANYDIVA_SRC_PLATFORM_NUMBER_H_

#include <charconv>

#ifdef ANYDIVA_USE_FAST_FLOAT
#include <fast_float/fast_float.h>

#include <concepts>
#include <system_error>
#endif

namespace anydiva::platform {

template <class T>
std::from_chars_result FromChars(const char* first, const char* last,
                                 T& value) noexcept {
  return std::from_chars(first, last, value);
}

#ifdef ANYDIVA_USE_FAST_FLOAT
// Some libc++ versions only implement integer std::from_chars.
template <std::floating_point T>
std::from_chars_result FromChars(const char* first, const char* last,
                                 T& value) noexcept {
  // fast_float can write zero or infinity on range errors. Preserve the
  // std::from_chars guarantee that a failed conversion leaves value unchanged.
  T parsed{};
  const auto result = fast_float::from_chars(first, last, parsed);
  if (result.ec == std::errc{})
    value = parsed;
  return {result.ptr, result.ec};
}
#endif

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_NUMBER_H_
