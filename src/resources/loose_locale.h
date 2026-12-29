#ifndef ANYDIVA_SRC_RESOURCES_LOOSE_LOCALE_H_
#define ANYDIVA_SRC_RESOURCES_LOOSE_LOCALE_H_

#include <filesystem>
#include <string_view>

namespace anydiva {
/// 只为已选定的解包库解析原始语言图集目录。无可用图集时返回空，不改变主曲库。
std::filesystem::path LooseLanguageArt(const std::filesystem::path& rom,
                                       std::string_view language);
}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_LOOSE_LOCALE_H_
