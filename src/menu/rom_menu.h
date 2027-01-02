#ifndef ANYDIVA_SRC_MENU_ROM_MENU_H_
#define ANYDIVA_SRC_MENU_ROM_MENU_H_

#include <memory>
#include <string_view>
#include <vector>

#include <SDL3/SDL_keycode.h>

namespace anydiva {
class Library;
class Renderer;
struct AssetReload;
struct PipelineSettings;

/// 歌单登记确认时保留的演出选项，独立于选择器之后的难度和鉴赏开关。
struct PlaylistSelection {
  int level{};
  int branch{1};
  bool alternate{};
};

namespace sprites {
struct Draw;
}

namespace player {
struct MenuProbe;
}

/// 原始菜单在 ImGui 帧内生成的 AET 命令。借用到下一次 Compose/Draw 或菜单销毁之前。
struct RomMenuFrame {
  const std::vector<sprites::Draw>& draws;
  bool switch_menu{};
};

class RomMenu {
  friend struct player::MenuProbe;
  class State;
  std::unique_ptr<State> state_;

 public:
  /// 借用曲库，select 为真时直接进入选曲，否则从标题动画开始。
  explicit RomMenu(Library& library, bool select);
  /// 从指定的 Steam 语言包读取 AET/SPR。空字符串或缺少语言包时使用基础 ROM。
  RomMenu(Library& library, bool select, std::string_view language);
  ~RomMenu();
  /// 在下一帧提交前切换图集。当前帧的命令仍有效，保留页面、曲目、筛选、难度与演出模式。
  void SetLanguage(std::string_view language);
  /// 返回最近一次 Compose 使用的实际语言代码。资源包不可用时返回 ja。
  std::string_view Language() const;
  /// 将逻辑按键交给当前页面，弹窗和全局快捷键由曲库优先处理。
  void Key(SDL_Keycode key);
  /// 打开原版资源承载的扩展设置页，不创建 ImGui 弹窗。
  void OpenOptions();
  /// 退出或切换菜单前拒绝未确认的设备预览，避免临时设置泄漏到下一页。
  void CancelOptionPreview();
  /// 在 1920×1080 设计画布上处理共享鼠标操作，已消费或位于画布外时返回 true。
  bool Pointer(float x, float y, float wheel, bool left, bool right);
  /// 在已经开启的 ImGui 帧采样输入、更新页面并生成原始图层，无需创建 SDL 窗口或 bgfx 设备。
  RomMenuFrame Compose(const PipelineSettings& quality, int msaa);
  /// 合成并提交整个菜单，返回 true 时当前帧提交完成后可切换到 ImGui 曲库。
  bool Draw(Renderer& renderer);
  /// 曲目载入期间仅提交公共图集。序号选择同一会话的背景，秒数驱动循环。
  bool DrawLoading(Renderer& renderer, int pv, int background, double elapsed);
  /// 最近提交帧已处理原始退出确认，曲库不得再叠一层 ImGui 对话框。
  bool DrawsExitPrompt() const;
  /// 播放结束或加载取消时按需恢复选曲页。
  void Selection(bool start);
  /// 只捕获导航位置，不复制当前图集或设备句柄。
  void CapturePage(AssetReload& request) const;
  /// 在空白的新菜单上恢复进入设置前所在的逻辑页，重新取得设备列表和图集。
  void RestorePage(const AssetReload& request, bool selected);
  /// 只读的页面标识，用于快捷键路由与自动化回归。
  std::string_view Page() const;
  /// 自定义页的异步模型是否已就绪。其它页无需等待。
  bool CustomPreviewReady() const;
  /// 编辑画布期间键盘和鼠标独占，避免全局切页丢弃未保存笔迹。
  bool ShirtEditorActive() const;
  /// 系统退出遇到未保存的画布时先让用户选择保存、舍弃或取消。
  bool ConfirmDraftExit();
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_ROM_MENU_H_
