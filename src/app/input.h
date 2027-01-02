#ifndef ANYDIVA_SRC_APP_INPUT_H_
#define ANYDIVA_SRC_APP_INPUT_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <SDL3/SDL.h>

#include "app/arcade_slider.h"

namespace anydiva {

/// 每个事件按当前页面分发。阵容编辑优先于其背后的 MV 或演奏页面。
enum class InputContext : uint8_t {
  kMenu,
  kMovie,
  kPlaying,
  kPaused,
  kResult,
  kCast
};

/// 物理键盘和手柄经映射后产生的标准 SDL 事件键码，按判定通道排列。自定义按键不改变此顺序。
inline constexpr SDL_Keycode kLaneKeys[] = {
    SDLK_W, SDLK_D, SDLK_S, SDLK_A, SDLK_Q,    SDLK_E,     SDLK_I, SDLK_L,
    SDLK_K, SDLK_J, SDLK_U, SDLK_O, SDLK_LEFT, SDLK_RIGHT, SDLK_R, SDLK_Y};

/// 前 16 槽沿用判定通道顺序，后 22 槽为组合键。0 表示未绑定。
/// 手柄按钮按 SDL 枚举加一保存，扳机另用不随 SDL 枚举扩充而变化的编号。
struct InputMapping {
  static constexpr int kSlotCount = 38;
  static constexpr int kLeftTrigger = 0x100, kRightTrigger = 0x101;
  std::array<SDL_Keycode, kSlotCount> keys{};
  std::array<int, kSlotCount> buttons{};

  /// 恢复双手键盘和手柄布局，所有组合键初始为空。
  static InputMapping Defaults();
  /// 将实际按住的 38 槽投影为判定层的 16 路，多个槽可同时持有同一通道。
  static uint16_t Lanes(uint64_t slots);
  /// 将旧存档中的按键顺序换算为原版的 38 槽来源位。组合槽 16–37 的顺序相同。
  static uint64_t SourceSlots(uint64_t bindings);
  /// 返回上、右、下、左、左滑、右滑各路允许的原版来源位。越界返回零。
  static uint64_t Sources(int lane);
  /// 检查重复、保留键和必填行。导入旧存档时允许保留用户已清空的行。
  std::string Conflicts(bool require_rows = true) const;
  /// 手柄暂停、返回和系统键始终走导航通道。
  static bool ReservedButton(int code);
};

/// 一轮演奏输入。slots、fresh、released 使用原版 38 槽，down、pressed、lifted
/// 使用播放器的 16 路虚拟键。短按可同时出现在按下和释放集合中。
struct RhythmInput {
  uint64_t slots{}, fresh{}, released{};
  uint16_t down{}, pressed{}, lifted{};
  bool touch_pulse{};  ///< 同一轮多指或两轴同时触发时只反馈一次。

  /// 来源变化也必须交给 HOLD 检查，即使合成的方向仍然按住。
  bool Changed() const { return fresh || released || pressed || lifted; }
};

class KeyAssignment;

/// 在主线程持有 SDL 手柄句柄，合并键盘、手柄键和摇杆输入，输出播放器使用的按键事件。
class Input {
 public:
  /// 屏幕手柄走相同的 SDL 控制器事件，使用独立于设备和 SDL 无效 ID 的来源。
  static constexpr SDL_JoystickID kTouchPadID = SDL_MAX_UINT32 - 1;

  /// 复制可选映射并枚举手柄。手柄初始化失败时，键盘仍可用，错误由 Status() 返回。
  explicit Input(const InputMapping* mapping = nullptr);

  /// 传入的映射由调用方持有，构造后可以销毁。
  explicit Input(const InputMapping& mapping) : Input(&mapping) {}

  /// 关闭本实例持有的句柄，并恢复原有手柄事件开关。
  ~Input();
  Input(const Input&) = delete;
  Input& operator=(const Input&) = delete;

  /// 按顺序消费一个 SDL 事件。同一路首次按下和最后松开才产生判定事件，保留 SDL 纳秒时间戳。
  std::vector<SDL_KeyboardEvent> Process(const SDL_Event& event,
                                         InputContext context);
  /// 在本轮 SDL 事件收集完毕后调用一次。组合键投影成一个整体，不逐方向判定。
  RhythmInput TakeRhythmInput();
  /// 丢弃尚未提交的边沿，保留当前持键。切页时需要撤销持键则调用 ReleaseAll。
  void ResetRhythmInput();
  /// 将所有仍在按住的判定键的抬起事件追加到 out。偏转中的摇杆需回中或反向才能再次触发。
  void ReleaseAll(std::vector<SDL_KeyboardEvent>& out);
  /// 在当前 ImGui 帧绘制改键窗口，关闭后取消尚未完成的绑定。
  void Draw();

  /// 进入改键模式并清除导航快捷键，避免编辑器吞掉松键后无法再次触发。
  void Open(bool chords = false);

  /// 播放器据此暂停演出，避免改键期间漏判。
  bool Opened() const { return editor_ != nullptr; }

  /// 在首次载入前检查当前焦点和改键窗口，避免同一轮事件中丢失的焦点被忽略。
  bool BlocksPlayback() const { return !focused_ || editor_; }

  /// 校验并迁移旧版映射。有冲突时保留原值，改绑造成的松键在下一次 Process() 发出。
  void SetMapping(const InputMapping& mapping);

