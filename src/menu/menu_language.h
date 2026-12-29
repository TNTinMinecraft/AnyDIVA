#ifndef ANYDIVA_SRC_MENU_MENU_LANGUAGE_H_
#define ANYDIVA_SRC_MENU_MENU_LANGUAGE_H_

#include <array>
#include <string_view>

namespace anydiva {

struct MenuLanguage {
  std::string_view code;
  std::string_view label;
};

// 代码与本机 Steam 资源目录保持一致，界面显示各语言的自称。
inline constexpr std::array<MenuLanguage, 9> kMenuLanguages{{
    {"ja", "日本語"},
    {"cn", "简体中文"},
    {"tw", "繁體中文"},
    {"en", "English"},
    {"fr", "Français"},
    {"ge", "Deutsch"},
    {"it", "Italiano"},
    {"kr", "한국어"},
    {"sp", "Español"},
}};

/// 接受 ROM 目录代码和常用区域别名。未知值返回空，调用方可据此拒绝非法命令行参数。
std::string_view MenuLanguageCode(std::string_view input) noexcept;

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_MENU_LANGUAGE_H_
