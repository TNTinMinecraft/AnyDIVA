#include "menu/shirt_editor.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>

#include <imgui.h>

#include "actors/costume.h"
#include "actors/shirt.h"
#include "menu/cast_editor.h"
#include "resources/rom.h"

namespace {
namespace fs = std::filesystem;
using namespace anydiva;

void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 只用新建的临时目录。ImGui 使用默认字体和虚拟显示尺寸，不创建窗口或图形设备。
struct Session {
  fs::path home;

  Session() {
    home = fs::temp_directory_path() /
           ("anydiva-shirt-editor-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    Require(fs::create_directory(home),
            "Cannot create isolated design directory");
    SetShirtDirectory(home);
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280, 720};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
  }

  ~Session() {
    ImGui::DestroyContext();
    SetShirtDirectory({});
    std::error_code ec;
    fs::remove_all(home, ec);
  }
};

// 原图为 1920×1080，输入按 1280×720 缩放。笔划中心穿过两面画布的同一采样点。
void CheckPainting(const Rom& rom, const Session& session) {
  ShirtEditor editor;
  editor.Open(rom, "MIK:180:33+H528+T120", false);
  auto frame = [&] {
    ImGui::NewFrame();
    bool closed = editor.Draw();
    ImGui::Render();
    Require(!closed, "Editor unexpectedly closed");
  };
  auto draw = [&] {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(900.f * 2 / 3, 500.f * 2 / 3);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMousePosEvent(1000.f * 2 / 3, 500.f * 2 / 3);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
  };
  auto key = [&](SDL_Keycode input) {
    Require(!editor.Key(input), "Key unexpectedly closed editor");
  };
  frame();
  draw();
  key(SDLK_TAB);
  frame();
  key(SDLK_C);
  key(SDLK_RIGHT);
  key(SDLK_RETURN);
  draw();
  key(SDLK_Z);
  frame();
  key(SDLK_Y);
  frame();
  key(SDLK_P);
  frame();
  key(SDLK_ESCAPE);
  frame();

  // 保存和退出对话框都以取消为默认项。Esc 与回车不得越过确认直接落盘。
  key(SDLK_S);
  frame();
  key(SDLK_RETURN);
  key(SDLK_ESCAPE);
  frame();
  key(SDLK_RETURN);
  Require(fs::is_empty(session.home), "Draft or canceled save wrote to disk");
  key(SDLK_ESCAPE);
  key(SDLK_UP);
  key(SDLK_UP);
  Require(editor.Key(SDLK_RETURN), "Save and exit failed");
  editor.Clear();
  const auto saved = LoadShirt(0);
  constexpr int kCenter = 250 * kShirtSize + 256;
  auto front = saved.sides[0][kCenter], back = saved.sides[1][kCenter];
  Require(front[3] == 255 && back[3] == 255 && front != back,
          "Paint, palette selection or redo lost a face");

  // 已有图案被清空后放弃编辑，两个面的像素和缓存版本都不应变化。
  auto revision = ShirtRevision(0);
  editor.Open(rom, "MIK:180:33", true);
  frame();
  key(SDLK_DELETE);
  key(SDLK_UP);
  key(SDLK_RETURN);
  frame();
  key(SDLK_ESCAPE);
  key(SDLK_UP);
  Require(editor.Key(SDLK_RETURN), "Discard and exit failed");
  editor.Clear();
  Require(LoadShirt(0).sides == saved.sides && ShirtRevision(0) == revision,
          "Discard overwrote the previous design");

  // 临时禁止写入，检查保存失败仍可留在画布重试，且只更新自己重置的那一面。
  editor.Open(rom, "MIK:180:33", true);
  frame();
  key(SDLK_DELETE);
  key(SDLK_UP);
  key(SDLK_RETURN);
  SetShirtDirectory({});
  key(SDLK_ESCAPE);
  key(SDLK_UP);
  key(SDLK_UP);
  key(SDLK_RETURN);
  SetShirtDirectory(session.home);
  Require(LoadShirt(0).sides == saved.sides, "Failed save overwrote drawing");
  frame();
  key(SDLK_S);
  key(SDLK_UP);
  key(SDLK_RETURN);
  const auto updated = LoadShirt(0);
  Require(updated.sides[0][kCenter] == ShirtPixel{} &&
              updated.sides[1] == saved.sides[1],
          "Retry lost the draft");
  Require(editor.Key(SDLK_ESCAPE), "Saved draft still marked dirty");
}

