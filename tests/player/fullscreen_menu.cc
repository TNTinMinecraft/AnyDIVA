#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <SDL.h>
#include <bgfx/bgfx.h>
#include <imgui.h>

#include "menu/library.h"
#include "menu/rom_menu_state.h"
#include "platform/window_input.h"
#include "player/checks.h"

namespace anydiva::player {
namespace {
void Require(bool ok, const std::string& reason) {
  if (!ok)
    throw std::runtime_error("Fullscreen menu: " + reason);
}

// ImGui 的 SDL2 后端将主窗口的 SDL ID 存在 PlatformHandle 中。无须取得
// 系统鼠标焦点，也不向桌面投递事件。失败时仍退出全屏并恢复光标设置。
struct Session {
  Renderer& renderer;
  ImGuiConfigFlags flags = ImGui::GetIO().ConfigFlags;
  Uint32 id = static_cast<Uint32>(reinterpret_cast<std::uintptr_t>(
      ImGui::GetMainViewport()->PlatformHandle));
  SDL_Window* window = SDL_GetWindowFromID(id);

  ~Session() {
    if (renderer.CurrentWindow().mode == 1)
      renderer.ToggleFullscreen();
    ImGui::GetIO().ConfigFlags = flags;
  }
};
}  // namespace

// 只借用上一帧实际提交的图块，不复制 ROM，不向菜单注入页面、焦点或命中结果。
struct MenuProbe {
  Library& library;

  int Focus() const { return library.game_->state_->main_item_; }
  bool Toon() const { return library.toon_; }
  int Scale() const { return library.opts_.test_scale; }

