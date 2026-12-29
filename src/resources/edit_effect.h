#ifndef ANYDIVA_SRC_RESOURCES_EDIT_EFFECT_H_
#define ANYDIVA_SRC_RESOURCES_EDIT_EFFECT_H_

namespace anydiva {
/// 原始循环属性表只有 84 项。模组可以另配编号更大的 AET 与 SPR，
/// 文件名只由非负十进制编号构造。缺件仍交给资源预检和实际装配判定。
constexpr bool CanResolveEditEffect(int id, bool mod_definition) {
  return id >= 0 && (id < 84 || mod_definition);
}
}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_EDIT_EFFECT_H_
