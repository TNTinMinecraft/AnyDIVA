#ifndef ANYDIVA_SRC_APP_TOUCH_PAD_H_
#define ANYDIVA_SRC_APP_TOUCH_PAD_H_

#include <array>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>

namespace anydiva {

/// 演奏用触摸手柄。手指坐标和绘制都以 SDL 窗口为基准，允许利用 16:9 视口两侧的留白。
class TouchPad {
 public:
  /// 就地转换为 SDL 控制器事件，保留触点时间戳，不经过下一轮系统事件队列。
  std::vector<SDL_Event> Process(const SDL_TouchFingerEvent& event,
                                 ImVec2 size);
  void Draw(ImVec2 size, int icon_style) const;

  bool Active() const { return !fingers_.empty(); }

  /// 调用方同时清除 Input 中该手柄的来源。恢复后必须重新落指。
  void Clear() { fingers_.clear(); }

 private:
  using Axes = std::array<Sint16, 2>;

  struct Finger {
    SDL_TouchID device;
    SDL_FingerID id;
    int control;
    Axes axes{};
  };

  std::vector<Finger> fingers_;

  bool Held(int control) const;
  Axes Position(int control) const;
};

}  // namespace anydiva
#endif
