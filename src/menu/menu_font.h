#ifndef ANYDIVA_SRC_MENU_MENU_FONT_H_
#define ANYDIVA_SRC_MENU_MENU_FONT_H_

#include <map>
#include <string_view>

namespace anydiva {
struct Rom;
struct SceneImage;

/// 选曲文字使用 36 像素粗体，独立于带暗边和额外字距的演出字幕。
class MenuFont {
 public:
  static constexpr int kHeight = 36;

  struct Glyph {
    int width;
    float u0, v0, u1, v1;
  };

  /// 只打包曲库和当前语言的菜单用字。返回值保留字形几何，调用方上传后可释放图像。
  /// 主要字库不存在或损坏时抛出异常，辅助字库缺失不影响已匹配的字形。
  static MenuFont Load(const Rom& rom, std::string_view language,
                       SceneImage& image);

  /// 返回当前图集中的字形。未收录或非法码点返回空指针。
  const Glyph* Find(char32_t code) const;

  /// 以原始像素为单位测量单行。缺字时整行回退，避免不同字体的字距和基线混用。
  int Measure(std::string_view text) const;

 private:
  std::map<char32_t, Glyph> glyphs_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_MENU_FONT_H_
