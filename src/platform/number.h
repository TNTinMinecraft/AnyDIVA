#ifndef ANYDIVA_SRC_PLATFORM_NUMBER_H_
#define ANYDIVA_SRC_PLATFORM_NUMBER_H_

#include <charconv>
#include <concepts>
#include <system_error>

#ifdef ANYDIVA_USE_FAST_FLOAT
#include <fast_float/fast_float.h>
#endif

namespace anydiva::platform {

template <class T>
std::from_chars_result FromChars(const char* first, const char* last,
                                 T& value) noexcept {
  return std::from_chars(first, last, value);
}

template <std::floating_point T>
std::from_chars_result FromChars(const char* first, const char* last,
                                 T& value) noexcept {
  // Both fast_float and some libc++ versions write zero or infinity on
  // range errors. Only publish a successful conversion.
  T parsed{};
#ifdef ANYDIVA_USE_FAST_FLOAT
  const auto result = fast_float::from_chars(first, last, parsed);
#else
  const auto result = std::from_chars(first, last, parsed);
#endif
  if (result.ec == std::errc{})
    value = parsed;
  return {result.ptr, result.ec};
}

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_NUMBER_H_
