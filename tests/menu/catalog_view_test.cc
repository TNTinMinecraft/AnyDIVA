#include <cfloat>
#include <iostream>
#include <stdexcept>
#include <string>

#include <imgui.h>

#include "menu/catalog_table.h"
#include "menu/library.h"

namespace anydiva::player {
// 实际曲库负责所有点击、排序、搜索和启动请求。合成 ROM 不需要窗口或 GPU。
struct MenuProbe {
  Library& library;

  void Frame() const {
    ImGui::NewFrame();
    library.DrawImGui(nullptr);
    ImGui::Render();
  }

  int Selected() const { return library.song_ ? library.song_->id : 0; }

  int First() const { return library.view_.front()->id; }

  int Setting() const { return library.selected_setting_; }

  void Grid(bool enabled) const { library.cover_grid_ = enabled; }

  bool Loaded(int id) const { return library.covers_.Get(id).has_value(); }
};
}  // namespace anydiva::player

namespace {
void Require(bool pass, const char* message) {
  if (!pass)
    throw std::runtime_error(message);
}

void TestCatalog() {
  anydiva::Rom rom;
  rom.root = "DIVA";
  for (int i = 1; i <= 100; ++i) {
    auto& song = rom.songs.emplace_back();
    song.id = i;
    song.title = "Song " + std::to_string(i);
    song.artist = "Artist";
    // 只检查请求快照。用现有的非空文件通过启动前的路径检查。
    song.audio_path = __FILE__;
    song.parts[0][0] = "TEST";
  }
  auto& first = rom.songs.front();
  first.cast[0] = "MIK";
  first.reading = "ヨミ";
  first.english = "English Title";
  first.search_aliases = "Alias";
  for (auto query : {"pv001", "ENGLISH", "ヨ", "mik", "alias", "Artist"})
    Require(anydiva::catalog::Matches(first, query), "missing search field");
  Require(!anydiva::catalog::Matches(first, "Song", "RIN"), "cast filter");

  bool picked = false;
  anydiva::Options options;
  options.menu = "imgui";
  options.check = true;
  options.touch_scale = 2.625f;
  options.pick_directory = [&] { picked = true; };
  anydiva::Scores scores({});
  anydiva::Library library(rom, options, scores);
  anydiva::player::MenuProbe probe{library};

  auto& io = ImGui::GetIO();
  ImGui::GetStyle().ScaleAllSizes(options.touch_scale);
  io.DisplaySize = {2319, 1080};
  io.IniFilename = nullptr;
  io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
  ImFontConfig font;
  font.SizePixels = 44;
  io.Fonts->AddFontDefault(&font);
  Require(io.Fonts->Build(), "default font");

  auto touch = [&](float x, float y) {
    io.AddMousePosEvent(x, y);
    probe.Frame();
    io.AddMouseButtonEvent(0, true);
    probe.Frame();
    Require(!library.Take(), "launched before release");
  };
  auto release = [&] {
    io.AddMouseButtonEvent(0, false);
    probe.Frame();
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    probe.Frame();
  };
  auto tap = [&](float x, float y) {
    touch(x, y);
    release();
  };

  probe.Frame();
  probe.Frame();
  Require(probe.Loaded(1) && probe.Loaded(2) && !probe.Loaded(20),
          "load only visible thumbnails");
  auto details = []() -> ImGuiWindow* {
    for (auto* window : ImGui::GetCurrentContext()->Windows)
      if (window->Active &&
          std::string_view(window->Name).find("/##detail_") !=
              std::string_view::npos)
        return window;
    return nullptr;
  };
  Require(details() && details()->Pos.x > io.DisplaySize.x / 2,
          "touch list missing right sidebar");
  probe.Grid(true);
  probe.Frame();
  Require(details(), "touch grid missing right sidebar");
  probe.Grid(false);
  probe.Frame();

  tap(241, 450);
  Require(probe.Selected() == 2 && !library.Take(), "tap to select");
  tap(241, 450);
  auto request = library.Take();
  Require(request && request->song.id == 2 &&
              request->mode == anydiva::Mode::kMovie,
          "double tap to play MV");
  library.ResumeMenu();

  tap(42, 90);
  tap(92, 151);
  Require(picked, "file menu directory picker");

  library.Key(SDLK_o, false);
  probe.Frame();
  probe.Frame();
  const auto* modal = ImGui::GetTopMostPopupModal();
  Require(modal && modal->Size.x > 1400, "scaled settings dialog");
  for (int i = 0; i < anydiva::menu_settings::kRenderPercent; ++i)
    library.Key(SDLK_DOWN, false);
  Require(probe.Setting() == anydiva::menu_settings::kRenderPercent,
          "render resolution follows supersampling");
  for (int i = 0; i < 2; ++i)
    library.Key(SDLK_DOWN, false);
  Require(probe.Setting() == anydiva::menu_settings::kLanguage,
          "touch settings must skip desktop fullscreen");
  library.Key(SDLK_DOWN, false);
  Require(probe.Setting() == anydiva::menu_settings::kDlc, "DLC setting");
  library.Key(SDLK_ESCAPE, false);
  probe.Frame();
  probe.Frame();
  Require(!ImGui::GetTopMostPopupModal(), "close settings");

  tap(310, 340);
  Require(probe.Selected() == 1, "first song");

  // 双击的第二次按下后开始拖动，不能选中或启动歌曲。
  touch(310, 340);
  for (int i = 1; i <= 6; ++i) {
    io.AddMousePosEvent(310, 340 - 40 * i);
    probe.Frame();
    Require(!library.Take(), "opened song while scrolling");
  }
  release();
  for (int i = 0; i < 90; ++i)
    probe.Frame();
  Require(probe.Selected() == 1 && !library.Take(), "swipe activated a row");
  tap(310, 340);
  Require(probe.Selected() > 4, "swipe did not scroll");

  tap(80, 240);
  Require(probe.First() == 100, "descending header sort");
  tap(80, 240);
  Require(probe.First() == 1, "ascending header sort");

  tap(150, 167);
  io.DisplaySize = {2319, 357};
  io.AddInputCharactersUTF8("PV077");
  probe.Frame();
  probe.Frame();
  Require(probe.Selected() == 77 && probe.Loaded(77),
          "landscape keyboard search");
  Require(!details(), "keyboard obscured search results");

  // 为同一表格提供独立的测试纹理 ID，检查实际提交的图片。
  io.DisplaySize = {2319, 1080};
  probe.Frame();
  probe.Frame();
  Require(details(), "sidebar missing after keyboard dismissal");
  ImGui::NewFrame();
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::Begin("cover");
  anydiva::catalog::SongTable table(2000, 500, options.touch_scale, false);
  Require(table.Begin(), "begin thumbnail table");
  ImGui::TableHeadersRow();
  table.Row(first, true, false, 1001);
  ImGui::EndTable();
  ImGui::End();
  ImGui::Render();
  int images = 0;
  for (auto* list : ImGui::GetDrawData()->CmdLists)
    for (const auto& cmd : list->CmdBuffer)
      if (cmd.GetTexID() == 1001)
        images += cmd.ElemCount / 6;
  Require(images == 1, "missing cover draw");
}
}  // namespace

int main() {
  ImGui::CreateContext();
  try {
    TestCatalog();
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    ImGui::DestroyContext();
    return 1;
  }
  ImGui::DestroyContext();
}
