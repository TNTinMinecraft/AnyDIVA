#ifndef ANYDIVA_SRC_MENU_MENU_LOCALE_H_
#define ANYDIVA_SRC_MENU_MENU_LOCALE_H_

#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include "menu/menu_language.h"
#include "resources/rom.h"
#include "sprites/sprites.h"

namespace anydiva {

// 这些文本框由 AET 定位，原始图集仅提供底板和键帽。辅助文字由加载器补齐。
struct MenuLabels {
  const char *original, *alternate, *difficulty, *no_fail, *practice, *options,
      *voice, *unavailable;
  const char *wardrobe, *performer;
};

/// 不修改已挂载的曲库。仅在菜单或 HUD 的生命周期内借用基础 ROM，叠加目录由此对象持有。
class MenuLocale {
  const Rom* base_;
  std::unique_ptr<Rom> overlay_;
  std::string_view active_ = "ja";

 public:
  /// 空字符串或日文使用基础库。未发现所选语言包时保留原始日文资源。
  explicit MenuLocale(const Rom& rom, std::string_view language = {});

  /// 返回实际挂载的语言代码和目录。每套 AET/SPR 还会独立检查完整性。
  std::string_view Language() const { return active_; }

  const std::filesystem::path& Root() const {
    return overlay_ ? overlay_->root : base_->root;
  }

  /// 返回当前语言的辅助标签，静态文本可跨帧借用。
  const MenuLabels& Labels() const;

  /// 只有同一叠加目录同时包含 AET 和 SPR 时才允许优先使用它。
  bool HasPair(const std::string& stem) const;

  /// open 在调用期间构造并验证整套资源。叠加图集缺失或损坏时，用基础库重试一次。
  /// 基础库的错误继续向上传递，以便保留 ImGui 备用界面和错误提示。
  template <class Open>
  decltype(auto) OpenPair(const std::string& stem, Open&& open) const {
    if (HasPair(stem)) {
      try {
        return open(static_cast<const Rom&>(*overlay_));
      } catch (const std::runtime_error&) {
        // 禁止将一套语言的布局与另一套语言的图块索引拼在一起。
      }
    }
    return open(*base_);
  }

  /// 无 AET 的独立封面和缩略图按图块名覆盖，未被翻译的曲目仍引用基础图集。
  sprites::Atlas Atlas(const std::string& stem) const;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_MENU_LOCALE_H_
