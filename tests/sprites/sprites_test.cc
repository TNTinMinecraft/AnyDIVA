#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <set>
#include <stdexcept>
#include <thread>

#include "menu/menu_locale.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "sprites/sprite_cache.h"
#include "sprites/sprites_canvas.h"
#include "sprites/titles.h"

using namespace anydiva;
namespace fs = std::filesystem;

namespace {
void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 单像素黑色图块在加色绘制时可以消失，但作为遮罩必须保留原始 alpha。
void CheckPixels() {
  using namespace sprites;
  SceneImage art{3, 1, {0, 0, 0, 194, 96, 96, 96, 128, 255, 255, 255, 171}};
  auto add = art, alpha = art, marked = art;
  Premultiply(add, PixelsFor(5));
  Premultiply(alpha, PixelsFor(5, TrackMatte::kAlpha));
  Premultiply(marked, PixelsFor(5, TrackMatte::kLuma));
  Require(add.rgba[3] == 0 && alpha.rgba[3] == 194 && marked.rgba[3] == 194,
          "AET black alpha mask");
  Require(alpha.rgba[7] == 128 && alpha.rgba[11] == 171 &&
              marked.rgba == alpha.rgba,
          "AET matte type 3 must preserve the same alpha as type 1");
  Require(PixelsFor(6, TrackMatte::kAlpha) == Pixels::kColor &&
              PixelsFor(6) == Pixels::kMultiply,
          "AET multiply mask variant");
  SceneImage dst;
  Canvas canvas{dst};
  Quad q({}, 3, 1), unbound({}, 3, 1);
  q.Bind(alpha);
  canvas.Draw(q, 3, 1, &unbound);
  canvas.Draw(unbound, 3, 1);
  Require(canvas.pending.empty() && !canvas.Finish(),
          "Unbound AET mask or sprite accepted");
  // 原版在打包 SPR 顶点时只量化一次，保留纹理本身的 alpha。
  canvas.Draw(q, 3, .5f);
  canvas.Draw(q, 5, .1f);
  canvas.Draw(q, 5, 1.1f);
  Require(canvas.pending.size() == 3 && canvas.pending[0].alpha == 127 &&
              canvas.pending[1].alpha == 25 && canvas.pending[2].alpha == 255,
          "SPR opacity must truncate after combining parents");
}

// 加色可以点亮屏幕，但不会像普通图层那样遮挡原场景。预乘图块、透明度与遮罩各乘一次。
void CheckSceneAdd() {
  using namespace sprites;
  SceneImage glow{1, 1, {128, 16, 60, 128}}, base{1, 1, {32, 64, 96, 128}};
  Quad amount({}, 1, 1), plate({}, 1, 1);
  amount.Bind(glow);
  plate.Bind(base);
  SceneImage dst;
  Canvas color{dst, nullptr, Canvas::Output::kScene};
  color.Draw(amount, 5, .5f);
  Require(color.Finish() && dst.rgba[0] == 64 && dst.rgba[1] == 8 &&
              dst.rgba[2] == 30 && !dst.rgba[3],
          "Additive light must leave scene coverage unchanged");
  Canvas mixed{dst, nullptr, Canvas::Output::kScene};
  mixed.Draw(plate, 3, 1);
  mixed.Draw(amount, 5, 1, &plate);
  Require(mixed.Finish() && dst.rgba[0] == 96 && dst.rgba[1] == 72 &&
              dst.rgba[2] == 126 && dst.rgba[3] == 128,
          "Masked light changed the coverage of a normal layer");
  SceneImage child, stencil;
  Canvas group{dst, nullptr, Canvas::Output::kScene};
  Canvas content{child, nullptr, Canvas::Output::kScene}, mask{stencil};
  content.Draw(amount, 5, 1);
  mask.Draw(plate, 3, 1);
  group.Composite(content, mask);
  Require(group.Finish() && dst.rgba[0] == 64 && !dst.rgba[3],
          "Nested mask discarded zero-coverage light");
}

// 把父合成帧换算为局部序列帧，覆盖头尾钳位、倒放和无精灵的锚点。
void CheckSequence() {
  using namespace sprites;
  Video video{1, 1, .5f, {"first", "middle", "last"}};
  Layer layer;
  layer.start = 10;
  layer.end = 20;
  layer.offset = 4;
  layer.scale = -1;
  Require(!layer.Source(10), "Source-less layout anchor");
  layer.video = &video;
  Require(layer.Contains(10) && !layer.Contains(20),
          "AET interval is not half-open");
  Require(layer.Source(10) == &video.names[2] &&
              layer.Source(11) == &video.names[1] &&
              layer.Source(19) == &video.names[0],
          "AET reverse frame sequence");
  // 素材帧接近整数时原版先补 0.0001。只允许在素材帧域内补偿。
  layer.start = layer.offset = 0;
  layer.scale = 1;
  Require(layer.Source(1.9997f) == &video.names[0] &&
              layer.Source(1.99985f) == &video.names[1] &&
              layer.Source(3.99985f) == &video.names[2] &&
              layer.Time(1.99985f) == 1.99985f,
          "AET frame bias applied before the source rate");
  // 0.9999f 的精确值小于 0.9999，若把补偿也用单精度相加会错误进位。
  Require(layer.Source(1.9998f) == &video.names[0],
          "AET source frame rounded the bias to float");
}

// __f 只由入口层决定。锚点与位置分别在设计空间内取整，父层和遮罩不能重新选择精度。
void CheckProjection() {
  using namespace sprites;
  Layer root, parent, child;
  root.name = "scene";
  parent.name = "move__f";
  parent.curves[2].keys = {{0, -.5f, 0}};
  child.parent = &parent;
  child.name = "mask__f";
  child.curves[0].keys = {{0, 1.5f, 0}};
  child.curves[2].keys = {{0, 5.25f, 0}};
  child.curves[5].keys = {{0, 2.f, 0}};
  Require(child.Project(0, root.EntryGrid()).x == 0,
          "AET parent/anchor grid or negative half rounding");
  root.name = "scene__f";
  child.name = "mask";
  Require(child.Project(0, root.EntryGrid()).x == 1.75f,
          "AET subpixel mode lost below root");
  // 布局锚点取局部时间 4，不应把它用来采样变换矩阵的外层时间 0。
  child.offset = 4;
  child.curves[0].keys.push_back({4, 3.5f, 0});
  auto m = child.Project(0, root.EntryGrid());
  Require(m.x == 1.75f && child.LayoutAnchor(0, m).first == 8.75f,
          "AET layout local anchor time");
  Require(child.ProjectEffect(0, root.EntryGrid()) == m,
          "2D EDIT_EFFECT changed ordinary projection");
}

// 绕 Y 翻面后 Z 旋转不与其交换。检查两个基向量和带深度的子层，避免只比水平跨度。
void CheckEffectProjection() {
  using namespace sprites;
  Layer parent, child;
  parent.three_d = child.three_d = true;
  parent.curves[4].keys = {{0, 30, 0}};
  parent.curves[14].keys = {{0, 180, 0}};
  child.parent = &parent;
  auto m = child.ProjectEffect(0, PixelGrid::kSubpixel);
  Require(std::abs(m.b - .5f) < .00001f && std::abs(m.c - .5f) < .00001f &&
              m.a < 0 && m.d > 0,
          "3D EDIT_EFFECT applied the rotations in matrix order");
  parent.curves[4].keys.clear();
  parent.curves[14].keys = {{0, 90, 0}};
  child.curves[8].keys = {{0, 1.5f, 0}};
  child.curves[9].keys = {{0, 4.5f, 0}};
  child.curves[15].keys = {{0, 2, 0}};
  Require(
      std::abs(child.ProjectEffect(0, PixelGrid::kRounded).x - 9) < .00001f &&
          std::abs(child.ProjectEffect(0, PixelGrid::kSubpixel).x - 7.5f) <
              .00001f,
      "3D EDIT_EFFECT depth lost between child and parent");
}

// 同一源图的不同预乘变体必须分离。即使工作线程尚未开始，当前帧也必须取得完整内容。
void CheckStreamingCache() {
  using namespace sprites;
  auto file = std::make_shared<File>();
  file->data.resize(64 * 64 * 4);
  for (std::size_t i = 0; i < file->data.size(); i += 4) {
    file->data[i] = std::uint8_t(i / 256);
    file->data[i + 3] = 128;
  }
  const Tile tile{0, 0, 64, 64, 64, 64, 2, file, 0, file->data.size()};
  auto broken = tile;
  broken.size = 8;
  std::stop_source stopped;
  stopped.request_stop();
  Require(tile.Decode(true, stopped.get_token()).rgba.empty(),
          "Cancelled SPR was decoded");

  auto stopped_image = tile.Decode();
  Require(!Premultiply(stopped_image, Pixels::kColor, stopped.get_token()),
          "SPR premultiply ignored stop");
  SpriteDecoder::Job cancelled(tile, Pixels::kColor);
  cancelled.Cancel();
  Require(cancelled.Consume(stopped_image, true) && stopped_image.rgba.empty(),
          "Abandoned SPR was retained");
  SpriteCache cache;
  cache.begin();
  cache.Predict(tile, Pixels::kColor, 1., false);
  cache.Predict(tile, Pixels::kColor, 1.01, false);
  cache.Predict(tile, Pixels::kAdd, 1.02, true);
  cache.Predict(broken, Pixels::kColor, 1.03, false);
  const auto* mask = cache.GetPixels(tile, Pixels::kColor);
  const auto* add = cache.GetPixels(tile, Pixels::kAdd);
  Require(mask && add && mask->revision != add->revision,
          "AET cache variant alias");
  Require(mask->rgba[3] == 128 && add->rgba[3] == 32 &&
              add->rgba.size() == file->data.size(),
          "AET cached pixel or alpha changed");
  Require(!cache.GetPixels(broken, Pixels::kColor),
          "Corrupt streamed tile was published");
  std::vector<UpcomingSprite> ready;
  cache.Ready(.5, ready);
  Require(ready.size() == 2 && !ready[0].front && ready[0].image == mask &&
              ready[1].front && ready[1].image == add,
          "AET prefetch order or consecutive-frame deduplication");
  cache.Ready(1., ready);
  Require(ready.size() == 1 && ready[0].image == add, "Expired AET prefetch");
  cache.ResetForecast();
  cache.Ready(.1, ready);
  Require(ready.empty() && cache.GetPixels(tile, Pixels::kColor) == mask,
          "AET seek invalidated resident image");
  // 退出或连续跳转时，队列可能仍有未领取的任务。不得访问已释放的图块、文件或播放器。
  for (int i = 0; i < 12; ++i) {
    SpriteCache transient;
    transient.Predict(tile, Pixels::kColor, 2., true);
    transient.Predict(tile, Pixels::kAdd, 2., false);
    if (i % 2)
      transient.ResetForecast();
  }
}

// 最小化 SPR、曲线和画布测试使用自建内存图块，不需要 ROM 或图形设备。
void Standalone() {
  using namespace sprites;
  CheckPixels();
  CheckStreamingCache();
  CheckSceneAdd();
  CheckSequence();
  CheckProjection();
  CheckEffectProjection();
  Curve c;
  c.keys = {{0, 0, 1}, {10, 10, 0}};
  Require(c.At(-1) == 0 && c.At(5) == 6.25f && c.At(20) == 10,
          "AET Hermite interpolation");
  // 原版的单精度求值顺序使这一位置恰好在像素中点。化简后的多项式
  // 会得到 1586.4999，取整后产生一像素偏差。
  c.keys = {{0, 2500, 60}, {10, -2400, -90}};
  Require(c.At(3) == 1586.5f, "AET basis changed the half-pixel tie");
  Layer parent, child;
  parent.curves[2].keys = {{0, 10, 0}};
  child.parent = &parent;
  child.curves[0].keys = {{0, 4, 0}};
  child.curves[5].keys = {{0, 2, 0}};
  auto p = child.Project(0);
  Require(p.a == 2 && p.x == 2, "Parent transform or anchor");
  SceneImage dst, art{1, 1, {255, 0, 0, 255}}, stencil{1, 1, {0, 0, 0, 128}};
  Canvas canvas{dst};
  Quad face({}, 2, 2), mask({}, 1, 1);
  face.Bind(art);
  mask.Bind(stencil);
  canvas.Draw(face, 3, 1, &mask);
  Require(canvas.Finish() && dst.rgba[0] == 255 && dst.rgba[3] == 128 &&
              dst.rgba[7] == 0 && dst.rgba[kScreenW * 4 + 3] == 0,
          "AET matte or straight alpha");

  // 构造一份未封装的 SPR 目录和一张 4×4 红色 DXT1 纹理。
  Bytes bytes(160);
  auto word = [&](std::size_t i, std::uint32_t x) {
    for (int k = 0; k < 4; ++k)
      bytes.at(i + k) = Byte(x >> (8 * k));
  };
  word(4, 96);
  word(8, 1);
  word(12, 1);
  word(16, 32);
  word(24, 72);
  word(72, 76);
  std::string name = "SONG_JK001";
  std::copy(name.begin(), name.end(), bytes.begin() + 76);
  word(64, 0x40800000);
  word(68, 0x40800000);
  word(96, 0x03505854);
  word(100, 1);
  word(108, 16);
  word(112, 0x04505854);
  word(116, 1);
  word(124, 16);
  word(128, 0x02505854);
  word(132, 4);
  word(136, 4);
  word(140, 6);
  word(148, 8);
  word(152, 0xf800);
  auto id = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  auto root = fs::temp_directory_path() / ("AnyDIVA-sprites-" + id);
  Require(fs::create_directory(root), "Temporary directory");
  fs::create_directory(root / "2d");
  auto path = root / "2d/spr_sel_pv001.bin";
  auto write = [&]() {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Require(bool(out), "Writing SPR");
  };
  write();
  auto cover = LoadCover(root, 1);
  word(24, 0xffffffff);
  write();
  auto invalid = LoadCover(root, 1);
  fs::remove(path);
  // 材质保留纹理原始 UV 方向，用不同颜色的两行区分它和左上原点菜单。
  path = root / "2d/spr_cus_tshirt001.bin";
  word(24, 72);
  std::fill(bytes.begin() + 76, bytes.begin() + 96, 0);
  name = "BODY";
  std::copy(name.begin(), name.end(), bytes.begin() + 76);
  word(64, 0x3f800000);
  word(68, 0x40000000);
  word(132, 1);
  word(136, 2);
  word(140, 2);
  word(152, 0xff0000ff);
  word(156, 0xffff0000);
  write();
  auto shirt = ShirtImage(root, 1);
  fs::remove(path);
  fs::remove(root / "2d");
  fs::remove(root);
  Require(cover.width == 4 && cover.height == 4 && cover.rgba.size() == 64 &&
              cover.rgba[0] == 255 && cover.rgba[1] == 0 &&
              cover.rgba[3] == 255,
          "Native SPR cover");
  Require(invalid.rgba.empty(), "Truncated SPR directory accepted");
  Require(shirt.width == 1 && shirt.height == 2 && shirt.rgba[0] == 255 &&
              shirt.rgba[6] == 255,
          "Shirt material UV orientation");
}

// 对照 menu/aet/samples.csv 的原版半帧样本。原始 ROM 有同名锚点，必须限定所在入口合成。
void CheckMenu(const Rom& rom) {
  using namespace sprites;
  auto position = [&](const std::string& set, const char* key, const char* slot,
                      float f) {
    Bank bank(Read(rom.Local("2d/aet_nswgam_" + set + ".bin"), 64u << 20));
    const auto& root = *bank.roots.at(key);
    Require(root.children != nullptr, "AET menu root composition missing");
    for (const auto& child : *root.children) {
      if (child.name != slot)
        continue;
      auto grid = root.EntryGrid();
      auto local = root.Time(root.start + f);
      auto matrix =
          root.Project(root.start + f, grid) * child.Project(local, grid);
      auto [x, y] = child.LayoutAnchor(local, matrix);
      return std::array{x, y, child.Time(local)};
    }
    throw std::runtime_error("AET menu slot missing");
  };
  Require(position("menu", "menu_list_up", "p_menu_list01_a", .5f) ==
              std::array{508.f, 375.f, 13.5f},
          "AET menu 0.5 frame position");
  Require(position("menu", "menu_list_up", "p_menu_list01_a", 2.5f) ==
              std::array{468.f, 245.f, 15.5f},
          "AET menu 2.5 frame position");
  Require(
      position("songselector", "nswgam_songselector_list_up",
               "p_selector_dummy_06_c", 2.5f) == std::array{477.f, 454.f, 2.5f},
      "AET selector 2.5 frame position");
}

// 暂停、回跳和离开场景后再次访问相同相对秒，应得到一致的直通 RGBA。
void Replay(const Rom& rom, const fs::path& home, int id, int expected) {
  auto song = rom.Find(id);
  Require(song && song->Choose(), "Missing chart");
  auto tl = ChartTimeline::Load(song->Choose()->path);
  Titles titles(home, rom, *song, tl);
  Require(titles.Active() == (expected != 0), "Unexpected AET presence");
  Require(titles.Sample(-30) == 0 && titles.Sample(1) == expected,
          "Incorrect title passes");
  if (!expected)
    return;
  auto first = titles.front.rgba;
  Require(first.size() == 1280 * 720 * 4 && titles.front.width == 1280 &&
              titles.front.height == 720,
          "Invalid foreground");
  if (expected & 1)
    Require(titles.back.rgba.size() == first.size(), "Invalid background");
  Require(titles.Sample(1) == expected && titles.front.rgba == first,
          "Unstable paused frame");
  titles.Sample(10);
  Require(titles.front.rgba != first, "Animation has not advanced");
  Require(titles.Sample(1) == expected && titles.front.rgba == first,
          "Incorrect backward seek");
  Require(!titles.Sample(3600) && titles.front.rgba.empty() &&
              titles.back.rgba.empty(),
          "Stale frame");
  std::cout << "PV" << id << " passes " << expected << '\n';
}

// 只在本次 sample 内借用图块，把交给 GPU 的批次在 CPU 画布重放，再与纯 CPU 路径逐字节比较。
void CompareBatch(Titles& titles, double time) {
  auto flags = titles.Sample(time, true);
  Require((flags & 2) && !titles.front_draws.empty(),
          "Missing AET foreground batch");
  SceneImage image;
  {
    auto held = titles.front_draws;
    Require(titles.Sample(time, true) == flags && titles.front_draws == held,
            "Changed batch during pause");
    sprites::Canvas canvas{image};
    canvas.pending = held;
    Require(canvas.Finish(), "Empty rasterized AET batch");
  }
  Require(titles.Sample(time, false) == flags && titles.front_draws.empty() &&
              titles.front.rgba == image.rgba,
          "AET batch and CPU disagree");
}

// 选择实际难度对应的 field 数据，和运行时的分支及图集解析路径相同。
Titles OpenTitle(const Rom& rom, int id, std::string_view language = {}) {
  const auto* song = rom.Find(id);
  Require(song && song->Choose(), "Missing AET fixture chart");
  const auto& chart = *song->Choose();
  return Titles({}, rom, song->ForChart(chart), ChartTimeline::Load(chart.path),
                language);
}

// 比较两次独立读库产生的命令。地址及 revision 由各自缓存分配，图层几何和图块内容必须一致。
void CompareCommands(const std::vector<sprites::Draw>& expected,
                     const std::vector<sprites::Draw>& actual) {
  Require(expected.size() == actual.size(), "Streamed AET draw count");
  auto compare = [](sprites::Quad a, sprites::Quad b) {
    Require(bool(a.image) == bool(b.image), "Streamed AET binding");
    if (a.image) {
      Require(a.image->width == b.image->width &&
                  a.image->height == b.image->height &&
                  a.image->rgba == b.image->rgba,
              "Streamed AET pixels");
    }
    a.image = b.image = nullptr;
    Require(a == b, "Streamed AET geometry");
  };
  for (std::size_t i = 0; i < actual.size(); ++i) {
    auto& a = expected[i];
    auto& b = actual[i];
    Require(a.alpha == b.alpha && a.mode == b.mode, "Streamed AET blend");
    compare(a.sprite, b.sprite);
    compare(a.mask, b.mask);
  }
}

// 原版 17077 帧 EID 1710 的五个题字紧跟场景噪声。图块大小来自 SPR 的 UV 覆盖范围，
// 左上角取自 2560×1440 抓帧，折算到 1280×720 后允许不足一个像素的包围盒误差。
void CheckTitleImage(const Rom& rom) {
  auto* song = rom.Find(32);
  Require(song && song->Choose(), "Missing title_image chart");
  auto& chart = *song->Choose();
  auto timeline = ChartTimeline::Load(chart.path);
  auto selected = song->ForChart(chart);
  Require(selected.display.at("title_image.aet_name") == "title_eff" &&
              selected.display.at("title_image.time") == "0",
          "Missing PV-level title_image keys");
  Titles complete({}, rom, selected, timeline);
  auto field = selected;
  field.display.erase("title_image.aet_name");
  Titles baseline({}, rom, field, timeline);

  constexpr double t = 2.403383;

  struct Glyph {
    int width, height;
    double left, top;
  };

  constexpr Glyph glyphs[] = {{130, 122, 1753.502, 906.825},
                              {162, 164, 1560.210, 906.879},
                              {122, 130, 1450.825, 839.502},
                              {160, 156, 1271.541, 896.202},
                              {214, 206, 1023.562, 774.886}};
  for (double seconds : {t, 13.891417, t}) {
    complete.SampleScene(seconds, true);
    baseline.SampleScene(seconds, true);
    CompareCommands(baseline.back_draws, complete.back_draws);
    const auto prefix = baseline.front_draws.size();
    Require(prefix > 0 && complete.front_draws.size() ==
                              prefix + (seconds == t ? std::size(glyphs) : 0),
            "Title lost, duplicated, or visible after end");
    CompareCommands(
        baseline.front_draws,
        {complete.front_draws.begin(), complete.front_draws.begin() + prefix});
    if (seconds != t)
      continue;
    for (std::size_t i = 0; i < std::size(glyphs); ++i) {
      const auto& q = complete.front_draws[prefix + i].sprite;
      const auto& g = glyphs[i];
      Require(q.image && q.image->width == g.width &&
                  q.image->height == g.height &&
                  std::abs(q.left - g.left / 2) < 1 &&
                  std::abs(q.top - g.top / 2) < 1,
              "Title image order or position differs from captured sprites");
    }
  }

  // 将相同合成平移到非整数秒，撤掉场次和 DSC 特效，复查绝对定位与独立资源审计。
  selected.field_data.clear();
  selected.display["title_image.time"] = "30.6";
  Titles shifted({}, rom, selected, {});
  const auto stats = shifted.Verify();
  Require(stats.layers == 1 && stats.sprites == 8 && !stats.missing_layers &&
              !stats.failed_tiles && !stats.missing_sources,
          "Incomplete title_image audit");
  Require(!shifted.SampleScene(30.59, true) &&
              shifted.SampleScene(30.6 + t, true) == 2,
          "Invalid title_image start offset");
  CompareCommands({complete.front_draws.end() - std::size(glyphs),
                   complete.front_draws.end()},
                  shifted.front_draws);
  Require(!shifted.SampleScene(40.6, true), "Title held after AET end");
  for (auto invalid : {"-1", "nan", "2s"}) {
    selected.display["title_image.time"] = invalid;
    Titles broken({}, rom, selected, {});
    Require(!broken.Active() && broken.Verify().missing_layers == 1,
            "Invalid title time accepted");
  }
  field.display["title_image.aet_name"] = "missing_title";
  Titles missing({}, rom, field, timeline);
  missing.SampleScene(t, true);
  Require(missing.Verify().missing_layers == 1,
          "Missing title reference was not reported");
  CompareCommands(baseline.front_draws, missing.front_draws);
}

// 旧的同帧缓存只键入时间与绘制后端，暂停切换画风也须重建透明度。
void CheckInstanceOpacity(const Rom& rom) {
  auto layer = OpenTitle(rom, 638);
  constexpr double kScene = 21.061749;
  const auto alpha = [&](float scale) {
    layer.SamplePlayback(kScene, true, 0, scale);
    Require(layer.front_draws.size() == 1, "expected one AET flare");
    return layer.front_draws.front().alpha;
  };
  // 此秒数的原始曲线为 111.872。先量化再乘会得到 66，原版绘制为 67。
  Require(alpha(1) == 111 && alpha(.6f) == 67 && alpha(1) == 111,
          "AET opacity before byte conversion or same-time style switch");
  layer.SamplePlayback(kScene, true, 0, 0.f);
  Require(layer.front_draws.empty(), "zero AET opacity drew a sprite");
  layer.SampleScene(kScene, true);
  Require(
      layer.front_draws.size() == 1 && layer.front_draws.front().alpha == 111,
      "standalone sampling inherited MM opacity");
}

// 场次使用上一拍推进值，脚本选层、曲名与编辑效果仍按本拍秒数。
// 19296 的视矩阵推算出前一拍，最初的 60 Hz 间隔为构造值。
void CheckFieldPlayback(const Rom& rom) {
  auto absolute = OpenTitle(rom, 272);
  auto live = OpenTitle(rom, 272);
  constexpr double kPrevious = 13.714829557, kTarget = 13.865877;
  constexpr double kStep = 1. / 60;
  const float gap = float((kTarget - kPrevious) * 60.);
  live.StartStreaming(kPrevious - kStep);
  auto compare = [&](double now, float step, double phase) {
    Require(live.SamplePlayback(now, true, step) ==
                absolute.SampleScene(phase, true),
            "AET playback channels");
    CompareCommands(absolute.front_draws, live.front_draws);
    CompareCommands(absolute.back_draws, live.back_draws);
  };
  compare(kPrevious - kStep, 0, kPrevious - kStep);
  compare(kPrevious, 1, kPrevious);
  compare(kTarget, gap, kPrevious + kStep);
  Require(live.front_draws.size() == 8 && live.front_draws[4].alpha > 230 &&
              live.front_draws[5].alpha > 150,
          "AET over-advanced lights and smoke on a long present");
  compare(kTarget, 0, kPrevious + kStep);
  // 更换提交方式或重复暂停帧不能二次推进，也不能吞掉下一次应使用的间隔。
  Require(live.SamplePlayback(kTarget, false, 0) ==
                  absolute.SampleScene(kPrevious + kStep, false) &&
              live.front.rgba == absolute.front.rgba,
          "AET paused CPU phase");
  compare(kTarget + kStep, 1, kTarget + kStep);
  compare(kPrevious, 0, kPrevious);
  compare(kTarget, gap, kTarget);
  live.ResetPlayback();
  compare(kTarget, 0, kTarget);

  // CHANGE_FIELD 跨过创建时刻时，场次 AET 第一拍从指定首帧开始。
  const auto* song = rom.Find(272);
  const auto tl = ChartTimeline::Load(song->Choose()->path);
  auto cut = std::find_if(tl.fields.begin(), tl.fields.end(), [](auto& field) {
    return field.time > 16.6 && field.time < 16.7;
  });
  Require(cut != tl.fields.end(), "Missing AET field cut");
  const double start = cut->time;
  compare(start - kStep, 0, start - kStep);
  compare(start + kStep, 2, start);
  compare(start + 2 * kStep, 1, start + 2 * kStep);
  live.ResetPlayback();
  compare(start + kStep, 0, start + kStep);
}

// 0x28ED50 保留的是合成层的最后一帧。普通的相邻同名场次既不移除它，
// 也不因为经过时间超过合成长度而从第一帧重播。
void CheckFieldHold(const Rom& rom) {
  auto layer = OpenTitle(rom, 45);
  auto reference = OpenTitle(rom, 45);
  constexpr double kEnd = 3.5 + 239. / 60.;
  Require(reference.SampleScene(kEnd, true) == 2 &&
              reference.front_draws.size() == 1 &&
              reference.front_draws[0].alpha == 127,
          "missing final halation frame");
  const auto& last = reference.front_draws;
  // 同一场次停止、后续场次复用、从后面倒退都应留下这张图。
  for (double t : {8., 11., 15.75, 16.25, 9.}) {
    layer.SampleScene(t, true);
    CompareCommands(last, layer.front_draws);
  }
  // 子帧跨过末帧时，第二拍必须停在 239，不能因越过 240 而漏画。
  layer.SamplePlayback(kEnd - .005, true, 2.f);
  layer.SamplePlayback(kEnd + .025, true, 1.f);
  CompareCommands(last, layer.front_draws);
  layer.SamplePlayback(kEnd + .025, true, 0.f);
  CompareCommands(last, layer.front_draws);
}

// 用固定 90 Hz 的合成输入检验递推精度。此层从 752 帧起，两步加法的
// 单精度结果为 753.333374；先累计 double 秒再加起点会得到相邻的较小值。
void CheckFieldRounding(const Rom& rom) {
  auto layer = OpenTitle(rom, 266);
  auto reference = OpenTitle(rom, 266);
  constexpr double kStart = 12.533;
  constexpr float kAfterTwo = 753.3333740234375f;
  for (int i = 0; i <= 2; ++i)
    layer.SamplePlayback(kStart + i / 90., true, 60.f / 90.f);
  reference.SampleScene(kStart + (kAfterTwo - 752.f) / 60., true);
  Require(!reference.front_draws.empty(), "missing fractional field sample");
  CompareCommands(reference.front_draws, layer.front_draws);
}

// 22051 的上拍 VB 和当拍 VB 可各自约束局部帧，但不能还原整段 M。
// 这里仅复验这两个实际提交状态，不用推测的全局 FPS 来设置场次偏移。
void CheckFilmPlayback(const Rom& rom) {
  auto film = OpenTitle(rom, 46);
  auto reference = OpenTitle(rom, 46);
  constexpr double kPrevious = 22.74605;
  reference.SampleScene(kPrevious, true);
  Require(reference.front_draws.size() == 4 &&
              reference.front_draws[1].alpha == 74 &&
              reference.front_draws[3].alpha == 51 &&
              reference.front_draws[3].sprite.left == 934,
          "incorrect film layer before draw 1602");
  constexpr double kCurrent = 22.85378;
  // 以两个顶点样本反推的相位差检查推进次序。第二次提交之前故意重复刷新。
  const auto step = static_cast<float>((kCurrent - kPrevious) * 60.);
  // 定位与进入实播的画面相同，仍应创建实例并保留实播的第一段进位。
  film.SampleScene(kPrevious, true);
  film.SamplePlayback(kPrevious, true, step);
  film.SamplePlayback(kPrevious, true, 0.f);
  CompareCommands(reference.front_draws, film.front_draws);
  reference.SampleScene(kCurrent, true);
  film.SamplePlayback(kPrevious + 1. / 60, true, 1.f);
  CompareCommands(reference.front_draws, film.front_draws);
}

// 原始双平面 SPR 首次出现、连续曝光、暂停、前跳和回退均不能少一张图或改动混合结果。
void CheckStreaming(const Rom& rom) {
  auto reference = OpenTitle(rom, 266);
  auto streamed = OpenTitle(rom, 266);
  streamed.StartStreaming(69.5);
  streamed.SampleScene(69.5, true);
  const auto paused = streamed.front_draws;
  // 暂停时不推进时钟。即使首个 sample 早于后台完成，也应能将后来的结果分帧上传。
  const auto timeout =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (streamed.Upcoming().empty() &&
         std::chrono::steady_clock::now() < timeout) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    streamed.SampleScene(69.5, true);
  }
  Require(!streamed.Upcoming().empty() && paused == streamed.front_draws,
          "Paused AET prefetch stalled");
  for (double t :
       {69.5, 70.23, 70.25, 71.5, 71.52, 71.52, 91.42, 91.5, 31.99, 70.25}) {
    int flags = reference.SampleScene(t, true);
    Require(flags == streamed.SampleScene(t, true), "Streamed AET layer flags");
    CompareCommands(reference.front_draws, streamed.front_draws);
    CompareCommands(reference.back_draws, streamed.back_draws);
    for (const auto& next : streamed.Upcoming()) {
      Require(next.image && next.image->revision &&
                  next.image->rgba.size() ==
                      std::size_t(next.image->width) * next.image->height * 4,
              "Published incomplete AET image");
    }
  }
}

