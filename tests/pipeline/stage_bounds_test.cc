#include "pipeline/stage_bounds.h"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace anydiva;
using pipeline_detail::StageBounds;
constexpr SceneMatrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

/// 即使发布构建关闭 assert，也必须捕获误剔除。
void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

/// 覆盖四个侧面、贴边误差、非均匀负缩放，以及跨越 w=0 的三角形。
void CheckPlanes(const StageBounds& box) {
  for (int axis : {0, 1})
    for (float sign : {1.f, -1.f}) {
      auto m = kIdentity;
      m[12 + axis] = sign * 1.50001f;
      Require(!box.Outside(m.data()), "edge tolerance");
      m[12 + axis] = sign * 1.51f;
      Require(box.Outside(m.data()), "side plane");
      m[axis * 5] = -2.f;
      Require(!box.Outside(m.data()), "negative scale");
    }
  auto m = kIdentity;
  m[14] = -1000.f;
  Require(!box.Outside(m.data()), "independent of depth convention");
  m[11] = 1.f;
  m[15] = 0.f;
  Require(!box.Outside(m.data()), "crossing w=0");
  m[15] = -3.f;
  Require(box.Outside(m.data()), "fully behind eye");
}

/// 只统计本批引用的顶点。无效数据和会发生形变的批次必须继续提交。
void CheckBatches() {
  SceneBatch batch;
  batch.vertices = {{-.5f, -.5f, -.5f},
                    {.5f, -.5f, .5f},
                    {.5f, .5f, -.5f},
                    {900.f, 0.f, 0.f}};
  batch.indices = {0, 1, 2};
  StageBounds box;
  box.Init(batch);
  Require(box.valid && box.extent[0] == .5f, "shared vertices");
  CheckPlanes(box);
  batch.reflection_only = true;
  box.Init(batch);
  Require(!box.valid, "mirror proxy");
  batch.reflection_only = false;
  batch.vertex_revision = 1;
  box.Init(batch);
  Require(!box.valid, "dynamic mesh");
  batch.vertex_revision = 0;
  batch.indices[1] = 10;
  box.Init(batch);
  Require(!box.valid, "invalid index");
  batch.indices[1] = 1;
  batch.vertices[1].x = std::numeric_limits<float>::quiet_NaN();
  box.Init(batch);
  Require(!box.valid, "non-finite vertex");
}

/// 覆盖实例前后穿插、镜头反向、形变后的深度、坏数据与相同深度的稳定顺序。
void CheckBlendOrder() {
  using namespace pipeline_detail;
  SceneBatch batch;
  batch.vertices = {{0, 0, -3}, {0, 0, -1}, {0, 0, -90}};
  batch.indices = {1, 0, 1};
  BlendVertices refs;
  refs.Init(batch);
  batch.indices.clear();
  const auto box = refs.Measure(batch.vertices, {});
  const auto center = box.center;
  Require(center[2] == -2 && box.extent[2] == 1, "blend indexed center");
  auto near_model = kIdentity;
  near_model[14] = 1;
  auto reverse = kIdentity;
  reverse[0] = reverse[10] = -1;
  reverse[14] = -4;
  const float far_z = BlendDepth(kIdentity.data(), kIdentity, center);
  const float near_z = BlendDepth(kIdentity.data(), near_model, center);
  Require(far_z == 2 && near_z == 1 &&
              BlendDepth(reverse.data(), near_model, center) >
                  BlendDepth(reverse.data(), kIdentity, center),
          "blend camera direction");
  batch.vertices[1].z = -7;
  Require(refs.Measure(batch.vertices, {}).center[2] == -5,
          "blend moving vertices");
  batch.additive = true;
  const StageBounds light{center, {0, 0, .5f}, true};
  Require(BlendOrder::ForInstance(kIdentity.data(), kIdentity, light, true,
                                  batch, 0)
                  .depth == 1.5f,
          "actor additive front");
  batch.additive = false;
  Require(BlendDepth(kIdentity.data(), kIdentity, {0, 0, 1}, {0, 0, 10}) == 9,
          "eye inside shell");
  batch.indices = {1, 0, 1, 2};
  batch.transparent = false;
  refs.Init(batch, true);
  batch.indices.clear();
  batch.transparent = true;
  batch.vertices[2].z = -1;
  Require(refs.Measure(batch.vertices, {}).center[2] == -4,
          "fade after dropping indices");
  batch.vertices.clear();
  Require(refs.Measure(batch.vertices, box).center == center,
          "invalid dynamic mesh");
  near_model[14] = std::numeric_limits<float>::quiet_NaN();
  const float invalid = BlendDepth(kIdentity.data(), near_model, center);
  std::array<BlendOrder, 4> order{
      {{near_z, 0}, {far_z, 2}, {far_z, 1}, {invalid, 3}}};
  std::sort(order.begin(), order.end());
  Require(order[0].index == 3 && order[1].index == 1 && order[2].index == 2 &&
              order[3].index == 0,
          "blend stable back to front");
}

