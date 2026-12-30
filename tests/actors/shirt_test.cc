#include "actors/shirt.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "actors/assets.h"
#include "actors/costume.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "sprites/sprites.h"

namespace {
namespace fs = std::filesystem;
using namespace anydiva;
constexpr ShirtPixel kRed{255, 0, 0, 255};
constexpr ShirtPixel kBlue{0, 0, 255, 255};
constexpr ShirtPixel kGreen{0, 255, 0, 255};

void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 测试只使用自己创建的目录。重新挂载模拟进程重启，防止只读到内存里的旧草稿。
struct TemporaryShirts {
  fs::path path;

  TemporaryShirts() {
    path = fs::temp_directory_path() /
           ("anydiva-design-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    Require(fs::create_directory(path),
            "Cannot create isolated design directory");
    SetShirtDirectory(path);
  }

  ~TemporaryShirts() {
    SetShirtDirectory({});
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void CheckDrawing(const TemporaryShirts& temp) {
  ShirtDesign design;
  design.Stroke(0, 256, 0, 256, 511, 2, kRed);
  design.Fill(0, 20, 20, kBlue);
  Require(design.sides[0][200] == kBlue && design.sides[0][256] == kRed &&
              design.sides[0][301] == ShirtPixel{} &&
              design.sides[1][200] == ShirtPixel{},
          "Fill crossed a boundary or changed the other side");
  design.Stroke(0, 256, 200, 256, 200, 5, {});
  design.Fill(0, 0, 0, kGreen);
  Require(design.sides[0][256 + 200 * kShirtSize] == ShirtPixel{}, "Eraser");
  // 模拟不允许穿越的领口分隔。即使两侧底色相同，填充也必须止于遮罩。
  std::vector<std::uint8_t> mask(kShirtSize * kShirtSize, 255);
  for (int y = 0; y < kShirtSize; ++y)
    mask[y * kShirtSize + 256] = 127;
  design.Fill(1, 0, 0, kGreen, mask);
  Require(design.sides[1][255] == kGreen &&
              design.sides[1][256] == ShirtPixel{} &&
              design.sides[1][257] == ShirtPixel{},
          "Bucket crossed the shirt mask");
  for (int i = 0; i < kShirtSlots; ++i) {
    auto rev = ShirtRevision(i);
    design.sides[1][100] = {std::uint8_t(i + 1), 8, 11, 255};
    SaveShirt(i, design);
    Require(rev != ShirtRevision(i), "Missing revision on save");
  }
  SetShirtDirectory(temp.path);
  for (int i = 0; i < kShirtSlots; ++i) {
    auto stored = LoadShirt(i);
    Require(
        stored.sides[0] == design.sides[0] && stored.sides[1][100][0] == i + 1,
        "Design slot lost during reload");
  }
  auto revision = ShirtRevision(4);
  design.sides[0].clear();
  try {
    SaveShirt(4, design);
    throw std::runtime_error("Invalid canvas accepted");
  } catch (const std::invalid_argument&) {
  }
  Require(ShirtRevision(4) == revision && LoadShirt(4).sides[1][100][0] == 5,
          "Failed save changed working slot");
  std::ofstream(temp.path / "shirt-E.adshirt", std::ios::binary) << "damaged";
  bool failed = false;
  try {
    LoadShirt(4);
  } catch (const std::runtime_error&) {
    failed = true;
  }
  Require(failed, "Damaged design accepted");
}

// 校验真实模块。设计槽按角色连续五项，与预设六人连续的印花编号算法不同。
void CheckCatalog(const Rom& rom, const Wardrobe& outfits, const Song& song) {
  int id = 594;
  for (auto base : {"MIK:180:00", "RIN:051:00", "LEN:043:00", "LUK:044:00",
                    "KAI:045:00", "MEI:035:00"})
    for (int i = 0; i < kShirtSlots; ++i) {
      auto key = ShirtKey(std::string(base) + "+F0", i);
      auto look = ResolveCostume(rom, key);
      Require(ShirtSlot(key) == i && look.shirt == kShirtFirstDesign + i &&
                  look.shirt_texture != UINT32_MAX &&
                  CostumeModule(outfits, key) == id &&
                  CostumeModule(rom, key) == id &&
                  ResolveCast(song, outfits, key).at(0) == key &&
                  CostumeSelection(key, CostumeSlot::kFace) == 0,
              "Design slot mapping or accessory was lost");
      ++id;
    }
  Require(ShirtSlot("MIK:180:32") == -1 && ShirtSlot("MIK:180:38") == -1,
          "Preset crossed into design range");
  for (auto bad : {"MIK:001:33", "RIN:051:38", "TET:001:33"}) {
    bool rejected = false;
    try {
      ResolveCast(song, outfits, bad);
    } catch (const std::invalid_argument&) {
      rejected = true;
    }
    Require(rejected, "Unknown design accepted");
  }
}

// 只检查实际可见批次的材质绑定。左右半片验证正背面，异色小点检查上下方向。
void CheckImage(const Actors& actors, int front) {
  for (const auto& b : actors.scene.batches) {
    if (b.transforms.empty() || b.is_prop)
      continue;
    for (int image : {b.image, b.material.second_image}) {
      if (image < 0)
        continue;
      const auto& texture = actors.scene.images.at(image);
      if (texture.width != 2048 || texture.height != 1024)
        continue;
      auto p = [&](int x, int y, int c) {
        return texture.rgba[4 * (y * texture.width + x) + c];
      };
      if (p(512, 433, front) > 128 && !p(512, 433, 2) &&
          p(1536, 428, 2) > 128 && !p(1536, 428, 0) && p(512, 638, 2) > 128 &&
          !p(512, 638, 1) && !p(512, 228, 2))
        return;
    }
  }
  throw std::runtime_error(
      "Front/back image absent, mirrored or stale on the actor");
}

void CheckWearing(const Rom& rom) {
  auto src = rom.Find(45);
  Require(src && src->Choose(), "Missing Live test chart");
  auto song = src->ForChart(*src->Choose());
  auto timeline = ChartTimeline::Load(src->Choose()->path);
  auto outfits = LoadWardrobe({}, rom.root);
  CheckCatalog(rom, outfits, song);
  Require(CustomShirtImage(rom.root, 4).rgba == ShirtImage(rom.root, 0).rgba,
          "A damaged file blocked preset fallback");

  ShirtDesign design;
  design.Fill(0, 0, 0, kRed);
  design.Stroke(0, 256, 128, 256, 128, 16, kBlue);
  design.Fill(1, 0, 0, kBlue);
  SaveShirt(0, design);
  const std::string key = "MIK:180:33+F0";
  auto actor = std::make_unique<Actors>(rom, song, timeline, key);
  actor->Sample(10);
  CheckImage(*actor, 0);
  auto cast = ResolveCast(song, outfits, key);
  {
    auto same = actor->PrepareCast(rom, song, cast, 10);
    Require((same.Reuse().slots & 1) != 0,
            "Unchanged shirt lost resident actor");
  }
  design.Fill(0, 0, 0, kGreen);
  SaveShirt(0, design);
  auto changed = actor->PrepareCast(rom, song, cast, 10);
  Require((changed.Reuse().slots & 1) == 0,
          "Overwritten design reused old actor");
  actor = std::move(changed).Commit();
  actor->Sample(10);
  CheckImage(*actor, 1);
  design.Fill(0, 0, 0, kRed);
  actor->PreviewShirt(rom, design);
  CheckImage(*actor, 0);
  Require(LoadShirt(0).sides[0][0] == kGreen, "Draft preview wrote to disk");
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc > 2)
    return 2;
  TemporaryShirts temp;
  CheckDrawing(temp);
  if (argc == 1) {
    std::cout << "Shirt drawing, five saved slots and failed saves passed\n";
    return 0;
  }
  CheckWearing(anydiva::Rom::Open(argv[1]));
  std::cout
      << "Shirts: five saved slots, 30 modules, both UV faces, overwrite, Live and draft preview passed\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