// 22051 的 1602、1609、1613、1616 依次是同一张胶片的乘色与加色、噪点和竖线。
// 用噪点左上角与竖线位置独立定位 AET 局部帧，不把摄像机采样时间当成特效播放时间。
void CheckSceneMultiply(const Rom& rom) {
  auto film = OpenTitle(rom, 46);
  constexpr double t = 22.85378;
  Require(film.SampleScene(t, true) == 2 && film.front_draws.size() == 4 &&
              film.front.rgba.empty(),
          "Multiply foreground must reach GPU as an ordered batch");
  const auto& batch = film.front_draws;
  constexpr int modes[] = {6, 5, 3, 3}, alpha[] = {255, 58, 127, 50};
  for (std::size_t i = 0; i < std::size(modes); ++i)
    Require(batch[i].mode == modes[i] && batch[i].alpha == alpha[i] &&
                batch[i].sprite.image,
            "Film blend order or vertex opacity differs from captured draws");
  const auto& mul = batch[0].sprite;
  const auto& add = batch[1].sprite;
  Require(mul.image->width == 320 && mul.image->height == 180 &&
              mul.inverse == add.inverse && batch[3].sprite.left == 930 &&
              batch[3].sprite.right == 942,
          "Film texture or noise placement differs from captured draws");
  // KERARE 不透明，第二次加色的 RGB 保留原始色值。预乘乘色图块移除中性色后，
  // GPU 两个混合项的系数之和必须仍等于该色值，否则黑色底图会出现额外的红色。
  for (int x : {200, 525, 850}) {
    int rgb[4], factor[4];
    Require(mul.Sample<false>(x, 150, factor) && add.Sample<false>(x, 150, rgb),
            "Missing film sample");
    for (int c = 0; c < 3; ++c)
      Require(
          std::abs(255 - factor[3] + factor[c] - rgb[c]) <= 1,
          "Multiply texture no longer reconstructs the original attenuation");
  }
  Require(film.Sample(t, true) == 2 && film.front_draws.empty() &&
              !film.front.rgba.empty(),
          "Standalone export needs a complete RGBA layer");
  Require(film.SampleScene(t, true) == 2 && film.front_draws.size() == 4,
          "Paused scene reused flattened multiply export");

  // 另一套图集也须走相同的场景混合路径。
  auto noise = OpenTitle(rom, 438);
  Require((noise.SampleScene(0, true) & 2) &&
              std::any_of(noise.front_draws.begin(), noise.front_draws.end(),
                          [](const sprites::Draw& d) { return d.mode == 6; }),
          "Second scene multiply batch flattened on CPU");
}

