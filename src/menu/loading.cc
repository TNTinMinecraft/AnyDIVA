#include <array>
#include <cmath>
#include <string>
#include <string_view>

#include "menu/library.h"
#include "menu/rom_menu.h"
#include "menu/rom_menu_state.h"
#include "sprites/song_art.h"
#include "sprites/sprites.h"

namespace anydiva {
namespace {
using rom_menu_internal::MenuCanvas;
using rom_menu_internal::MenuOverlay;

// 载入使用选择曲目的原始封面。画布在返回选曲后通过正常帧龄释放图片。
const SceneImage* Jacket(MenuCanvas& canvas, const MenuLocale& locale,
                         const Song& song) {
  const auto id = sprites::PvCode(song.id);
  const auto key = "song_jk" + id;
  if (auto* cached = canvas.FindImage(key, true))
    return cached;
  const auto art = sprites::ResolveSongArt(
      song, [&](const auto& stem) { return locale.Atlas(stem); });
  const auto tile = art.layers.find("song_jk");
  return tile == art.layers.end() ? nullptr : canvas.Image(key, tile->second);
}

// 图集只含五线谱和载入字样。曲名和三行署名来自当前 ROM 的 songinfo 字段。
void DrawCredits(MenuOverlay& ui, const Song& song, std::string_view language) {
  using Labels = std::array<std::string_view, 3>;
  Labels labels = {"Music", "Lyrics", "Arrange"};
  if (language == "cn")
    labels = {"音乐", "歌词", "编曲"};
  else if (language == "tw")
    labels = {"音樂", "歌詞", "編曲"};
  else if (language == "ja")
    labels = {"作曲", "作詞", "編曲"};
  constexpr auto kInk = IM_COL32(0, 168, 191, 255);
  ui.Label(song.title, 195, 935, 20, 925, kInk, 0);
  const Labels people{song.artist, song.lyrics, song.arranger};
  float y = 990;
  for (std::size_t i = 0; i < people.size(); ++i) {
    if (people[i].empty())
      continue;
    ui.Label(labels[i], 195, y, 16, 98, kInk, 0);
    ui.Label(people[i], 299, y, 16, 820, kInk, 0);
    y += 21;
  }
}
}  // namespace

// nswgam_cmn 场景 1313 的两个根层分别有五个静态片段和 240 帧的动画。
// 使用菜单自己的 AET 实例，绝不把演出场景的动态图集交给后台线程。
bool RomMenu::DrawLoading(Renderer& renderer, int pv, int background,
                          double elapsed) {
  auto& state = *state_;
  const auto& rom = state.library_.rom_;
  const Song* song = rom.Find(pv);
  if (!song || background < 0 || background >= 5)
    return false;
  auto& canvas = state.canvas_;
  canvas.BeginFrame();
  state.ApplyLanguage();
  auto& book = state.GetBook("nswgam_cmn");
  if (book.Length("loading_bg") <= 0 || book.Length("now_loading") <= 0)
    return false;

  const auto marker = "st_sp_0" + std::to_string(background + 1);
  book.Draw("loading_bg", book.Marker("loading_bg", marker, 10.f * background));
  const float time = static_cast<float>(std::fmod(elapsed * 60., 240.));
  book.Draw("now_loading", book.Loop("now_loading", time, false));
  canvas.DrawTile(Jacket(canvas, state.locale_, *song), {122, 980, 120, 120});
  MenuOverlay ui;
  ui.font = canvas.Font(rom, state.locale_.Language());
  DrawCredits(ui, *song, state.locale_.Language());
  canvas.Submit(renderer, state.library_.opts_.cpu_aet, true);
  return true;
}
}  // namespace anydiva