// 鼠标仍按住时撤销，下一帧不能把已撤销的线段画回去。使用第二槽隔离已保存的第一槽。
void CheckCloseAndUndo(const Rom& rom) {
  ShirtEditor editor;
  editor.Open(rom, "MIK:180:34", false);
  auto frame = [&] {
    ImGui::NewFrame();
    Require(!editor.Draw(), "Drawing closed the editor");
    ImGui::Render();
  };
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent(608, 334);
  frame();
  io.AddMouseButtonEvent(0, true);
  frame();
  io.AddMousePosEvent(640, 334);
  frame();
  editor.Key(SDLK_Z);
  io.AddMousePosEvent(665, 334);
  frame();
  io.AddMouseButtonEvent(0, false);
  frame();
  Require(!editor.RequestExit(), "Undo did not reach the original state");
  editor.Key(SDLK_S);
  editor.Key(SDLK_UP);
  editor.Key(SDLK_RETURN);
  Require(LoadShirt(1).sides == ShirtDesign{}.sides,
          "Ongoing drag repainted the undone stroke");

  // 试穿中系统关闭，默认取消后可继续编辑。确认放弃时须继续系统退出。
  editor.Key(SDLK_Y);
  editor.Key(SDLK_P);
  Require(editor.RequestExit(), "Close ignored the redo draft");
  Require(!editor.Key(SDLK_RETURN) && !editor.ExitingApplication(),
          "Default confirmation discarded the draft");
  editor.Key(SDLK_Z);
  Require(!editor.RequestExit(), "Undo lost the saved revision");
  editor.Key(SDLK_Y);
  Require(editor.RequestExit(), "Close ignored the unsaved design");
  editor.Key(SDLK_UP);
  Require(editor.Key(SDLK_RETURN) && editor.ExitingApplication(),
          "Discard did not resume application exit");
  Require(LoadShirt(1).sides == ShirtDesign{}.sides,
          "System close persisted a discarded design");
}

// 以 1920×1080 设计坐标检查缩放与导航。只用最终保存的布料像素核对鼠标落点，
// 不依赖显示层内部的中心或缩放字段，防止观察窗口移动时写坏另一面或产生笔迹。
void CheckNavigation(const Rom& rom) {
  ShirtEditor editor;
  editor.Open(rom, "MIK:180:35", false);
  auto& io = ImGui::GetIO();
  const auto display = io.DisplaySize;
  io.DisplaySize = {1920, 1080};
  auto frame = [&] {
    ImGui::NewFrame();
    Require(!editor.Draw(), "Navigation closed editor");
    ImGui::Render();
  };
  auto move = [&](float x, float y) {
    io.AddMousePosEvent(x, y);
    frame();
  };
  auto button = [&](int id, bool down) {
    io.AddMouseButtonEvent(id, down);
    frame();
  };
  auto click = [&](float x, float y) {
    move(x, y);
    button(ImGuiMouseButton_Left, true);
    button(ImGuiMouseButton_Left, false);
  };
  auto save = [&] {
    editor.Key(SDLK_S);
    editor.Key(SDLK_UP);
    Require(!editor.Key(SDLK_RETURN), "Saving closed the editor");
    return LoadShirt(2);
  };
  frame();
  editor.Key(SDLK_PLUS);
  editor.Key(SDLK_EQUALS);
  editor.Key(SDLK_KP_PLUS);
  editor.Key(SDLK_RIGHT);
  click(1440, 508);
  Require(!editor.RequestExit(),
          "A clipped brush or view change dirtied the design");
  click(928, 508);
  auto first = save();
  auto painted = [](const ShirtDesign& design, int x) {
    return design.sides[0][256 * kShirtSize + x][3] != 0;
  };
  Require(painted(first, 288) && !painted(first, 256),
          "Pan did not preserve the projected paint coordinate");
  // 小地图正面为 303×291，点击左侧位置后，画布中心应对应约第 155 列。
  click(155, 217);
  click(928, 508);
  auto mapped = save();
  Require(painted(mapped, 155) && painted(mapped, 288) && !painted(mapped, 256),
          "Navigator did not locate the correct fabric region");
  editor.Key(SDLK_HOME);
  move(1100, 508);
  io.AddMouseWheelEvent(0, 3);
  frame();
  click(1100, 508);
  auto anchored = save();
  Require(painted(anchored, 360) && !painted(anchored, 308),
          "Wheel zoom moved the original point away from the mouse");
  // 以鼠标中键拖动 100 逻辑像素。相同点击位置在 200% 时应左移约 30 个布料像素。
  button(ImGuiMouseButton_Middle, true);
  move(1200, 508);
  button(ImGuiMouseButton_Middle, false);
  Require(!editor.RequestExit(), "Dragging the sheet left a brush mark");
  click(1100, 508);
  auto shifted = save();
  Require(painted(shifted, 330) && painted(shifted, 360) &&
              shifted.sides[1] == ShirtDesign{}.sides[1],
          "Middle-button pan changed scale or affected the back");
  click(265, 385);
  click(928, 508);
  Require(painted(save(), 256),
          "Clicking the scale did not restore the full view");
  io.DisplaySize = display;
}