// PV625 的这一帧只有加色前景。同一秒反复切换导出格式和播放格式，不能误复用另一种图像。
void CheckSceneOutput(const Rom& rom) {
  // 4677 帧 EID 3421 的视线方向对应 A3DA 约 5.3332 秒。700×250 前景加色图块的顶点透明度为 25/255。
  auto light = OpenTitle(rom, 832);
  Require(light.SampleScene(5.3332, true) == 2 && light.front_draws.size() == 1,
          "Missing AET light");
  const auto& draw = light.front_draws.front();
  Require(draw.mode == 5 && draw.alpha == 25 && draw.sprite.image &&
              draw.sprite.image->width == 700 &&
              draw.sprite.image->height == 250,
          "AET additive vertex differs from captured draw");
  auto titles = OpenTitle(rom, 625);
  constexpr double t = 97;
  Require(titles.Sample(t) == 2, "Missing PV625 export");
  const auto straight = titles.front.rgba;
  Require(titles.SampleScene(t, false) == 2 && straight != titles.front.rgba,
          "Stale straight image reused");
  const auto scene = titles.front.rgba;
  int lit = 0;
  for (std::size_t i = 0; i < scene.size(); i += 4) {
    Require(!scene[i + 3], "PV625 pure add attenuated its background");
    if (scene[i] || scene[i + 1] || scene[i + 2])
      ++lit;
  }
  Require(lit > 0 && titles.SampleScene(t, true) == 2 &&
              !titles.front_draws.empty(),
          "Lost PV625 glow");
  SceneImage batch;
  sprites::Canvas target{batch, nullptr, sprites::Canvas::Output::kScene};
  target.pending = titles.front_draws;
  Require(target.Finish() && batch.rgba == scene,
          "AET scene CPU and queued commands disagree");
  Require(titles.Sample(t) == 2 && titles.front.rgba == straight,
          "Stale premultiplied image reused");
}

