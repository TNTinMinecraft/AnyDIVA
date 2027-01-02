#ifndef ANYDIVA_SRC_MENU_SHIRT_EDITOR_H_
#define ANYDIVA_SRC_MENU_SHIRT_EDITOR_H_

#include <filesystem>
#include <memory>
#include <string_view>

#include <SDL3/SDL_keycode.h>

namespace anydiva {

struct Rom;
class MenuLocale;

/// ROM 自定义页面的双面画布。所有纹理与 ImGui 输入均在主线程操作。
class ShirtEditor {
 public:
  ShirtEditor();
  ~ShirtEditor();
  ShirtEditor(const ShirtEditor&) = delete;
  ShirtEditor& operator=(const ShirtEditor&) = delete;
  /// 加载单槽草稿与原版工具图集，出错时保留先前草稿并向调用者抛出异常。
  void Open(const std::filesystem::path& rom, int slot);
  /// 借用 ROM 和菜单语言至 Clear()。语言变更只更换图块，保留笔迹和试穿造型。
  void Open(const Rom& rom, std::string_view outfit, bool toon,
            const MenuLocale* locale = nullptr);
  /// 编辑器独占按键，返回 true 时外层可退回设计列表。
  bool Key(SDL_Keycode key);
  /// 系统关闭时先停止拖画。有未保存笔迹时显示编辑器确认框并接管关闭请求。
  bool RequestExit();
  /// 仅在 Key 或 Draw 返回 true 时查询，区分返回设计列表与继续系统退出。
  bool ExitingApplication() const;
  /// 在当前 ImGui 帧绘制并处理指针，返回 true 时外层须刷新演员预览。
  bool Draw();
  /// 画布无需等待。试穿时须确认本轮草稿已生成画面，加载中或失败均返回 false。
  bool PreviewReady() const;
  /// 当前试穿的完整造型键。只借用到下一次切换造型或离开试穿，不会提交到演出阵容。
  std::string_view PreviewOutfit() const;
  /// 离开页面后丢弃未保存笔迹和缓存，下一次打开从已保存的设计开始。
  void Clear();

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_SHIRT_EDITOR_H_
