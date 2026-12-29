#include "actors/ageage.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

#include "actors/assets.h"
#include "actors/model.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

// 为合成脚本与 ROM 路径共用失败原因，便于 CTest 定位断言。
void Check(bool value, const char* message) {
  if (!value)
    throw std::runtime_error(message);
}

// 按小端写 DSC 字，保留原始指令顺序。分支参数与真实加载器相同。
ChartTimeline Timeline(std::span<const std::int32_t> words, int branch = 1) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint32_t>(word) >> shift);
  return ChartTimeline::Project(DscScript::Decode(bytes), branch);
}

// 105 的演员号不覆盖当前 EDIT 角色。p4 为零仍需预热，p6、p7 无修改作用。
void Commands() {
  const std::int32_t words[]{
      0x16030121, 1,      0,   25, 37,  0,  105,  1,  2,     0,  -1,  -1, 1,
      0,          0,      44,  0,  105, 0,  1,    1,  15000, 0,  -1,  -1, -1,
      1,          100000, 65,  1,  105, 0,  0,    -1, 1000,  -1, 1,   -1, -1,
      65,         2,      105, 0,  2,   -1, 2500, -1, 0,     -1, -1,  65, 0,
      1,          200000, 57,  0,  31,  1,  57,   0,  19,    0,  70,  0,  10000,
      100,        105,    6,   1,  1,   -1, -1,   -1, -1,    -1, 105, 0,  3,
      1,          -1,     -1,  -1, -1,  -1, 0};
  const auto normal = Timeline(words);
  const auto a = AgeAgeCues(normal, 0), b = AgeAgeCues(normal, 1),
             c = AgeAgeCues(Timeline(words, 2), 0);
  Check(a.size() == 5 && b.size() == 1 && c.size() == 5 &&
            AgeAgeCues(normal, -1).empty() && AgeAgeCues(normal, 6).empty(),
        "AGEAGE_CTRL routing");
  Check(a[0].visible == false && b[0].channel == 2 && b[0].opaque == false &&
            b[0].visible == true,
        "AGEAGE_CTRL selected the wrong actor");
  Check(a[1].channel == 1 && a[1].opaque == true && a[1].prewarm &&
            !a[1].visible && a[1].drift && std::abs(*a[1].drift - 15.f) < 1e-5f,
        "AGEAGE_CTRL parameter semantics");
  Check(a[2].time == 1 && a[2].channel == 0 && a[2].visible == true &&
            c[2].channel == 2 && c[2].visible == false && c[2].drift == 2.5f,
        "AGEAGE_CTRL branch or scale");
  Check(a[3].prewarm && a[3].visible == true && a[4].step &&
            std::abs(*a[4].step - .1f) < 1e-6f,
        "AGEAGE_CTRL whole costume or OSAGE_STEP");
  const auto n = normal.routed.size();
  Check(!normal.routed[n - 2] && !normal.routed[n - 3],
        "AGEAGE_CTRL unknown actor or channel");
}

// 保留位置与 UV。重复定位既要恢复发片位置，也要恢复原始渐隐贴图的采样位置。
using Snapshot = std::vector<std::array<float, 5>>;

Snapshot TakeSnapshot(const StageScene& scene, int expected, bool opaque) {
  Snapshot vertices;
  int count = 0;
  for (const auto& batch : scene.batches) {
    if (batch.name != "effmodulemik149_crosshair_01")
      continue;
    ++count;
    Check(!batch.is_prop && batch.image >= 0 && batch.material.shader == "HAIR",
          "AGEAGE_CTRL did not retain the original HAIR material");
    if (batch.transforms.empty())
      continue;
    Check(batch.transparent != opaque && !batch.vertices.empty(),
          "AGEAGE_CTRL material override");
    for (const auto& v : batch.vertices) {
      Check(std::isfinite(v.x + v.y + v.z + v.u + v.v),
            "AGEAGE_CTRL non-finite mesh");
      vertices.push_back({v.x, v.y, v.z, v.u, v.v});
    }
  }
  Check(count == expected, "AGEAGE_CTRL unexpected mesh count");
  return vertices;
}