// 加色图层上的黑色遮罩覆盖普通 RGBA、DXT5 与双平面三种存储格式。
void CheckAlpha(const Rom& rom, int id, double time, const std::string& key) {
  auto atlas = sprites::Load(rom.root, "gam_pv" + sprites::PvCode(id));
  const auto source = atlas.at(key).Decode();
  auto titles = OpenTitle(rom, id);
  Require(titles.Sample(time, true) & 2, "Missing AET alpha fixture");
  bool nonzero = false;
  for (const auto& draw : titles.front_draws) {
    auto image = draw.mask.image;
    if (!image || draw.mode != 5 || image->width != source.width ||
        image->height != source.height)
      continue;
    Require(image->rgba.size() == source.rgba.size(), "Wrong AET mask size");
    for (std::size_t i = 3; i < source.rgba.size(); i += 4) {
      Require(image->rgba[i] == source.rgba[i], "AET mask lost original alpha");
      nonzero |= source.rgba[i] > 0;
    }
  }
  Require(nonzero, "Missing nonzero AET mask for additive layer");
  CompareBatch(titles, time);
}

// PV638 在相邻场景中延续同一合成，同一张图分别带有标记 3 和 1，应共用原始透明度。
void CheckSharedMask(const Rom& rom) {
  auto titles = OpenTitle(rom, 638);
  // 9107 的两个遮罩矩形反推合成帧 215.65698，EID 872/875 的透明度为 255/51。
  // 直接按歌曲秒定位到 221.47098 帧时第二笔为 60。两种时钟均只取一次链首。
  for (auto [seconds, alpha] :
       {std::pair{215.65698 / 60., 51}, {3.691183, 60}}) {
    titles.Sample(seconds, true);
    std::vector<int> opacity;
    for (const auto& draw : titles.front_draws)
      if (draw.mask.image)
        opacity.push_back(draw.alpha);
    Require(opacity == std::vector<int>{255, alpha},
            "Paired sprite opacity was applied twice");
  }

  for (auto [time, expected] : {std::pair{13.485, 0},
                                {13.5, 2},
                                {14., 2},
                                {15.2, 2},
                                {15.4, 0},
                                {14., 2}}) {
    Require(titles.Sample(time, true) & 2, "PV638 missing scene");
    std::vector<std::uint64_t> versions;
    for (const auto& draw : titles.front_draws) {
      if (auto mask = draw.mask.image) {
        Require(mask->width == 256 && mask->height == 256,
                "PV638 unexpected mask");
        versions.push_back(mask->revision);
      }
    }
    Require(int(versions.size()) == expected,
            "PV638 matte count at field transition");
    if (expected)
      Require(versions[0] == versions[1],
              "Same mask acquired two texture variants");
  }
  CompareBatch(titles, 14.);
  auto held = titles.front.rgba;
  titles.Sample(15.4, true);
  Require(titles.Sample(14., false) == 2 && titles.front.rgba == held,
          "PV638 seek changed masked content");
}

