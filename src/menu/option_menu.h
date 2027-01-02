#ifndef ANYDIVA_SRC_MENU_OPTION_MENU_H_
#define ANYDIVA_SRC_MENU_OPTION_MENU_H_

#include <array>
#include <string>
#include <utility>
#include <vector>

#include <SDL3/SDL_keycode.h>

#include "app/system_settings.h"

namespace anydiva {

/// 仅在打开选项时枚举。桌面及候选窗口大小都用 SDL 的逻辑坐标。
struct OptionDevices {
  using Size = std::pair<int, int>;
  struct Display {
    std::string name;
    Size desktop;
    std::vector<Size> sizes;
  };

  void AddDisplay(std::string name, Size desktop, const WindowChoice& current,
                  Size minimum = {});
  std::vector<std::string> audio{""};
  std::vector<Display> displays;
};

/// 事务保存浮点原值。浏览一页不应把 ImGui 面板的百分比量化成十档。
struct OptionValues {
  SystemSettings system;
  int theme = -1;
  std::array<float, 3> volume{1.f, 1.f, 1.f};
  // 扩展设置允许演出音量独立。仅在调整 ROM 的 BGM 行时才将两者同步。
  float stage_volume = 1.f;
  int aa = 0;
  // 用户可从预设切到自定义并保留相同的细项，手调后再根据细项匹配。
  bool custom = false;
  bool toon = true;
  bool operator==(const OptionValues&) const = default;
};

/// 对应 OptionMenu 的三个子页。界面时间使用单调秒；绘制端自行换算 AET 帧。
class OptionMenu {
 public:
  enum class Page { kTop, kSound, kDisplay, kGraphics };
  enum class Dialog {
    kNone,
    kSave,
    kDiscard,
    kReset,
    kKeep,
    kSaved,
    kFailed,
    kHelp
  };
  enum class Action {
    kNone,
    kBack,
    kUpdate,
    kSave,
    kPreview,
    kRevert,
    kKeep,
    kExtended
  };

  /// 只接受当前已生效的值作为初始备份，切换子页不会重置其他页已确认的选择。
  void Open(OptionValues values, OptionDevices devices, double now);
  /// 弹窗独占按键。超时和拒绝都返回 kRevert，由设备层恢复上一次已确认的值。
  Action Key(SDL_Keycode key, double now);
  Action Tick(double now);
  /// 视图用实际 AET 锚点命中后移动焦点，不合成穿过中间行的多次按键。
  void Focus(int row, double now);
  /// 设备拒绝预览时立即恢复快照，避免在不可用的显示模式等待确认。
  void PreviewFailed(double now);
  /// 原设备在预览期间离线时，以实际可用的回退配置作为下一次编辑的基线。
  void RestoreFailed(OptionValues actual, double now);
  void SaveResult(bool ok, double now);

  Page Current() const { return page_; }

  Dialog Prompt() const { return dialog_; }

  int Row() const { return row_; }

  int Rows() const;
  int Remaining(double now) const;

  bool Yes() const { return yes_; }

  int Layer(int row) const;
  /// 三个画质预设之外的组合以自定义显示。
  int Preset() const;
  std::string Value(int row) const;

  double Entered() const { return entered_; }

  double Moved() const { return moved_; }

  double PromptTime() const { return prompt_time_; }

  const OptionValues& Draft() const { return draft_; }

  const OptionValues& Saved() const { return saved_; }

 private:
  void Ask(Dialog dialog, double now);
  void ResetPage();
  void SelectPage(Page page, int row, double now);
  void Adjust(int step);
  Action Answer(bool accept, double now);
  OptionValues saved_, draft_;
  OptionDevices devices_;
  Page page_ = Page::kTop;
  Dialog dialog_ = Dialog::kNone;
  int row_ = 0;
  bool yes_ = false;
  double entered_ = 0, moved_ = 0, prompt_time_ = 0;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_OPTION_MENU_H_
