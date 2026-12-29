#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>

#include <imgui.h>

#include "menu/rom_menu_art.h"
#include "resources/rom.h"

namespace {
using anydiva::rom_menu_internal::LayoutAnchor;
using anydiva::rom_menu_internal::MenuFontPage;
using anydiva::rom_menu_internal::MenuOverlay;
namespace sprites = anydiva::sprites;

void Check(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 7344 抓取于 2560×1440，以下左上角、字宽和行宽由 GPU 顶点换算到 1920×1080。
void CheckTitle(MenuOverlay& ui, std::string_view title, LayoutAnchor box,
                int count, float x, float y, float dx, float dy, float width,
                float age = -1) {
  const auto& vertices = ui.draw_list->VtxBuffer;
  const int start = vertices.Size;
  ui.SongTitle(title, box, age, IM_COL32_BLACK);
  Check(vertices.Size == start + count * 4, "one SPR quad per glyph");
  auto close = [](float actual, float expected) {
    Check(std::abs(actual * .75f - expected) < .001f, "glyph position");
  };
  close(vertices[start].pos.x, x);
  close(vertices[start].pos.y, y);
  close(vertices[start + 2].pos.x, x + dx);
  close(vertices[start + 2].pos.y, y + dy);
  close(vertices[vertices.Size - 2].pos.x, x + width);
}

// 遮挡部分应在同帧进入 AET，常规行则完全走原生分辨率的 ImGui。
// 让一个字跨过上下分界，按像素中心逐行检查跳帧、重复和漏绘。
void CheckEdge(MenuOverlay& ui, sprites::Canvas& layers, float y) {
  layers.pending.clear();
  ui.SongTitle("P", {92, y, 688, 43, .73f, .8f}, -1, IM_COL32_BLACK);
  const float top = std::round(y) * 2 / 3;
  const float bottom = top + 34.4f * 2 / 3;
  for (int row = 0; row < sprites::kScreenH; ++row) {
    const bool covered =
        (row < 74 || row >= 605) && row + .5f >= top && row + .5f < bottom;
    int actual = 0;
    for (const auto& draw : layers.pending)
      actual += row >= draw.sprite.top && row < draw.sprite.bottom;
    Check(actual == int(covered), "overlap or gap at list edge");
  }
}

// 设置窗口从侧面划过文字时，字形的右侧应走 AET。跨越底栏时拐角只能覆盖一次。
void CheckPanel(MenuOverlay& ui, sprites::Canvas& layers, float y) {
  for (int edge = 132; edge < 162; ++edge) {
    layers.pending.clear();
    ui.draw_list->PushClipRect(ui.Position(0, 111),
                               ui.Position(edge * 1.5f, 907.5f), true);
    ui.SongTitle("ヒ", {201.8f, y, 688, 43, .73f, .8f}, -1, IM_COL32_BLACK);
    ui.draw_list->PopClipRect();
    const float top = std::round(y) * 2 / 3;
    for (int row = int(top); row < top + 25; ++row)
      for (int col = 132; col < 162; ++col) {
        const bool covered = (row >= 605 || col >= edge) && row + .5f >= top &&
                             row + .5f < top + 34.4f * 2 / 3 &&
                             col + .5f >= 202.f * 2 / 3 &&
                             col + .5f < 236.4f * 2 / 3;
        int actual = 0;
        for (const auto& draw : layers.pending) {
          const auto& q = draw.sprite;
          actual +=
              row >= q.top && row < q.bottom && col >= q.left && col < q.right;
        }
        Check(actual == int(covered), "overlap or gap behind start window");
      }
  }
}

// 不创建窗口或图形设备。只读 ImGui 顶点和 AET 命令，绝不把测试用纹理句柄送往 GPU。
void Verify(const anydiva::Rom& rom) {
  MenuFontPage page;
  page.face = anydiva::MenuFont::Load(rom, "cn", page.ink);
  anydiva::SceneImage target;
  sprites::Canvas layers(target);
  page.layers = &layers;
  MenuOverlay ui;
  ui.font = &page;
  ui.draw_list->PushClipRect(ui.Position(0, 111), ui.Position(1920, 907.5f),
                             true);
  CheckTitle(ui, "ヒバナ", {185, 333.5f, 688, 43, .88f, 1}, 3, 185, 334, 43, 43,
             129, 0);  // EID 643
  CheckTitle(ui, "ヒビカセ", {201.8f, 477.8f, 688, 43, .73f, .8f}, 4, 202, 478,
             34.4f, 34.4f, 137.6f);  // EID 620
  CheckTitle(ui, "Far Away", {298, 820, 688, 43, .73f, .8f}, 8, 298, 820, 17.2f,
             34.4f, 137.6f);  // EID 494
  Check(layers.pending.empty(), "normal rows entered low-resolution AET");
  CheckTitle(ui, "ファインダー(DSLR remix - re:edit)",
             {326, 945, 688, 43, .73f, .8f}, 28, 326, 945, 502.24f / 17, 34.4f,
             502.24f);  // EID 514
  Check(layers.pending.size() == 28 && layers.pending.front().sprite.top == 630,
        "title behind difficulty bar");
  layers.pending.clear();
  ui.SongTitle("Hand in Hand", {60, -22, 688, 43, .73f, .8f}, -1,
               IM_COL32_BLACK);
  Check(layers.pending.size() == 12 && layers.pending.front().sprite.top == 0 &&
            layers.pending.front().sprite.bottom == 8,
        "EID 554 clipped title");
  layers.pending.clear();
  ui.SongTitle("PIANO*GIRL", {92, 92, 688, 43, .73f, .8f}, -1, IM_COL32_BLACK);
  Check(layers.pending.size() == 10 &&
            layers.pending.front().sprite.top == 61 &&
            layers.pending.front().sprite.bottom == 74,
        "EID 577 title behind header");
  for (float edge : {111.f, 907.5f})
    for (int i = -90; i <= 30; ++i)
      CheckEdge(ui, layers, edge + i * .5f);
  CheckPanel(ui, layers, 477.8f);
  CheckPanel(ui, layers, 895.f);
  ui.draw_list->PopClipRect();
}
}  // namespace

int main(int argc, char** argv) {
  Check(argc == 2, "expected ROM root");
  const auto rom = anydiva::Rom::Open(std::filesystem::path(argv[1]));
  auto* context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {2560, 1440};
  unsigned char* pixels;
  int width, height;
  io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
  ImGui::NewFrame();
  Verify(rom);
  ImGui::Render();
  ImGui::DestroyContext(context);
  std::cout << "Menu title geometry and covered rows passed\n";
}