// PV619 的加色内容挂到普通遮罩，PV627 刚好相反。命令模式和 CPU 回放都应以遮罩为准。
void CheckMaskBlend(const Rom& rom, int pv, double time, int mode,
                    const std::vector<int>& expected) {
  auto titles = OpenTitle(rom, pv);
  Require(titles.Sample(time, true) & 2, "Masked sprite missing");
  std::vector<int> opacity;
  for (const auto& draw : titles.front_draws) {
    if (!draw.mask.image)
      continue;
    Require(draw.mode == mode,
            "AET used the attached sprite blend instead of the chain head");
    opacity.push_back(draw.alpha);
  }
  Require(opacity == expected, "AET paired sprite count or opacity");
  CompareBatch(titles, time);
}

// 只合成测试用的 DSC 调度，图层、曲线和图块仍从本机原始 AET、SPR 读取。
// 将各难度引用的图集各调度一次，同时检查无场景表的曲目、未知槽和停止指令。
void CheckEffectCatalog(const Rom& rom) {
  std::set<int> ids;
  for (const auto& song : rom.songs) {
    for (const auto& chart : song.charts) {
      for (const auto& [slot, id] : chart.edit_effects)
        if (id >= 0)
          ids.insert(id);
    }
  }
  Require(ids.size() == 46, "Expected 46 GAM_EFF banks");
  Song sample;
  std::vector<std::uint8_t> script;
  auto word = [&](int n) {
    for (int shift = 0; shift < 32; shift += 8)
      script.push_back(std::uint8_t(std::uint32_t(n) >> shift));
  };
  auto event = [&](int sec, int slot) {
    word(1);
    word(sec * 100000);
    word(43);
    word(slot);
    word(1000);
  };
  word(0x16030121);
  word(1);
  word(0);
  word(25);
  int index = 0;
  for (int id : ids) {
    sample.edit_effects[index] = id;
    event(index, index);
    ++index;
  }
  event(index, -1);
  event(index + 1, index);
  event(index + 2, index);
  event(index + 3, -1);
  word(32);
  word(0);
  auto timeline = ChartTimeline::Project(DscScript::Decode(script));
  Titles titles({}, rom, sample, timeline);
  auto stats = titles.Verify();
  Require(titles.Active() && stats.layers == index && stats.sprites > index &&
              stats.missing_layers == 1 && !stats.missing_sources &&
              !stats.failed_tiles,
          "Incomplete GAM_EFF catalog or invalid missing-slot count");
  Require(titles.Sample(.5, true) == 2 && !titles.front_draws.empty(),
          "Effect-only chart not rendered");
  Require(!titles.Sample(index, true) && titles.front_draws.empty() &&
              !titles.Sample(index + 1.5, true),
          "Stopped or unresolved effect retained previous frame");
  std::cout << ids.size() << " GAM_EFF banks, " << stats.sprites
            << " sprites\n";
}