// 用真实 OBJ 的逆绑定矩阵配合静态尾骨，隔离两侧开关、预热、冻结与跳转。
void Geometry(const Rom& rom, const Song& song, const ChartTimeline& original) {
  const std::int32_t words[]{
      0x16030121, 1,      0,      25,  105,    0,  0,  0,  -1,   1,  1,  -1,
      -1,         1,      100000, 105, 0,      1,  -1, -1, -1,   0,  -1, -1,
      1,          200000, 105,    0,   0,      1,  -1, -1, 1,    -1, -1, 70,
      0,          0,      0,      1,   300000, 70, 0,  0,  1000, 0};
  auto tl = Timeline(words);
  StageScene scene;
  ModelLoader loader(rom, scene);
  MotionPlayer motion(rom, song, original, 0, "MIK");
  rig::Physics physics;
  auto parts = loader.Outfit("MIK:149", motion, physics);
  const auto body = parts.size();
  AgeAgeEffect effect;
  effect.Bind(loader, scene, parts, tl, 0);
  Check(effect.CostumeCount() == body && parts.size() == body + 20,
        "MIKITM649 did not bind both tails");
  rig::PhysicsFrame pose;
  pose.skin["j_tail_l_006_wj"] = rig::Identity();
  pose.skin["j_tail_r_006_wj"] = rig::Identity();
  effect.Sample(scene, parts, pose, 0, 1);
  const auto warm = TakeSnapshot(scene, 20, false);
  Check(!warm.empty(), "AGEAGE_CTRL failed to prewarm");
  effect.Sample(scene, parts, pose, 1, 1);
  auto side_visible = [&](int side) {
    auto side_parts = std::span(parts).subspan(body + side * 10, 10);
    return std::any_of(side_parts.begin(), side_parts.end(),
                       [&](const auto& part) {
                         return !scene.batches[part.batch].transforms.empty();
                       });
  };
  Check(!side_visible(0) && side_visible(1), "AGEAGE_CTRL channel isolation");
  effect.Sample(scene, parts, pose, 2, 1);
  auto frozen = TakeSnapshot(scene, 20, true);
  effect.Sample(scene, parts, pose, 2.9, 1);
  Check(!frozen.empty() && frozen == TakeSnapshot(scene, 20, true),
        "AGEAGE_CTRL frozen phase");
  effect.Sample(scene, parts, pose, 3.1, 1);
  Check(frozen != TakeSnapshot(scene, 20, true), "AGEAGE_CTRL did not resume");
  effect.Sample(scene, parts, pose, 0, 1);
  Check(TakeSnapshot(scene, 20, false) == warm,
        "AGEAGE_CTRL random seek or accumulating UV");
  effect.Sample(scene, parts, pose, 0, .05f);
  Check(TakeSnapshot(scene, 20, false).empty(), "AGEAGE_CTRL alpha threshold");
  pose.skin.erase("j_tail_l_006_wj");
  effect.Sample(scene, parts, pose, 0, 1);
  Check(!side_visible(0) && side_visible(1),
        "AGEAGE_CTRL used a stale tail transform");
}

// PV249 默认造型使用 MIKITM649。穿普通造型时不得遗留网格，撤销预览后恢复相同的物理解算帧。
void Live(const Rom& rom, const Song& song, const ChartTimeline& tl) {
  Actors actors(rom, song, tl, "MIK:149");
  actors.Sample(10);
  const auto original = TakeSnapshot(actors.scene, 20, true);
  Check(!original.empty(), "PV249 no visible AGEAGE_CTRL geometry");
  auto change = actors.PrepareCast(rom, song, {{0, "MIK:001"}}, 10);
  auto inverse = change.Reuse().Reverse(change.Additions());
  auto plain = std::move(change).Commit();
  plain->Sample(10);
  Check(TakeSnapshot(plain->scene, 0, false).empty(),
        "PV249 hair leaked into another costume");
  actors.Retain(*plain, inverse);
  actors.Sample(10);
  Check(TakeSnapshot(actors.scene, 20, true) == original,
        "PV249 Live rollback changed hair");
}

// 更换首位使第二位的批次编号整体移动。核对原地保留的顶点存储和反向回滚，两者都要继续出图。
void Remap(const Rom& rom) {
  const auto* song = rom.Find(41);
  Check(song && song->Choose(), "Missing PV041 fixture");
  const auto tl = ChartTimeline::Load(song->Choose()->path);
  Actors actors(rom, *song, tl, "MIK:001,MIK:149");
  actors.Sample(16);
  const auto original = TakeSnapshot(actors.scene, 20, false);
  Check(!original.empty(), "PV041 no AGEAGE_CTRL geometry on second performer");
  auto change =
      actors.PrepareCast(rom, *song, {{0, "RIN:003"}, {1, "MIK:149"}}, 16);
  auto plan = change.Reuse();
  auto inverse = plan.Reverse(change.Additions());
  Check(plan.slots == 2, "PV041 wrong retained slot");
  std::vector<std::pair<std::size_t, const SceneVertex*>> retained;
  for (std::size_t i = 0; i < actors.scene.batches.size(); ++i) {
    const auto& batch = actors.scene.batches[i];
    if (batch.name != "effmodulemik149_crosshair_01")
      continue;
    const auto dst = plan.batches.at(i);
    Check(dst != i && dst != SIZE_MAX, "PV041 hair batch did not move");
    retained.emplace_back(dst, batch.vertices.data());
  }
  auto edited = std::move(change).Commit();
  edited->Sample(16);
  for (auto [i, address] : retained)
    Check(edited->scene.batches.at(i).vertices.data() == address,
          "PV041 hair vertex stream rebuilt");
  Check(TakeSnapshot(edited->scene, 20, false) == original,
        "PV041 second performer mesh changed");
  edited->Sample(16.3);
  Check(TakeSnapshot(edited->scene, 20, false) != original,
        "PV041 remapped hair froze");
  actors.Retain(*edited, inverse);
  actors.Sample(16);
  Check(TakeSnapshot(actors.scene, 20, false) == original,
        "PV041 inverse remap or rewind mismatch");
}
}  // namespace

// 无参数仅执行内存中的分支测试。ROM 参数启用真实模型与 Live 资源转移检查，不创建窗口。
int main(int argc, char** argv) try {
  Commands();
  if (argc > 1) {
    const auto rom = Rom::Open(argv[1]);
    const auto* song = rom.Find(249);
    Check(song && song->Choose(), "Missing PV249 fixture");
    auto tl = ChartTimeline::Load(song->Choose()->path);
    Geometry(rom, *song, tl);
    Live(rom, *song, tl);
    Remap(rom);
  }
  std::cout << "AGEAGE_CTRL passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
