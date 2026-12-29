#ifndef ANYDIVA_SRC_RESOURCES_DSC_INTERNAL_H_
#define ANYDIVA_SRC_RESOURCES_DSC_INTERNAL_H_

#include <array>
#include <cstdint>
#include <numbers>
#include <span>

#include "resources/dsc.h"

namespace anydiva::dsc_internal {

inline constexpr float kPi = std::numbers::pi_v<float>;

/// 原版 2503ED 和 256C74 都将角度截断到一圈 65536 格，取有符号低 16 位。
inline float ActorYaw(float degrees) {
  const auto units = static_cast<std::int32_t>(degrees * (65536.f / 360.f));
  return static_cast<std::int16_t>(units) * (kPi / 32768.f);
}

// 色调范围与镜头插值都按分量相减。运算符仅由 DSC 的投影和采样实现引入。
inline DscVector operator-(DscVector a, DscVector b) {
  return {a.x - b.x, a.y - b.y, a.z - b.z};
}

// 旧参数在需要时补齐为现代指令宽度。storage 由调用方逐条清零，返回视图可能借用
// args 或 storage，二者在当前指令投影结束前都必须有效。
std::span<const int> AdaptLegacyArguments(int op, std::span<const int> args,
                                          std::array<int, 24>& storage);

}  // namespace anydiva::dsc_internal

#endif  // ANYDIVA_SRC_RESOURCES_DSC_INTERNAL_H_