  /// 借用当前映射，后续改键会更新其内容。
  const InputMapping& Mapping() const { return map_; }

  /// 将当前映射复制到独立快照，供保存设置使用。
  void CopyMapping(InputMapping& out) const { out = map_; }

  /// 是否已成功打开至少一只手柄。
  bool HasController() const { return !controllers_.empty(); }

  /// 只影响手柄的反馈，不改变模拟键盘事件和判定时间戳。
  void SetVibration(bool enabled) { vibration_ = enabled; }

  /// 切换双摇杆与街机滑条模式。仅第一次启用时从已挂载的 ROM 读取标定表。
  void SetArcadeController(bool enabled, const std::filesystem::path& root);

  /// 上一次 Process 是否有新触点。首次接触触发触摸音，尚未产生判定键。
  bool ArcadeTouch() const { return touch_edge_; }

  /// 列出重复或系统保留的绑定，无冲突时返回空串。
  std::string Conflicts() const;

  /// 最近一次连接、改键或报错提示，供设置窗口显示。
  std::string Status() const;

 private:
  struct Device {
    SDL_Gamepad* handle{};
    SDL_JoystickID instance{};
  };

  InputMapping map_;
  std::vector<Device> controllers_;

  struct PadState {
    // 按钮保留物理槽归属，摇杆直接占用滑动通道。扳机在回中前不能重复触发。
    uint64_t buttons{};
    uint16_t axes{}, blocked_axes{};
    std::array<bool, 2> triggers{};
    std::array<ArcadeSlider::Half, 2> slider;
    std::array<SDL_Keycode, SDL_GAMEPAD_BUTTON_COUNT> shortcuts{};
    std::array<int8_t, 2> tilt{};
    SDL_Keycode navigation{};

    /// 撤销判定键，仍在偏转的摇杆要先回中或反向。跨页的快捷键另行处理。
    void ReleaseLanes() {
      blocked_axes |= axes;
      axes = buttons = 0;
      for (auto& half : slider)
        half.Release();
    }
  };

  uint64_t keyboard_{};
  uint16_t pressed_{};
  uint64_t bindings_{};      // 键盘和手柄合并后的存档槽，不按设备重复计数。
  uint16_t sampled_down_{};  // 上一次演奏采样时的虚拟键，滑动按逻辑边沿触发。
  RhythmInput rhythm_;
  bool vibration_{};
  ArcadeSlider slider_;
  bool arcade_{}, slider_loaded_{}, touch_edge_{};
  void Pulse(SDL_JoystickID instance, uint16_t previous);
  std::unordered_map<SDL_JoystickID, PadState> held_;
  bool initialized_controller_{};
  bool previous_events_ = true;
  bool focused_ = true, mapping_changed_{};
  std::unique_ptr<KeyAssignment> editor_;
  std::string message_;

  /// 按连接实例 ID 查找已打开的手柄。返回借用句柄，未连接时返回空指针。
  SDL_Gamepad* ControllerForInstance(SDL_JoystickID instance) const;
  /// 枚举与热插拔均按 SDL 实例 ID 打开手柄。重复通知不会占用额外句柄。
  void OpenDevice(SDL_JoystickID instance);
  /// 关闭指定实例并移除其持键，随后需调用 UpdateEdges() 重算合并状态。
  void CloseInstance(SDL_JoystickID instance);
  /// 先松开再按下，只输出相对上次合并结果有变化的判定键。
  void UpdateEdges(std::vector<SDL_KeyboardEvent>& out, Uint64 timestamp);
  /// 在虚拟按键去重之前累计来源，保留已有方向上的新组合键。
  void CollectRhythmInput(uint64_t bindings, uint16_t down);
  /// 退出演奏时只撤销判定键，让切页前按下的 Start 等待对应的松键。
  void ReleaseLanes(std::vector<SDL_KeyboardEvent>& out, Uint64 timestamp);
  /// 失焦、编辑器等会吞掉手柄松键的路径需清除导航快捷键。
  void ClearShortcuts();
  /// 用按下时的页面决定手柄快捷键，配对的松键仍使用该映射。
  void PadButton(const SDL_GamepadButtonEvent& event, InputContext context,
                 std::vector<SDL_KeyboardEvent>& out);
  /// 仅在演奏页面映射物理键并去掉判定键的重复事件。
  void Key(const SDL_KeyboardEvent& event, InputContext context,
           std::vector<SDL_KeyboardEvent>& out);
  /// 菜单左摇杆导航。演奏横轴映射滑动，触屏纵轴映射同侧的上下音符。
  void Stick(const SDL_GamepadAxisEvent& axis, InputContext context,
             std::vector<SDL_KeyboardEvent>& out);
  void NavigateStick(const SDL_GamepadAxisEvent& axis, bool active,
                     std::vector<SDL_KeyboardEvent>& out);
  /// 记录控制器实体按钮或扳机产生的槽变化，时间戳单位为纳秒。
  void PadLane(SDL_JoystickID instance, int code, bool down, Uint64 timestamp,
               std::vector<SDL_KeyboardEvent>& out);
  /// 合成无修饰键的 SDL 事件，保留原始纳秒时间戳。
  static SDL_KeyboardEvent KeyEvent(SDL_Keycode key, bool down,
                                    Uint64 timestamp);
  /// 改键窗口退出时，只有校验通过的草稿才能覆盖当前映射。
  void FinishEditing();
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_APP_INPUT_H_