// 只构造 43 的派发边界，合成实际的花瓣与翻面素材。第一列为 DSC 的十微秒时间。
Titles EffectSequence(const Rom& rom,
                      std::initializer_list<std::array<int, 3>> events,
                      int music_tick = 0) {
  Song song;
  song.edit_effects = {{0, 0}, {1, 71}};
  std::vector<std::uint8_t> script;
  auto words = [&](std::initializer_list<int> values) {
    for (int n : values)
      for (int shift = 0; shift < 32; shift += 8)
        script.push_back(std::uint8_t(std::uint32_t(n) >> shift));
  };
  words({0x16030121});
  bool started = false;
  for (auto [tick, slot, speed] : events) {
    if (!started && tick >= music_tick) {
      words({1, music_tick, 25});
      started = true;
    }
    words({1, tick, 43, slot, speed});
  }
  if (!started)
    words({1, music_tick, 25});
  words({1, 400000, 32, 0});
  return Titles({}, rom, song,
                ChartTimeline::Project(DscScript::Decode(script)));
}

// 编辑特效在派发前按旧速度递进。比较独立时刻的实图，覆盖暂停、预取、同槽变速、
// 同拍停止再开、非循环重触发，以及定位后第一拍的绝对相位。
void CheckEffectPlayback(const Rom& rom) {
  auto live = EffectSequence(rom, {{100000, 0, 1000},
                                   {103500, 0, 0},
                                   {106500, 0, 2000},
                                   {110000, -1, 1000},
                                   {110000, 0, 1000},
                                   {113000, 1, 1000},
                                   {140050, 1, 3000},
                                   {160000, -1, 1000}});
  auto petals = EffectSequence(rom, {{0, 0, 1000}});
  auto wipe = EffectSequence(rom, {{0, 1, 1000}});
  live.StartStreaming(.997);
  Require(live.SamplePlayback(.997, true, 0) == 0,
          "EDIT_EFFECT dispatched ahead of TIME");
  auto compare = [&](double now, float step, Titles& reference, double frame) {
    Require(live.SamplePlayback(now, true, step) == 2 &&
                reference.SampleScene(frame / 60., true) == 2,
            "Missing EDIT_EFFECT channel");
    CompareCommands(reference.front_draws, live.front_draws);
    if (reference.front_draws.empty())
      Require(live.front.rgba == reference.front.rgba,
              "EDIT_EFFECT playback CPU phase");
  };
  compare(1.007, .6f, petals, 0);
  compare(1.007 + 1. / 60, 1, petals, 1);
  compare(1.007 + 2. / 60, 1, petals, 2);
  compare(1.007 + 3. / 60, 1, petals, 2);
  compare(1.007 + 4. / 60, 1, petals, 2);
  compare(1.007 + 5. / 60, 1, petals, 4);
  compare(1.007 + 6. / 60, 1, petals, 0);
  compare(1.143, 2.16f, wipe, 0);
  // 独立资源查询和异步预取不能消费这一拍、也不能令后续提交丢失真实起点。
  live.Sample(1.5, false);
  live.SampleScene(1.393, true);
  // 只记录到相隔 15 帧的两次呈现，本次演员倍率为 1。旧特效需补齐完整脚本间隔。
  compare(1.393, 1, wipe, 15);
  compare(1.393, 0, wipe, 15);
  compare(1.41, 1.02f, wipe, 0);
  compare(1.41 + 5. / 60, 1, wipe, 15);
  Require(live.SamplePlayback(1.602, true, 6.52f) == 0,
          "Stopped EDIT_EFFECT still visible");
  // 同一次演出中重访首次派发、实际呈现点及两个点的中间时刻。
  live.ResetPlayback(true);
  compare(1.393, 0, wipe, 15);
  live.SampleScene(1.393, true);
  compare(1.393, 0, wipe, 15);
  compare(1.268, 0, wipe, 7.5);
  compare(1.135, 0, wipe, 0);
  compare(1.41 + 5. / 60, 0, wipe, 15);
  live.ResetPlayback(true);
  compare(1.007 + 5. / 60, 0, petals, 4);
  compare(1.057, 0, petals, 2);
  // 再次跨过同一条指令，新的实播起点须替换前一遍的记录。
  live.SamplePlayback(1.128, true, 0);
  compare(1.146, 1, wipe, 0);
  compare(1.396, 1, wipe, 15);
  live.ResetPlayback(true);
  compare(1.396, 0, wipe, 15);
  live.ResetPlayback(true);
  // 清除本场历史后还原从音乐零点以 60 Hz 进入的相位。第 68 拍才有第一条翻面，
  // 第 85 拍重新创建三倍速对象。边界和首次常规拍之间的单点已能观察到第零帧。
  live.ResetPlayback();
  compare(1.131, 0, wipe, 0);
  compare(68. / 60 + .25, 0, wipe, 15);
  compare(1.41, 0, wipe, 0);
  // 五拍三倍速逐次累加为 0.25000003 秒，几何必须与逐拍执行的结果严格相同。
  float tripled = 0.f;
  for (int i = 0; i < 5; ++i)
    tripled += (1.f / 60.f) * 3.f;
  compare(85. / 60 + 5. / 60, 0, wipe, tripled * 60.f);
  // 同一常规拍内连续变速，先前的时间片仍使用原倍率。开场预演从 DSC 零点计时。
  live = EffectSequence(rom,
                        {{100000, 0, 1000}, {120100, 0, 0}, {120200, 0, 2000}});
  compare(1.2125, 0, petals, 12.75);
  compare(74. / 60, 0, petals, 15);
  live = EffectSequence(rom, {{1000, 1, 1000}}, 2700);
  compare(-.013, 0, wipe, 0);
  compare(1. / 60 - .027 + .25, 0, wipe, 15);

  // 音乐开始前创建、音乐后变速的循环对象。直接跳转与逐拍累积应绘制相同的图块。
  auto continuous =
      EffectSequence(rom, {{0, 0, 1000}, {122000, 0, 3000}}, 2700);
  auto single = EffectSequence(rom, {{0, 0, 1000}, {122000, 0, 3000}}, 2700);
  for (int step = 0; step <= 213; ++step)
    continuous.SamplePlayback(step / 60., true, step ? 1.f : 0.f);
  single.SamplePlayback(213. / 60., true, 0);
  Require(!continuous.front_draws.empty(), "Expected visible looping effect");
  CompareCommands(continuous.front_draws, single.front_draws);
}

