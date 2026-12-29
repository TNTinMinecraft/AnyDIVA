#include <algorithm>
#include <iostream>
#include <stdexcept>

#include "actors/costume.h"
#include "actors/costume_swaps.h"
#include "actors/model.h"
#include "animation/motion.h"
#include "physics/physics.h"
#include "resources/dsc.h"
#include "resources/object_set.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using namespace anydiva::costume_swaps;

// Release 也检查错误，不允许在测试关闭断言后误报成功。
void Require(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 模拟同一个追加部件中存在同族替换、缺键或相互矛盾的键。
void CheckNames() {
  Names names;
  for (const std::string prefix : {"A", "B", "C"})
    for (const std::string suffix : {"_EYE_LEFT", "_EYE_RIGHT", "_EYE_S",
                                     "_FACE", "_BODY", "_MAIN", "_MAIN_N"})
      names.emplace(prefix + suffix, names.size() + 1);

  std::vector<Pair> row{{"A_EYE_LEFT", "B_EYE_L"},
                        {"A_EYE_RIGHT", "B_EYE_R"},
                        {"A_EYE_S", "B_EYE_S"},
                        {"A_FACE", "B_FACE"}};
  Require(Candidate(row[0], row, names) == Pair{"A_EYE_LEFT", "B_EYE_LEFT"},
          "Left color name");
  Require(!Candidate(row[2], row, names), "Exact keys always win");
  row.emplace_back("C_EYE_LEFT", "B_EYE_LEFT");
  Require(!Candidate(row[0], row, names), "Occupied color target");
  names.emplace("B_EYE_R", 1000);
  Require(!Candidate(row[1], row, names), "Exact abbreviation must not change");

  row = {{"A1_EYE_S", "B_EYE_S"},
         {"A_EYE_LEFT", "B_EYE_LEFT"},
         {"A_EYE_RIGHT", "B_EYE_RIGHT"}};
  Require(Candidate(row[0], row, names) == Pair{"A_EYE_S", "B_EYE_S"},
          "Both eyes confirm shared source");
  row[0].first = "C1_EYE_S";
  Require(!Candidate(row[0], row, names), "Different source namespace");
  row[0].first = "A1_EYE_S";
  row[2].first = "C_EYE_RIGHT";
  Require(!Candidate(row[0], row, names), "Different source per eye");
  row = {{"A_SKIN", "B_SKIN"}, {"A_MAIN", "B_MAIN"}, {"A_MAIN_N", "B_MAIN_N"}};
  Require(Candidate(row[0], row, names) == Pair{"A_BODY", "B_BODY"},
          "Body pair");
  row.pop_back();
  Require(!Candidate(row[0], row, names), "One companion is insufficient");
  Require(!Candidate({"A_HAIRFRONT_N", "B_HAIRFRONT_N"}, row, names),
          "Do not infer shared hair normals");
}

// 名称只用于找候选，最终还要有同类、同槽、左右一致、尺寸相同的材质证据。
void CheckUsage() {
  Usage a{256, 256, {}}, b = a;
  a.Add("EYEBALL", "eyes_l_CH", 3, 3);
  b.Add("EYEBALL", "eye_l_CH", 3, 3);
  Require(!a.Matches(b, "A_EYE_S"), "One eye cannot prove the specular pair");
  a.Add("EYEBALL", "eyes_r_CH", 3, 3);
  b.Add("EYEBALL", "eye_r_CH", 3, 3);
  Require(a.Matches(b, "A_EYE_S"), "Complete shared specular pair");
  a.Add("EYEBALL", "eyes_l_CH", 0, 1);
  Require(!a.Matches(b, "A_EYE_S"), "Do not replace multi-use IDs");

  a = b = Usage{1024, 1024, {}};
  a.Add("SKIN", "Body_C", 0, 1);
  b.Add("SKIN", "Body_C", 0, 1);
  Require(a.Matches(b, "A_BODY"), "Identical skin material");
  b.width = 512;
  Require(!a.Matches(b, "A_BODY"), "Unequal image size");
  b.width = 1024;
  b.Add("SKIN", "Body_other", 0, 1);
  Require(!a.Matches(b, "A_BODY"), "Unrelated skin material");
}

// 数字索引不能直接当序号，重复 ID 或表被截断都不能触发名字兼容。
void CheckIndices() {
  std::vector<std::uint8_t> obj(48);
  const auto word = [&](int at, std::uint32_t n) {
    for (int k = 0; k < 4; ++k)
      obj[at + k] = std::uint8_t(n >> (8 * k));
  };
  word(0, 0x05062500);
  word(4, 3);
  word(24, 36);
  word(36, 7);
  word(40, 0);
  word(44, 103);
  Require(UniqueObjectIndex(obj, 0) == 1, "Zero object ID");
  Require(UniqueObjectIndex(obj, 103) == 2, "Unordered object IDs");
  Require(!UniqueObjectIndex(obj, 1), "Object index is not an ID");
  word(44, 7);
  Require(!UniqueObjectIndex(obj, 7), "Duplicate ID");
  obj.pop_back();
  Require(!UniqueObjectIndex(obj, 0), "Truncated object IDs");
  word(24, UINT32_MAX);
  Require(!UniqueObjectIndex(obj, 0), "Invalid object ID offset");
}

// 同库数字索引与装配各验证一次。模型必须用 OBJ 真名完成蒙皮和服装槽分配。
void CheckMeshAliases(const Rom& rom) {
  const auto* song = rom.Find(832);
  Require(song && song->Choose(), "Missing actor fixture");
  const auto tl = ChartTimeline::Load(song->Choose()->path);
  // 同一个零网格头部占位由三个不同的一体式模块共用，身体仍应有可绘制批次。
  for (const std::string key : {"MIK:9886", "MIK:9924", "MIK:9890"}) {
    StageScene scene;
    ModelLoader loader(rom, scene);
    MotionPlayer motion(rom, *song, tl, 0, key.substr(0, 3));
    rig::Physics physics;
    const auto parts = loader.Outfit(key, motion, physics, nullptr, {});
    Require(!parts.empty() && !scene.batches.empty(), "Empty module " + key);
  }
  int aliases = 0;
  for (const std::string key :
       {"MIK:10026", "MEI:9771", "SAK:9709", "LUK:10455", "LUK:10459"}) {
    auto costume = ResolveCostume(rom, key);
    for (const auto& part : costume.parts) {
      for (const auto& uid : part.objects) {
        const auto* owner = rom.Owner(uid);
        if (!owner)
          continue;
        object::ObjectFiles bank(BankPath(rom, owner->name));
        const auto names = bank.Names();
        if (std::find(names.begin(), names.end(), object::Lower(uid)) !=
            names.end())
          continue;
        const auto id = rom.ObjectId(uid);
        Require(part.from_extension && id && UniqueObjectIndex(bank.obj, *id),
                "Missing numeric binding for " + uid);
        ++aliases;
      }
    }
    StageScene scene;
    ModelLoader loader(rom, scene);
    MotionPlayer motion(rom, *song, tl, 0, key.substr(0, 3));
    rig::Physics physics;
    const auto parts = loader.Outfit(costume, motion, physics, nullptr, {});
    Require(!parts.empty(), "Empty model " + key);
    const auto retained = std::count_if(
        scene.warnings.begin(), scene.warnings.end(), [](const auto& warning) {
          return warning.starts_with("Missing mod texture ");
        });
    Require(retained == (key == "LUK:10455"   ? 8
                         : key == "LUK:10459" ? 4
                                              : 0),
            "Unexpected missing texture count " + key);
  }
  Require(aliases == 10, "Expected 10 distinct numeric bindings");
}

// 在配套的本机数据模组上验证最终装配的 ID，而非仅检查数据库名称。
void CheckInstalled(const Rom& rom) {
  const auto list = CostumeList(rom.root);
  Require(!list.empty(), "No loaded costume catalog");
  auto has_swap = [&](const char* key, std::uint32_t from, std::uint32_t to) {
    const auto costume = ResolveCostume(rom, key);
    for (const auto& part : costume.parts)
      if (std::find(part.swaps.begin(), part.swaps.end(),
                    std::pair{from, to}) != part.swaps.end())
        return;
    throw std::runtime_error("Unresolved texture " + std::to_string(from) +
                             " in " + key);
  };
  has_swap("LUK:9775", 21460, 85506);
  has_swap("LUK:9775", 21461, 85507);
  has_swap("TET:9711", 31788, 87694);
  has_swap("LEN:9745", 84749, 84456);
  CheckMeshAliases(rom);
  for (const auto* key : {"MIK:10491", "RIN:10451", "SAK:10451"}) {
    const auto costume = ResolveCostume(rom, key);
    for (const auto& part : costume.parts)
      if (part.slot == 24 && part.objects.empty())
        Require(part.sets.empty() && part.swaps.empty(),
                std::string("Optional head bank still required in ") + key);
  }
}
}  // namespace

// 不带参数运行合成测试，传入已安装试验模组的游戏根目录时再核对实物。
int main(int argc, char** argv) {
  try {
    CheckNames();
    CheckUsage();
    CheckIndices();
    if (argc > 1)
      CheckInstalled(Rom::Open(argv[1]));
    std::cout << "Costume swap evidence passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