/// 同一 DSC 透明度桶内，前两列保序，只有混合列按远近排。更高的桶先于全部三列。
void CheckFadeOrder() {
  using pipeline_detail::BlendOrder;
  using Source = BlendOrder::Source;
  for (int mode : {0, 1, 2}) {
    const auto layer = [mode](size_t id, float z, float alpha, bool cutout,
                              bool blend) {
      SceneBatch batch;
      batch.additive = blend;
      batch.alpha_order = AlphaOrder::ForBatch(alpha, mode, cutout, blend);
      Require(BlendOrder::SortSource(true, batch) ==
                  (blend ? Source::kVertices : Source::kSubmission),
              "unnecessary vertex scan or missing depth sort");
      // 近处网格跨过眼平面，远处网格使用加色混合。两者都按中心视深排序。
      const StageBounds box{{0, 0, z}, {0, 0, z == -2 ? 12.f : .5f}, true};
      const auto key = BlendOrder::ForInstance(kIdentity.data(), kIdentity, box,
                                               true, batch, id);
      Require(!blend || key.depth == -z, "DSC sorting biased by mesh extent");
      return key;
    };
    // .5 与 .501 都截断到 127。每列都先提交近处物体，混合列的两个远物体同深。
    std::array order{
        layer(0, -2, .5f, false, true),   layer(1, -2, .5f, true, false),
        layer(2, -2, .5f, false, false),  layer(3, -9, .501f, false, true),
        layer(4, -9, .501f, true, false), layer(5, -9, .501f, false, false),
        layer(6, -9, .5f, false, true),   layer(7, -1, .75f, false, true)};
    std::sort(order.begin(), order.end());
    constexpr std::array<size_t, 8> expected{7, 2, 5, 1, 4, 3, 6, 0};
    for (size_t i = 0; i < order.size(); ++i)
      Require(order[i].index == expected[i], "DSC fade sorting within bucket");
  }
}

/// 抓帧 12649 的玻璃先于跨眼平面的前景提交。普通队列只比较变换后的球心，
/// 即使包围盒跨视点或球心在眼后，也不能以可见远界替代带符号深度。
void CheckCrossingSurfaces() {
  using pipeline_detail::BlendOrder;
  const StageBounds glass{{0, 0, -59.135f}, {0, 0, 43.f}, true};
  const StageBounds foreground{{0, 0, -35.932f}, {0, 0, 52.887f}, true};
  SceneBatch batch;
  batch.transparent = true;
  const auto order = [&](const StageBounds& box, bool actor = false) {
    return BlendOrder::ForInstance(kIdentity.data(), kIdentity, box, actor,
                                   batch, 0);
  };
  batch.stage_blend = StageBlendBounds{glass.center};
  Require(BlendOrder::SortSource(false, batch) == BlendOrder::Source::kSphere,
          "stage sphere should not scan transformed vertices");
  const auto pane = order(glass);
  batch.stage_blend = StageBlendBounds{foreground.center};
  const auto surface = order(foreground);
  Require(pane < surface, "foreground hidden by glass");
  Require(order(foreground, true) < pane, "actor crossing eye plane");
  batch.stage_blend->center[2] = 1.f;
  Require(order(foreground).depth == -1.f, "signed depth behind camera");
  batch.stage_blend.reset();
  Require(order(foreground) < pane, "missing sphere fallback");
}

