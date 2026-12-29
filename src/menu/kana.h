#ifndef ANYDIVA_SRC_MENU_KANA_H_
#define ANYDIVA_SRC_MENU_KANA_H_

#include <algorithm>
#include <string_view>

#include "resources/utf8.h"

namespace anydiva::kana {

/// 只对排序和分组折叠读音，保留 ROM 文本供搜索和显示。原版抓帧 10220 中
/// 「じゅ…」排在「しろ…」前，「しーく…」不夹在「しん…」与「すい…」之间。
/// 这是与抓帧相符的比较规则，未验证所有同音词的原版次序。
inline char32_t Next(std::string_view& text) noexcept {
  constexpr std::u32string_view marked =
      U"がぎぐげござじずぜぞだぢづでどばびぶべぼぱぴぷぺぽゔ";
  constexpr std::u32string_view plain =
      U"かきくけこさしすせそたちつてとはひふへほはひふへほう";
  static_assert(marked.size() == plain.size());
  while (!text.empty()) {
    char32_t code = unicode::NextCodepoint(text);
    if (code == U'ー' || code == U'\u3099' || code == U'\u309a' ||
        code == U'　' || code == U' ')
      continue;
    if (code >= U'ァ' && code <= U'ヶ')
      code -= U'ァ' - U'ぁ';
    const auto pos = marked.find(code);
    return pos == marked.npos ? code : plain[pos];
  }
  return 0;
}

/// 对应 sort_name 的 01…10 锚点。缺少读音或首字不是假名时只在“全部”中显示。
inline int Group(std::string_view reading) noexcept {
  constexpr std::u32string_view boundaries = U"かさたなはまやらわ";
  const char32_t initial = Next(reading);
  if (initial < U'ぁ' || initial > U'ゖ')
    return 0;
  return 1 +
         int(std::upper_bound(boundaries.begin(), boundaries.end(), initial) -
             boundaries.begin());
}

/// 日文长音按前一拍的元音排序，保留后续的字符。比如「ふぁー」先于「ふぁい」。
inline char32_t ReadingUnit(std::string_view& text,
                            char32_t previous) noexcept {
  if (text.starts_with("ー")) {
    text.remove_prefix(std::string_view("ー").size());
    constexpr std::u32string_view kRows[] = {
        U"ぁあかさたなはまゃやらゎわ", U"ぃいきしちにひみりゐ",
        U"ぅうくすっつぬふむゅゆる", U"ぇえけせてねへめれゑ",
        U"ぉおこそとのほもょよろを"};
    for (int i = 0; i < 5; ++i)
      if (kRows[i].find(previous) != std::string_view::npos)
        return U"あいうえお"[i];
  }
  return Next(text);
}

/// 按需比较两个读音的有效前缀，不为每次比较分配字符串。同音曲目由 stable_sort 保持原顺序。
inline bool Less(std::string_view lhs, std::string_view rhs) noexcept {
  char32_t previous = 0;
  for (;;) {
    const auto a = ReadingUnit(lhs, previous), b = ReadingUnit(rhs, previous);
    if (a != b)
      return a < b;
    if (!a)
      return false;
    previous = a;
  }
}
}  // namespace anydiva::kana

#endif  // ANYDIVA_SRC_MENU_KANA_H_
