#ifndef ANYDIVA_SRC_MENU_OPTION_TEXT_H_
#define ANYDIVA_SRC_MENU_OPTION_TEXT_H_

#include <filesystem>
#include <string>
#include <string_view>

namespace anydiva {

/// 选项页的动态文字来自基础 ROM 的 lang2，与 AET/SPR 所在的语言包分开。
class OptionText {
 public:
  /// code 使用 MenuLocale 的语言码，空串表示日文。加载失败会清空旧语言。
  bool Load(const std::filesystem::path& rom_root, std::string_view code);

  /// 有效结果借用当前表，重新加载后失效。缺项、占位符和坏字符串直接返回
  /// 调用方的 fallback 视图，调用方需保证其生命周期。
  std::string_view Lookup(int id, std::string_view fallback) const;

 private:
  std::string table_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_OPTION_TEXT_H_