// 对照实际谱面的三条路径，按预期实例顺序重放分离批次，并检查没有重复提交图层。
void CheckEffectOrder(const Rom& rom, int id, double time, bool edit_first) {
  auto song = rom.Find(id);
  Require(song && song->Choose(), "Missing layered EDIT_EFFECT chart");
  auto& chart = *song->Choose();
  auto timeline = ChartTimeline::Load(chart.path);
  auto full = song->ForChart(chart);
  auto field = full;
  field.display.erase("title_image.aet_name");
  field.edit_effects.clear();
  auto effects = full;
  effects.display.erase("title_image.aet_name");
  effects.field_data.clear();
  // 空时间轴单独采样曲名。三个独立通道拼回去后，应与一次完整播放逐像素相同。
  Titles label({}, rom, full, {});
  label.Sample(time, true);
  Titles a({}, rom, full, timeline), b({}, rom, field, timeline),
      c({}, rom, effects, timeline);
  Require((a.Sample(time, true) & 2) && (b.Sample(time, true) & 2) &&
              (c.Sample(time, true) & 2),
          "Expected both field and edit effect layers");
  const auto& first = edit_first ? c.front_draws : b.front_draws;
  const auto& second = edit_first ? b.front_draws : c.front_draws;
  Require(!first.empty() && !second.empty() &&
              a.front_draws.size() ==
                  first.size() + second.size() + label.front_draws.size(),
          "Lost or repeated AET commands");
  SceneImage expected;
  sprites::Canvas canvas{expected};
  canvas.pending = first;
  canvas.pending.insert(canvas.pending.end(), second.begin(), second.end());
  canvas.pending.insert(canvas.pending.end(), label.front_draws.begin(),
                        label.front_draws.end());
  Require(canvas.Finish() && (a.Sample(time, false) & 2) &&
              a.front.rgba == expected.rgba,
          "Incorrect field, EDIT_EFFECT or title foreground order");
}

// PV442 的 GAM_EFF071 在第 64.8 帧附近水平翻转。心形收拢时黑色底图仍完全不透明，
// 与前景消失或透出舞台的故障不同。返回 1280×720 画布上可见心形的水平跨度。
int HeartWidth(Titles& titles, double seconds) {
  Require((titles.Sample(seconds, false) & 2) != 0, "PV442 missing heart wipe");
  const auto& pixels = titles.front.rgba;
  Require(pixels.size() == sprites::kScreenW * sprites::kScreenH * 4,
          "PV442 heart wipe canvas");
  int left = sprites::kScreenW, right = -1;
  for (size_t i = 0; i < pixels.size(); i += 4) {
    if (pixels[i + 3] != 255)
      throw std::runtime_error("PV442 heart wipe lost its opaque background");
    if (std::max({pixels[i], pixels[i + 1], pixels[i + 2]}) <= 4)
      continue;
    int x = int(i / 4 % sprites::kScreenW);
    left = std::min(left, x);
    right = std::max(right, x);
  }
  if (right < 0)
    return 0;
  Require(left + right == sprites::kScreenW - 1,
          "PV442 heart wipe moved off center");
  return right - left + 1;
}

// 验证跨场循环、从零速度恢复、跳转和乘色 CPU 回退，避免只检查引用表却没有实际画面。
void CheckEffects(const Rom& rom) {
  CheckEffectCatalog(rom);
  CheckEffectPlayback(rom);
  // 9.166666 秒起原始题字覆盖了循环花瓣，只比较花瓣与转场自身的像素周期。
  auto only_effects = [&](int id, bool external = false) {
    auto* song = rom.Find(id);
    Require(song && song->Choose(), "Missing EDIT_EFFECT chart");
    const auto& chart = *song->Choose();
    auto selected = song->ForChart(chart);
    selected.mod_definition = external;
    selected.display.erase("title_image.aet_name");
    return Titles({}, rom, selected, ChartTimeline::Load(chart.path));
  };
  auto petals = only_effects(427);
  CompareBatch(petals, .5);
  auto first = petals.front.rgba;
  Require(petals.Sample(5.) == 2 && petals.front.rgba != first,
          "PV427 frozen petals");
  for (double t : {6.5, 12.5, .5})
    Require(petals.Sample(t) == 2 && petals.front.rgba == first,
            "PV427 six-second loop or seek");
  auto titled = OpenTitle(rom, 427);
  Require(titled.Sample(6.5) == 2 && titled.front.rgba == first &&
              titled.Sample(12.5) == 2 && titled.front.rgba != first &&
              titled.Sample(.5) == 2 && titled.front.rgba == first,
          "PV427 delayed title not layered over looping petals");
  auto wipe = only_effects(442);
  Require(wipe.Sample(0) == 3,
          "PV442 missing zero-speed effect over background");
  auto held = wipe.front.rgba;
  Require(wipe.Sample(1.5) == 3 && wipe.front.rgba == held &&
              wipe.Sample(2) == 3 && wipe.front.rgba != held,
          "PV442 held black transition or next effect");
  CompareBatch(wipe, 6.6);
  Require(HeartWidth(wipe, 6.5) > 400 && HeartWidth(wipe, 6.6) == 4 &&
              HeartWidth(wipe, 6.617) == 0 && HeartWidth(wipe, 6.683) > 300 &&
              HeartWidth(wipe, 6.6) == 4,
          "PV442 heart wipe did not close, reopen and seek");
  // 原版多轴旋转后心尖向右，面积重心偏左。投影由实际层决定，与曲目表来源无关。
  auto balance = [&](Titles& sample) {
    CompareBatch(sample, 7.02);
    Require((sample.Sample(7.02, false) & 2) != 0, "Missing rotated wipe");
    const auto& pixels = sample.front.rgba;
    int sum = 0;
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
      if (std::max({pixels[i], pixels[i + 1], pixels[i + 2]}) > 4)
        sum += int(i / 4 % sprites::kScreenW) - sprites::kScreenW / 2;
    }
    return sum;
  };
  auto external = only_effects(442, true);
  Require(balance(wipe) < 0 && balance(external) == balance(wipe),
          "Internal / mod heart projection");
  auto noise = OpenTitle(rom, 438);
  Require((noise.Sample(0, true) & 2) && noise.front_draws.empty() &&
              !noise.front.rgba.empty(),
          "PV438 multiply effect did not use CPU compositor");
  CheckEffectOrder(rom, 436, 27.75, true);
  CheckEffectOrder(rom, 442, 72.7, false);
  // 同优先级先后关系会在同一场次内改变。PV437 两条指令同帧，按 DSC 字节顺序提交。
  CheckEffectOrder(rom, 418, 20.3273, true);
  CheckEffectOrder(rom, 418, 20.5909, false);
  CheckEffectOrder(rom, 437, 162.1, true);
}

