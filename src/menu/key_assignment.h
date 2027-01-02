#ifndef ANYDIVA_SRC_MENU_KEY_ASSIGNMENT_H_
#define ANYDIVA_SRC_MENU_KEY_ASSIGNMENT_H_

#include <string>

#include <SDL3/SDL.h>

#include "app/input.h"

namespace anydiva {

/// 一次演奏键分配事务。事件和鼠标共用同一草稿，放弃时不写入演奏映射。
class KeyAssignment {
 public:
  explicit KeyAssignment(const InputMapping& active) : draft_(active) {}

  /// 输入由 Input 独占分发，菜单导航键不受演奏键映射影响。
  void Process(const SDL_Event& event);
  /// 仅在手柄捕获时接纳越过阈值的扳机，编号来自 InputMapping。
  void Trigger(int code);
  /// 失焦时中止捕获和未确认的交换，不撤销已经完成的编辑。
  void CancelPrompt();
  /// 在当前 ImGui 帧内显示编辑器，设备名只在本次调用中借用。
  void Draw(int devices, const char* name);

  /// 自定义页面的同按辅助入口直接定位到第一组组合键。
  void FocusChords();

  bool Closed() const { return closed_; }

  /// 有效提交时返回草稿指针，取消或仍在编辑时为空，生命周期不超过本窗口。
  const InputMapping* Result() const { return applied_ ? &draft_ : nullptr; }

  const std::string& Message() const { return message_; }

 private:
  enum class Prompt { kNone, kCapture, kExchange, kReset };

  InputMapping draft_;
  bool controller_{}, closed_{}, applied_{}, confirm_{true};
  int row_{}, column_{}, conflict_{};
  Prompt prompt_{Prompt::kNone};
  std::string message_;
  bool scroll_to_row_{};

  /// 显示行按 ROM 的上、左、下、右排列，存档槽保持旧顺序。
  int Slot() const;
  int Value(int slot) const;
  void Set(int slot, int value);
  void Navigate(SDL_Keycode command);
  void Capture(int value);
  void Answer(bool accept);
  void Apply();
  void DrawTable(float height);
  void DrawActions();
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_KEY_ASSIGNMENT_H_