/// 9107 的天空、网格、星光按父网格半径降序先绘制，不随实例缩放重排。
/// 6229 中等半径的铺面与承影各自保序，不能按球心的毫米差异再次排序。
void CheckRadiusQueue() {
  using pipeline_detail::BlendOrder;
  const auto layer = [](float radius, float z, float scale, size_t index) {
    SceneBatch batch;
    batch.stage_blend = StageBlendBounds{{0, 0, z}, radius, radius > 0};
    auto model = kIdentity;
    model[10] = scale;
    return BlendOrder::ForInstance(kIdentity.data(), model, {}, false, batch,
                                   index);
  };
  std::array order{
      layer(29.5399f, -18.f, 2.f, 29),   layer(30.2229f, -18.f, 1.f, 28),
      layer(0.f, -101.f, 1.f, 34),       layer(21.5384f, -18.f, 1.f, 30),
      layer(2.3513f, -4.8385f, 1.f, 33), layer(2.3513f, -4.8374f, 1.f, 32),
      layer(21.5384f, -18.f, 2.f, 31)};
  std::sort(order.begin(), order.end());
  for (size_t i = 0; i < order.size(); ++i)
    Require(order[i].index == i + 28, "radius queue precedence and ties");
}

/// 原版抓帧 14763 的 91–93、96–98 先加字纹、再加屏幕、最后混合滤镜。
/// 15229 的 91–96 还有第二组字纹穿插其中。用实例深度核对跨组顺序，
/// 避免以固定材质优先级替代镜头空间排序。
void CheckScreenOrder() {
  using pipeline_detail::BlendOrder;
  const auto layer = [](float depth, float radius, bool additive, size_t id) {
    SceneBatch batch;
    batch.additive = additive;
    batch.transparent = true;
    auto model = kIdentity;
    model[14] = -depth;
    const StageBounds box{{}, {0, 0, radius}, true};
    return BlendOrder::ForInstance(kIdentity.data(), model, box, false, batch,
                                   id);
  };
  std::array order{
      layer(12.4214f, 5.79f, false, 93), layer(11.4645f, 1.45f, false, 98),
      layer(12.4419f, 5.81f, true, 92),  layer(11.4831f, 1.45f, true, 97),
      layer(12.4624f, 5.82f, true, 91),  layer(11.5016f, 1.46f, true, 96)};
  std::sort(order.begin(), order.end());
  constexpr std::array<size_t, 6> kDraws{91, 92, 93, 96, 97, 98};
  for (size_t i = 0; i < order.size(); ++i)
    Require(order[i].index == kDraws[i], "screen filter sorted behind TV");

  order = {layer(8.53902f, 5.24f, false, 94), layer(8.50861f, 3.26f, false, 96),
           layer(8.55462f, 5.25f, true, 92),  layer(8.52414f, 3.27f, true, 95),
           layer(8.57024f, 5.26f, true, 91),  layer(8.53970f, 3.27f, true, 93)};
  std::sort(order.begin(), order.end());
  for (size_t i = 0; i < order.size(); ++i)
    Require(order[i].index == i + 91, "overlapping screen layers grouped");
}
}  // namespace

/// 无需 GPU 和 ROM 的几何回归。
int main() {
  try {
    CheckBatches();
    CheckBlendOrder();
    CheckFadeOrder();
    CheckCrossingSurfaces();
    CheckRadiusQueue();
    CheckScreenOrder();
    std::cout << "Stage bounds checks passed\n";
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