// 两首教学曲全程依赖二维合成。逐场抽取中点，检查正向及反向跳转时前景与背景是否同时可用。
void CheckTutorial(const Rom& rom, int id, int expected, double masked_time) {
  const auto* song = rom.Find(id);
  Require(song && song->Choose(), "Missing tutorial chart");
  auto timeline = ChartTimeline::Load(song->Choose()->path);
  auto titles = OpenTitle(rom, id);
  auto stats = titles.Verify();
  Require(
      !stats.missing_layers && !stats.missing_sources && !stats.failed_tiles,
      "Unresolved tutorial SPR");
  std::vector<double> times;
  for (std::size_t i = 0; i < timeline.fields.size(); ++i) {
    auto start = timeline.fields[i].time;
    auto end = i + 1 < timeline.fields.size() ? timeline.fields[i + 1].time
                                              : timeline.end_time;
    if (end > start)
      times.push_back((start + end) * .5);
  }
  Require(int(times.size()) == expected, "Unexpected tutorial field count");
  for (int pass = 0; pass < 2; ++pass) {
    for (double t : times)
      Require(titles.Sample(t, true) == 3, "Missing tutorial layer after seek");
    std::reverse(times.begin(), times.end());
  }
  Require(titles.Sample(masked_time, true) == 3 &&
              std::any_of(titles.front_draws.begin(), titles.front_draws.end(),
                          [](const sprites::Draw& d) {
                            return d.mask.image != nullptr;
                          }),
          "Missing tutorial matte");
  CompareBatch(titles, masked_time);
  // Steam 语言包提供 PV700 二维教学，但没有 PV701。缺少翻译时同帧必须与原图逐字节一致。
  const auto time = times.front();
  Require(titles.Sample(time) == 3, "Missing base tutorial frame");
  for (const auto& entry : kMenuLanguages) {
    if (entry.code == "ja")
      continue;
    MenuLocale pack(rom, entry.code);
    if (!pack.HasPair("gam_pv700"))
      continue;
    auto translated = OpenTitle(rom, id, entry.code);
    auto localized = translated.Verify();
    Require(!localized.missing_layers && !localized.missing_sources &&
                !localized.failed_tiles,
            "Unresolved localized tutorial SPR");
    Require(translated.Sample(time) == 3, "Missing localized tutorial frame");
    if (id == 700)
      Require(translated.front.rgba != titles.front.rgba,
              "PV700 did not use translated AET");
    if (id == 701 && !pack.HasPair("gam_pv701"))
      Require(translated.front.rgba == titles.front.rgba &&
                  translated.back.rgba == titles.back.rgba,
              "PV701 changed without a translation");
    for (auto it = times.rbegin(); it != times.rend(); ++it)
      Require(translated.Sample(*it, true) == 3,
              "Missing localized tutorial layer after seek");
  }
  std::cout << "PV" << id << " fields " << times.size() << " forward/reverse\n";
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Standalone();
    if (argc > 1) {
      auto rom = Rom::Open(argv[1]);
      CheckMenu(rom);
      auto home =
          argc > 2 ? fs::path(argv[2]) : fs::absolute(argv[0]).parent_path();
      for (auto& song : rom.songs) {
        auto cover = LoadCover(rom.root, song.id, song.audio_path);
        Require(cover.width > 0 && cover.height > 0 &&
                    cover.rgba.size() ==
                        std::size_t(cover.width) * cover.height * 4,
                "Missing cover");
      }
      std::cout << rom.songs.size() << " covers\n";
      auto body = ShirtImage(rom.root, 0);
      Require(body.width == 2048 && body.height == 1024 &&
                  body.rgba.size() == 2048 * 1024 * 4,
              "Unexpected shirt BODY mip");
      Replay(rom, home, 700, 3);
      Replay(rom, home, 701, 3);
      Replay(rom, home, 600, 2);
      Replay(rom, home, 203, 0);
      CheckAlpha(rom, 638, 4.25, "logo_msk01");
      CheckAlpha(rom, 104, 179.5, "logo_msk02");
      CheckAlpha(rom, 832, 32.5, "cre_msk");
      CheckSharedMask(rom);
      CheckMaskBlend(rom, 619, 6.625, 3, {255});
      // 末笔的父级透明度 .7 乘以遮罩 .00604324 量化为 1，旧算法会丢掉这一笔。
      CheckMaskBlend(rom, 627, 214.375, 5, {34, 14, 12, 21, 15, 1});
      CheckTitleImage(rom);
      CheckEffects(rom);
      CheckTutorial(rom, 700, 31, 249.);
      CheckTutorial(rom, 701, 13, 10.);
      CheckSceneOutput(rom);
      CheckSceneMultiply(rom);
      CheckStreaming(rom);
      CheckFieldPlayback(rom);
      CheckFieldHold(rom);
      CheckFieldRounding(rom);
      CheckFilmPlayback(rom);

      CheckInstanceOpacity(rom);
      auto native = OpenTitle(rom, 85);
      CompareBatch(native, 21.);
      Require(std::any_of(native.front.rgba.begin(), native.front.rgba.end(),
                          [](std::uint8_t value) { return value != 0; }),
              "PV085 native title was dropped");
      auto& song = *rom.Find(739);
      auto tl = ChartTimeline::Load(song.Choose()->path);
      Titles layers(home, rom, song, tl);
      for (double time : {104.3, 105.6, 104.3}) {
        Require(layers.Sample(time, true) == 2 && !layers.front_draws.empty(),
                "Missing AET draw commands");
        auto held = layers.front_draws;
        for (auto& cmd : held) {
          Require(cmd.sprite.image && cmd.sprite.image->revision > 0,
                  "Unversioned AET tile");
          Require(cmd.alpha >= 0 && cmd.alpha <= 255,
                  "AET opacity out of range");
        }
        Require(layers.Sample(time, true) == 2 && layers.front_draws == held,
                "Unstable batched paused frame");
        Require(layers.Sample(time, false) == 2 && layers.front_draws.empty() &&
                    layers.front.rgba.size() == 1280 * 720 * 4,
                "Cannot switch back to CPU compositing");
      }
    }
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "sprites_test " << e.what() << '\n';
    return 1;
  }
}
