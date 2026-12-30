#ifndef ANYDIVA_SRC_RESOURCES_CP932_H_
#define ANYDIVA_SRC_RESOURCES_CP932_H_

#include <string>
#include <string_view>

namespace anydiva::unicode {

/// 按归档的 CP932 约定转成 UTF-8。非法、未分配或截断的序列抛出
/// std::runtime_error，不用替换字符合并本应不同的成员名。
std::string Cp932ToUtf8(std::string_view bytes);

}  // namespace anydiva::unicode
#endif  // ANYDIVA_SRC_RESOURCES_CP932_H_