  std::vector<ImVec2> Centers(const std::string& key) const {
    auto& canvas = library.game_->state_->canvas_;
    const auto* image = canvas.FindImage(key, false);
    if (!image)
      image = canvas.FindImage(key + "_", false);
    std::vector<ImVec2> centers;
    for (const auto& draw : canvas.Commands()) {
      const auto& q = draw.sprite;
      if (image && q.image == image && draw.alpha > 0)
        centers.emplace_back((q.left + q.right) * .5f,
                             (q.top + q.bottom) * .5f);
    }
    Require(!centers.empty(), "no visible AET tile " + key);
    return centers;
  }
};

void TestFullscreenMenu(Renderer& renderer, Library& library) {
  Session session{renderer};
  Require(session.window && (SDL_GetWindowFlags(session.window) & SDL_WINDOW_SHOWN),
          "expected a visible SDL window");
  ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
  const auto initial = renderer.CurrentWindow();
  Require(initial.mode == 0, "start in windowed mode");
  const MenuProbe menu{library};
  auto page = [&](std::string_view expected) {
    Require(library.MenuPage() == expected,
            "expected " + std::string(expected) + ", got " +
                std::string(library.MenuPage()));
  };
  auto frame = [&](const SDL_Event* button = nullptr) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      if (event.type == SDL_QUIT ||
          (event.type == SDL_WINDOWEVENT &&
           event.window.event == SDL_WINDOWEVENT_CLOSE) ||
          (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE))
        throw std::runtime_error("Fullscreen menu check cancelled");
      if (event.type == SDL_WINDOWEVENT)
        platform::ProcessUiEvent(event);
    }
    if (button)
      platform::ProcessUiEvent(*button);
    Require(renderer.begin(), "window is not drawable");
    if (button) {
      const bool down = button->type == SDL_MOUSEBUTTONDOWN;
      auto pos = ImGui::GetMousePos();
      Require(ImGui::IsMouseClicked(ImGuiMouseButton_Left) == down &&
                  ImGui::IsMouseReleased(ImGuiMouseButton_Left) != down &&
                  pos.x == button->button.x && pos.y == button->button.y,
              "SDL click or release lost its window coordinates");
    }
    library.Draw(renderer);
    renderer.end();
    Require(library.error.empty(), library.error);
    Require(library.RomMode() && !library.quit, "unexpected menu exit");
  };

  page("title");
  frame();
  library.Key(SDLK_RETURN, false);
  frame();
  page("main");
  for (bool fullscreen : {true, false}) {
    renderer.ToggleFullscreen();
    // 提交实际菜单，排空切换前的帧，再读取 bgfx 已生效的物理像素数。
    for (int i = 0; i < 3; ++i)
      frame();
    const auto current = renderer.CurrentWindow();
    Require(fullscreen ? current.mode == 1 : current == initial,
            "desktop fullscreen or window restore failed");
    const auto size = platform::MeasureWindow(session.window, menu.Scale());
    const auto* stats = bgfx::getStats();
    Require(stats->width == size.pixel_width && stats->height == size.pixel_height,
            "stale backbuffer size");
    const auto area = platform::ContentViewport(stats->width, stats->height);
    std::cout << "ROM menu " << (fullscreen ? "fullscreen" : "windowed")
              << " window=" << size.width << "x" << size.height
              << " backbuffer=" << stats->width << "x" << stats->height
              << " content=" << area.width << "x" << area.height << "+"
              << area.x << "+" << area.y << std::endl;
    auto click = [&](const char* name, ImVec2 center) {
      // 由 AET 目标像素经渲染视口投影至窗口，不调用 MenuOverlay 的坐标转换。
      SDL_Event event{};
      auto& b = event.button;
      b.windowID = session.id;
      b.button = SDL_BUTTON_LEFT;
      b.clicks = 1;
      b.x = int(std::round((area.x + area.width * center.x / sprites::kScreenW) /
                           size.ScaleX()));
      b.y = int(std::round((area.y + area.height * center.y / sprites::kScreenH) /
                           size.ScaleY()));
      std::cout << "  " << name << " click=" << b.x << "," << b.y << std::endl;
      // 故意留下过时的悬停位置，模拟窗口切换后未再移动就按下。
      ImGui::GetIO().AddMousePosEvent(float(b.x), b.y + 44.f);
      for (bool down : {true, false}) {
        b.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
        b.state = down ? SDL_PRESSED : SDL_RELEASED;
        frame(&event);
      }
    };

    // 选中行下方最近的普通底板应改变焦点，不应直接打开换装。
    const auto selected = menu.Centers("nswgam_menu_base_sel").front();
    auto rows = menu.Centers("nswgam_menu_base");
    std::erase_if(rows, [&](ImVec2 p) { return p.y <= selected.y; });
    Require(!rows.empty(), "no unselected main button below focus");
    click("customize", *std::min_element(rows.begin(), rows.end(),
                                         [](ImVec2 a, ImVec2 b) {
                                           return a.y < b.y;
                                         }));
    page("main");
    Require(menu.Focus() == 1, "second main button did not receive focus");
    library.Key(SDLK_UP, false);
    frame();
    Require(menu.Focus() == 0, "failed to restore rhythm game focus");
    click("rhythm-game", menu.Centers("nswgam_menu_base_sel").front());
    page("songs");

    // 顶部 F3 和底部最右侧 Esc 的键帽比行高更窄，能检出上下留白错位。
    auto keys = menu.Centers("nswgam_songselector_shadow_pc_bs_c");
    const bool style = menu.Toon();
    click("style", *std::min_element(keys.begin(), keys.end(),
                                     [](ImVec2 a, ImVec2 b) {
                                       return a.y < b.y;
                                     }));
    page("songs");
    Require(menu.Toon() != style, "F3 keycap did not change visual style");
    keys = menu.Centers("nswgam_songselector_keybs_n_c");
    click("back", *std::max_element(keys.begin(), keys.end(),
                                    [](ImVec2 a, ImVec2 b) {
                                      return a.x < b.x;
                                    }));
    page("main");
  }
  std::cout << "ROM menu fullscreen + restored window clicks=ok\n";
}
}  // namespace anydiva::player
