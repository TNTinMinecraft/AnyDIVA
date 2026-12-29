#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

#include "actors/assets.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using Center = std::array<float, 3>;

// Release 构建仍须检查每项。ROM 不全时明确报告缺失的样本。
void Require(bool condition, const std::string& message) {
  if (!condition)
    throw std::runtime_error(message);
}

// 按正常入口装载谱面与服装。只使用 CPU 资源，不需要图形、音频或原版抓帧文件。
Actors Load(const Rom& rom, int id) {
  const auto* source = rom.Find(id);
  Require(source && source->Choose(), "Missing PV " + std::to_string(id));
  const auto& chart = *source->Choose();
  return Actors(rom, source->ForChart(chart), ChartTimeline::Load(chart.path),
                "");
}

// 容差为 0.1 mm，足够覆盖浮点骨骼变换和历史时刻拟合的舍入误差。
void ExpectCenter(const Actors& actors, Center expected) {
  const auto& centers = actors.scene.shadow_centers;
  Require(centers.size() == 1,
          "Stage props must not expand the character shadow projector");
  for (size_t i = 0; i < expected.size(); ++i)
    Require(std::abs(centers.front()[i] - expected[i]) < .0001f,
            "Shadow center mismatch");
}

// 原版 cb2[45] 保存达到稳定阈值时的中心。这里检查该中心对应的腰骨时刻，
// 同时确认角色采样没有把渲染端的历史钳制带入直接跳转。
void WaistAndCasters(const Rom& rom) {
  auto actors = Load(rom, 219);
  const Center stairs{-1.0690391f, -10.3493805f, 13.465552f};
  actors.Sample(70.4394416667);
  ExpectCenter(actors, stairs);
  actors.Sample(74.407983);
  Require(
      actors.scene.shadow_centers.size() == 1 &&
          std::abs(actors.scene.shadow_centers.front()[0] - stairs[0]) > .02f,
      "The waist anchor must follow the current sample");
  // 16353 主通道为 30 个角色批次和 19 个舞台层级批次。投影通道只有角色。
  size_t body = 0, props = 0;
  for (const auto& batch : actors.scene.batches) {
    if (batch.transforms.empty())
      continue;
    Require(batch.cast_shadow != batch.is_prop,
            "Unexpected actor or stage shadow in PV219");
    if (batch.is_prop)
      ++props;
    else
      ++body;
  }
  Require(body == 30 && props == 19,
          "PV219 caster set differs from capture 16353");
  actors.Sample(78.7354166667);
  ExpectCenter(actors, {-.87520033f, -10.376602f, 13.413942f});
  actors.Sample(70.4394416667);
  ExpectCenter(actors, stairs);
}

// 同一蛇形网格由多个独立层级驱动，缺省段与显式 shadow=1 段交替出现。
// 比较最终绘制批次，防止仅解码标志、未传入提交阶段或回跳沿用旧值。
void IndependentHierarchy(const Rom& rom) {
  auto actors = Load(rom, 223);
  auto check = [&](double time, bool casts, size_t count) {
    actors.Sample(time);
    size_t visible = 0;
    for (const auto& batch : actors.scene.batches) {
      if (!batch.is_prop || batch.transforms.empty())
        continue;
      Require(batch.cast_shadow == casts,
              "Wrong A3DA hierarchy shadow at " + std::to_string(time));
      ++visible;
    }
    Require(visible == count, "Unexpected PV223 visible hierarchy count");
  };
  check(34, false, 5);
  check(62, true, 8);
  check(10, false, 0);
  check(34, false, 5);
}

// 佩戴物和演员绑定的乐器仍继承人物投射开关，不能套用独立场景层级的默认值。
void HeldItems(const Rom& rom) {
  auto actors = Load(rom, 45);
  actors.Sample(10);
  size_t wrists = 0, instruments = 0;
  for (const auto& batch : actors.scene.batches) {
    if (!batch.is_prop || batch.transforms.empty())
      continue;
    Require(batch.cast_shadow, "Held item lost actor shadow");
    if (batch.name == "HNDITM")
      ++wrists;
    if (batch.name == "ITMPV")
      ++instruments;
  }
  Require(wrists && instruments, "Missing wrist or instrument sample");
}
}  // namespace

// 与其他原始资源测试共用一个 ROM 根目录参数。
int main(int argc, char** argv) try {
  Require(argc == 2, "Expected ROM path");
  auto rom = Rom::Open(argv[1]);
  WaistAndCasters(rom);
  IndependentHierarchy(rom);
  HeldItems(rom);
  std::cout
      << "Actor shadow anchors, hierarchy flags, seek and held items passed\n";
  return 0;
} catch (const std::exception& ex) {
  std::cerr << ex.what() << '\n';
  return 1;
}
