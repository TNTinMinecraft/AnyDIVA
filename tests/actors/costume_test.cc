#include "actors/costume.h"

#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>

#include "resources/dsc.h"
#include "resources/rom.h"
#include "sprites/sprites.h"

namespace {
using namespace anydiva;

// 测试在 Release 下也检查失败，错误中包含造型键或槽位信息。
void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 合成伪角色链、独立槽和错误输入，不依赖已挂载的 ROM。
void Unit() {
  Wardrobe list{{"MIK:001", "A"},
                {"MIK:002", "B"},
                {"RIN:001", "C"},
                {"RIN:051:00", "D"},
                {"RIN:051:03", "E"}};
  Song song;
  for (int slot : {0, 1, 2}) {
    song.cast[slot] = "MIK";
    song.parts[slot][1] = "example";
  }
  song.costumes[0] = 1;
  song.performer_types[1] = song.performer_types[2] = "PSEUDO_SAME";
  song.pseudo_same_ids[2] = 1;
  auto base = ResolveCast(song, list, "");
  Check(base.at(1) == "MIK:002" && base.at(2) == base.at(1),
        "Chained costume inheritance");
  auto changed = ResolveCast(song, list, "rin:51,-,MIK");
  Check(changed.at(0) == "RIN:051:00" && changed.at(1) == changed.at(0) &&
            changed.at(2) == "MIK:001",
        "Print default or independent edit");
  Check(ResolveCast(song, list, "RIN:51:3").at(2) == "RIN:051:03",
        "Chained performer edit");
  for (auto text :
       {"MIK:0", "MIK:3", "RIN:51:33", "RIN:51:", "RIN:51:3a", "RIN::3",
        "MIK,MIK,MIK,MIK", "MIK+", "MIK+X1", "MIK+F", "MIK+H-", "MIK+F-1",
        "MIK+H0", "MIK+N-+N-", "MIK+F-0", "MIK+F12345678901234567890123"}) {
    bool rejected = false;
    try {
      ResolveCast(song, list, text);
    } catch (const std::invalid_argument&) {
      rejected = true;
    }
    Check(rejected, "Unknown outfit accepted");
  }
  song.pseudo_same_ids[1] = 2;
  Check(ResolveCast(song, list, "RIN").at(1) == "MIK:001",
        "Cyclic pseudo reference");
  song.pseudo_same_ids[1] = 0;
  song.cast[1] = "RIN";
  Check(ResolveCast(song, list, "MIK:2").at(1) == "RIN:001",
        "Pseudo copied a different character");
  song.performer_types.clear();
  song.parts.erase(1);
  Check(ResolveCast(song, list, "MIK:1,RIN:51:3").at(2) == "RIN:051:03",
        "Sparse slot numbering");
}

// PV268 的六个原始槽都用 MIK，分别指定不同服装。PV727 的两个伪演员分别跟随不同的源槽。
void LiveSlots(const Rom& rom, const Wardrobe& list) {
  if (auto six = rom.Find(268)) {
    const auto original = ResolveCast(*six, list, "");
    Check(original.size() == 6 && original.at(0) == "MIK:181" &&
              original.at(5) == "MIK:021",
          "PV268 lost distinct default costumes");
    auto edited = ResolveCast(*six, list, "rin:51:3,-,rin:51:32");
    for (auto& [slot, outfit] : edited)
      Check(outfit == (slot == 2 ? "RIN:051:32" : "RIN:051:03"),
            "PV268 repeated cast print");
    Check(ResolveCast(*six, list, "") == original,
          "PV268 edits leaked into ROM song");
  }
  if (auto duet = rom.Find(727)) {
    auto edited = ResolveCast(*duet, list, "RIN:51,LEN:43:32");
    Check(edited.at(0) == "RIN:051:00" && edited.at(2) == edited.at(0) &&
              edited.at(1) == "LEN:043:32" && edited.at(3) == edited.at(1),
          "PV727 pseudo parent mixup");
  }
}

// 官方印花分两段，每张依次对应六位演员。最后两位和 UI 角色排序相反，不能按页号计算。
int ShirtModule(const std::string& key, int print) {
  constexpr std::string_view order[]{"MIK", "RIN", "LEN", "LUK", "KAI", "MEI"};
  auto actor = std::find(std::begin(order), std::end(order), key.substr(0, 3));
  Check(actor != std::end(order), "Unexpected shirt owner " + key);
  return (print < 27 ? 432 + print * 6 : 625 + (print - 27) * 6) +
         int(actor - std::begin(order));
}

// 用同一演出连续更换印花和衣服。核对已提交网格实际使用的原始 BODY 像素，防止沿用上一套的贴图。
void LiveShirts(const Rom& rom, const Wardrobe& list) {
  auto source = rom.Find(45);
  Check(source && source->Choose(), "Missing PV045 for Live print check");
  auto song = source->ForChart(*source->Choose());
  auto timeline = ChartTimeline::Load(source->Choose()->path);
  auto actors = std::make_unique<Actors>(rom, song, timeline, "RIN:051:00");
  for (auto key : {"RIN:051:03", "RIN:051:32", "KAI:045:32"}) {
    auto change =
        actors->PrepareCast(rom, song, ResolveCast(song, list, key), 10, true);
    actors = std::move(change).Commit();
    actors->Sample(10);
    const auto& scene = actors->scene;
    auto image = ShirtImage(rom.root, ResolveCostume(rom, key).shirt);
    std::set<int> hits;
    for (const auto& batch : scene.batches) {
      if (batch.transforms.empty() || batch.is_prop)
        continue;
      for (int index : {batch.image, batch.material.second_image})
        if (index >= 0 && scene.images.at(index).rgba == image.rgba)
          hits.insert(index);
    }
    Check(!image.rgba.empty() && hits.size() == 1,
          std::string("Wrong live shirt texture ") + key);
  }
}

// 以角色部件表的实际槽和网格 UID 检查独立选择，防止菜单 ID 被当成模型编号。
void CheckEquipment(const Rom& rom, const Wardrobe& list) {
  using enum CostumeSlot;
  std::set<int> hair, accessories;
  int combinations = 0;
  for (auto role :
       {"MIK", "RIN", "LEN", "LUK", "MEI", "KAI", "NER", "HAK", "SAK", "TET"}) {
    auto base = OutfitKey(role, 1);
    for (auto slot : {kHair, kHead, kFace, kNeck, kBack}) {
      const auto options = CostumeOptions(list, base, slot);
      std::set<int> ids;
      for (const auto& item : options) {
        Check(!item.name.empty() && ids.insert(item.id).second,
              "Invalid item in " + base);
        (slot == kHair ? hair : accessories).insert(item.id);
        auto key = SetCostumeOption(list, base, slot, item.id);
        Check(CostumeSelection(key, slot) == item.id &&
                  OutfitBase(key) == base &&
                  ValidateEquipment(list, key) == key,
              "Item did not round-trip " + key);
        auto look = ResolveCostume(rom, key);
        int seen = 0;
        for (const auto& part : look.parts) {
          if (part.slot != int(slot))
            continue;
          ++seen;
          Check(!part.objects.empty(), "Item missing objects " + key);
          for (const auto& uid : part.objects)
            Check(rom.Owner(uid) || !part.sets.empty(),
                  "Missing equipment object " + uid);
        }
        Check(seen == 1,
              "Equipment replacement duplicated or lost a slot " + key);
        ++combinations;
      }
    }
  }
  std::cout << hair.size() << " hairstyles, " << accessories.size()
            << " accessories, " << combinations << " actor/item bindings\n";
  Check(hair.size() == 387 && accessories.size() == 204 && combinations == 2427,
        "Missing Steam equipment, including DLC");
  // 南瓜头 7 cm 与京剧面具 5 cm 不能累加。逐个卸下后立即回退到剩余装备。
  const auto both = SetCostumeOption(list, "MIK:001+F25", kHead, 193);
  const auto mask = SetCostumeOption(list, both, kHead, -2);
  const auto bare = SetCostumeOption(list, mask, kFace, -2);
  Check(ResolveCostume(rom, both).face_depth == .07f &&
            ResolveCostume(rom, mask).face_depth == .05f &&
            ResolveCostume(rom, bare).face_depth == 0 &&
            ResolveCostume(rom, "MIK:065").face_depth == .05f &&
            ResolveCostume(rom, "KAI:020").face_depth == .05f,
        "Incorrect face occlusion offset after equipment change");
  const std::string full = "MIK:001+H528+T120+F0+N124+B131";
  const auto selected = ResolveCostume(rom, full);
  auto object = [](const Costume& look, CostumeSlot slot) -> std::string {
    for (const auto& part : look.parts)
      if (part.slot == int(slot))
        return part.objects.at(0);
    return {};
  };
  Check(object(selected, kHair).starts_with("MIKITM531_") &&
            object(selected, kHead).starts_with("CMNITM1228_") &&
            object(selected, kFace).starts_with("CMNITM1001_") &&
            object(selected, kNeck).starts_with("CMNITM1419_") &&
            object(selected, kBack).starts_with("CMNITM1627_"),
        "Customization ID confused with object number");
  Check(CostumeModule(rom, full) == CostumeModule(rom, "MIK:001") &&
            CostumeModule(list, full) == CostumeModule(rom, "MIK:001") &&
            CostumeModule(list, "MIK:999") == -1 &&
            SetCostumeOption(rom, full, kHair, -1) ==
                "MIK:001+T120+F0+N124+B131" &&
            ReplaceOutfitBase(full, "MIK:002") ==
                "MIK:002+H528+T120+F0+N124+B131" &&
            ReplaceOutfitBase(full, "RIN:001") == "RIN:001",
        "Module or independent equipment lost on change");
  auto without = SetCostumeOption(rom, "RIN:001", kHead, -2);
  Check(
      object(ResolveCostume(rom, "RIN:001"), kHead).starts_with("RINITM701_") &&
          object(ResolveCostume(rom, without), kHead).empty() &&
          SetCostumeOption(rom, without, kHead, -1) == "RIN:001",
      "Removing a built-in part confused with restoring it");
  auto shirt = SetCostumeOption(rom, "RIN:051:32", kFace, 0);
  Check(ResolveCostume(rom, shirt).shirt == 32 &&
            CostumeSelection(shirt, kHair) == -1,
        "Accessory changed shirt print or hair");
  const auto* song = rom.Find(268);
  Check(song &&
            ResolveCast(*song, list, "mik:1+B131+T120+H528+N124+F000").at(1) ==
                full,
        "Equipment normalization or pseudo performer inheritance");
  for (auto bad : {"RIN:001+H528", "MIK+F120", "MIK+B99999", "MIK+H528+H501"}) {
    bool rejected = false;
    try {
      ResolveCast(*song, list, bad);
    } catch (const std::invalid_argument&) {
      rejected = true;
    }
    Check(rejected, std::string("Invalid equipment accepted: ") + bad);
  }
}

// 直接核验装备槽、模型库、纹理、印花 ID 和原始阵容，避免缩略图可选但实际加载失败。
void Integration(const Rom& rom) {
  auto list = LoadWardrobe({}, rom.root);
  Check(!list.empty(), "Empty character list");
  std::set<std::string> seen;
  std::set<int> shirt_ids;
  int parts = 0, swaps = 0, prints = 0;
  for (auto& [key, label] : list) {
    Check(!label.empty() && seen.emplace(key).second,
          "Missing or duplicate " + key);
    auto outfit = ResolveCostume(rom, key);
    Check(!outfit.parts.empty() && outfit.parts[0].slot == 24,
          "Missing head " + key);
    if (outfit.shirt >= 0) {
      ++prints;
      Check(outfit.shirt <= 32 && outfit.shirt_texture != UINT32_MAX,
            "Incorrect shirt " + key);
      auto module = CostumeModule(rom, key);
      Check(module == ShirtModule(key, outfit.shirt) &&
                shirt_ids.insert(module).second,
            "Incorrect or duplicate print module " + key);
    }
    for (auto& part : outfit.parts) {
      ++parts;
      swaps += int(part.swaps.size());
      Check(part.slot >= 0 && part.slot <= 24, "Invalid equipment slot " + key);
      for (auto& set : part.sets) {
        std::string name = set;
        for (char& ch : name)
          if (ch >= 'A' && ch <= 'Z')
            ch += 32;
        auto entry = rom.FindObjectSet(set);
        auto file =
            rom.Local("objset/" + (entry ? entry->archive : name + ".farc"));
        Check(std::filesystem::is_regular_file(file),
              "Missing costume bank " + set);
      }
      for (auto& uid : part.objects)
        Check(uid != "NULL" && (rom.Owner(uid) || !part.sets.empty()),
              "Missing object " + uid);
    }
  }
  for (auto& song : rom.songs)
    if (!song.MusicOnly())
      Check(!ResolveCast(song, list, "").empty(), "Missing cast");
  if (list.size() == 600) {
    Check(prints == 198, "Incomplete Steam shirt catalog");
    CheckEquipment(rom, list);
    LiveShirts(rom, list);
  }
  LiveSlots(rom, list);
  std::cout << list.size() << " outfits, " << parts << " parts, " << swaps
            << " texture swaps, " << prints << " shirt prints\n";
}
}  // namespace

// 无参数只执行解析单测。指定 ROM 时增加全库覆盖。
int main(int argc, char** argv) {
  try {
    Unit();
    if (argc > 1)
      Integration(Rom::Open(argv[1]));
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