// 试穿仅更换草稿的演员。轮转一周应回到完整原造型，其他演员不应携带原角色独立装备。
void CheckPreviewModels(const Rom& rom) {
  constexpr auto kOutfit = "MIK:180:36+H528+T120";
  ShirtEditor editor;
  editor.Open(rom, kOutfit, true);
  const auto saved = ShirtRevision(3);
  editor.Key(SDLK_P);
  Require(editor.PreviewOutfit() == kOutfit,
          "Fitting did not start with the supplied look");
  std::set<std::string> actors;
  for (int i = 0; i < 6; ++i) {
    auto key = editor.PreviewOutfit();
    Require(
        ShirtSlot(key) == 3 && CostumeModule(rom, key) >= 0 &&
            (i == 0 || key.find('+') == key.npos),
        "Fitting changed the design or inherited another actor's equipment");
    actors.emplace(key.substr(0, 3));
    editor.Key(SDLK_E);
    Require(!editor.PreviewReady(),
            "Model switch reused a stale rendered frame");
  }
  Require(actors.size() == 6 && editor.PreviewOutfit() == kOutfit,
          "Fitting did not cycle through six distinct shirt actors");
  editor.Key(SDLK_Q);
  Require(editor.PreviewOutfit() != kOutfit, "Reverse fitting cycle failed");
  editor.Key(SDLK_ESCAPE);
  Require(editor.PreviewOutfit().empty() && editor.PreviewReady(),
          "Closing preview kept an actor active");
  editor.Key(SDLK_P);
  Require(editor.PreviewOutfit() == kOutfit && ShirtRevision(3) == saved,
          "Temporary actor or artwork persisted after leaving preview");
}

// Live 试穿和提交使用同一套设计键。切换槽位不能丢失原有的饰品设定。
void CheckLive(const Rom& rom) {
  auto song = rom.Find(832);
  Require(song != nullptr, "Missing Live test song");
  auto outfits = LoadWardrobe({}, rom.root);
  CastEditor editor(rom, outfits);
  auto frame = [&](bool preview) {
    ImGui::NewFrame();
    ImGui::Begin("Live");
    bool dismiss = false;
    LiveCastTools tools{};
    tools.preview = preview;
    auto selection = editor.Draw(true, dismiss, &tools);
    ImGui::End();
    ImGui::Render();
    return selection;
  };
  editor.Open(*song, "MIK:001+F0", true);
  frame(false);
  editor.Key(SDLK_H, false);
  frame(false);
  editor.Key(SDLK_T, false);
  auto result = frame(true);
  Require(result && result->selection == "MIK:180:33+F0",
          "Live A preview failed");
  editor.Key(SDLK_T, false);
  editor.Key(SDLK_F3, false);
  result = frame(false);
  Require(result && result->selection == "MIK:180:34+F0",
          "Live B commit failed");
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc != 2)
    return 2;
  Session session;
  auto rom = anydiva::Rom::Open(argv[1]);
  CheckPainting(rom, session);
  CheckCloseAndUndo(rom);
  CheckNavigation(rom);
  CheckPreviewModels(rom);
  CheckLive(rom);
  std::cout
      << "Shirt editor: two faces, history, zoom, navigation, six preview actors, discard, retry and Live passed\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
