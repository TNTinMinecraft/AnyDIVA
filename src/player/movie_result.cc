#include <algorithm>

#include "gameplay/hud_rom.h"
#include "player/show.h"

namespace anydiva::player {
namespace {

// Renderer::VideoQuad 把 ROM 画布等比居中，黑边不属于可点击区域。
int HoveredButton(const HudRom& buttons, const ImGuiIO& io) {
  if (io.WantCaptureMouse || !ImGui::IsMousePosValid())
    return -1;
  const auto size = io.DisplaySize;
  const float scale =
      std::min(size.x / sprites::kScreenW, size.y / sprites::kScreenH);
  if (scale <= 0)
    return -1;
  const float left = (size.x - sprites::kScreenW * scale) * .5f;
  const float top = (size.y - sprites::kScreenH * scale) * .5f;
  return buttons.ResultAt((io.MousePos.x - left) / scale,
                          (io.MousePos.y - top) / scale);
}

// ROM 图集缺失时保留同样的两项操作。文字与矩形共用命中范围，避免重复触发
// ImGui 的键盘导航和已处理的 SDL 确认键。
bool FallbackButtons(int& choice) {
  auto& io = ImGui::GetIO();
  auto* draw = ImGui::GetBackgroundDrawList();
  const ImVec2 size = io.DisplaySize;
  draw->AddRectFilled({0, 0}, size, IM_COL32_BLACK);
  const float scale = std::min(size.x / 1280.f, size.y / 720.f);
  constexpr const char* labels[]{"重开", "返回曲目选择"};
  bool selected = false;
  for (int i = 0; i < 2; ++i) {
    const float x = size.x * .5f;
    const float y = size.y * .5f + (i ? 49.f : -49.f) * scale;
    const ImVec2 lo{x - 288 * scale, y - 33 * scale};
    const ImVec2 hi{x + 288 * scale, y + 33 * scale};
    if (!io.WantCaptureMouse && ImGui::IsMouseHoveringRect(lo, hi, false)) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      selected = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
      if (selected || io.MouseDelta.x || io.MouseDelta.y)
        choice = i;
    }
    const bool focused = choice == i;
    draw->AddRectFilled(lo, hi,
                        focused ? IM_COL32(0, 180, 195, 255) : IM_COL32_WHITE,
                        8 * scale);
    const auto text = ImGui::CalcTextSize(labels[i]);
    draw->AddText({x - text.x * .5f, y - text.y * .5f},
                  focused ? IM_COL32_WHITE : IM_COL32_BLACK, labels[i]);
  }
  return selected;
}

}  // namespace

void Show::MovieResultKey(SDL_Keycode key) {
  switch (key) {
    case SDLK_UP:
    case SDLK_DOWN:
    case SDLK_LEFT:
    case SDLK_RIGHT:
      movie_choice = 1 - movie_choice;
      break;
    case SDLK_ESCAPE:
      leave = true;
      break;
    case SDLK_R:
      Retry();
      break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_SPACE:
      if (movie_choice == 0)
        Retry();
      else
        leave = true;
      break;
  }
}

void Show::DrawMovieResult(Renderer& renderer) {
  const double now = ImGui::GetTime();
  if (movie_result_since < 0.)
    movie_result_since = now;
  if (movie_actions) {
    movie_actions->begin();
    const auto& io = ImGui::GetIO();
    const int hover = HoveredButton(*movie_actions, io);
    const bool click =
        hover >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if (hover >= 0 && (click || io.MouseDelta.x || io.MouseDelta.y))
      movie_choice = hover;
    if (movie_actions->ResultActions(movie_choice, now - movie_result_since)) {
      renderer.Aet(movie_action_layer, movie_actions->Draws(), true, true);
      if (hover >= 0)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      if (click)
        MovieResultKey(SDLK_RETURN);
      return;
    }
  }
  if (FallbackButtons(movie_choice))
    MovieResultKey(SDLK_RETURN);
}

}  // namespace anydiva::player
