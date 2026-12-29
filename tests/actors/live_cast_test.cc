#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

#include "actors/assets.h"
#include "actors/costume.h"
#include "debug/rig_debug.h"
#include "resources/asset_io.h"
#include "resources/camera_settings.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

// 保留首个不一致位置的原因，便于 CTest 定位哪一次资源转移失败。
void Check(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 回看与显示共享世界坐标，容差 0.01 mm。禁止把场内第 N 名可见演员当作槽 N。
void CheckAnchor(const std::optional<DscVector>& value, rig::Vec expected) {
  Check(value && rig::Length2(rig::Vec{value->x, value->y, value->z} -
                              expected) <= 1.e-10f,
        "Camera anchor differs from the full n_hara pose");
}

// 检查真实换装和回跳时的挂点。跨时刻读取不能污染下一次查询或原场景的姿态。
void CheckAnchors(const Actors& actors, double seconds) {
  const auto current = actors.CameraAnchors();
  const auto history = actors.CameraAnchorsAt(seconds);
  const auto invalid =
      actors.CameraAnchorsAt(std::numeric_limits<double>::quiet_NaN());
  (void)actors.CameraAnchorsAt(seconds + 1.);
  rig::RigFrame frame;
  for (int slot = 0; slot < 6; ++slot) {
    Check(!invalid[slot], "Invalid anchor time returned a position");
    if (!actors.Inspect(slot, frame, false))
      continue;
    Check(frame.names[4] == "n_hara", "Unexpected compact abdomen binding");
    const auto expected = rig::Pos(frame.world[4]);
    CheckAnchor(current[slot], expected);
    CheckAnchor(history[slot], expected);
    CheckAnchor(actors.CameraAnchors()[slot], expected);
  }
}

// 可选实盘检查。强制 81 跟随所用的完整隐藏姿态作为独立基准，确保对第三人
// 的简化查询沿用 91 变速续播，没有读到前一个可见演员或未来的动作。
void CheckHiddenAnchor(const char* root, const char* mods) {
  AssetOptions options;
  options.mods_dir = mods;
  const auto rom = Rom::Open(root, options);
  const auto settings = ReadCameraSettings(rom.root);
  Check(settings.enabled, "The installed camera component is disabled");
  const auto* source = rom.Find(1158);
  const auto* chart = source ? source->Choose("HARD", 0) : nullptr;
  Check(chart, "Missing edit camera test chart");
  const auto song = source->ForChart(*chart);
  auto timeline = ChartTimeline::Load(chart->path);
  Actors actors(rom, song, timeline, "");
  Check(!actors.CameraAnchors()[2], "Unpresented pose leaked at startup");
  timeline.camera_follows = true;
  MotionPlayer hidden(rom, song, timeline, 2, song.cast.at(2));
  for (double time : {27.1405, 28.39, 30.057, 36.674, 90.99, 27.1405}) {
    const auto history = actors.CameraAnchorsAt(time);
    actors.Sample(time);
    Check(actors.VisibleSlots() == 3 && hidden.Sample(time) && !hidden.visible,
          "Hidden performer was dropped or accidentally displayed");
    const auto expected = rig::Pos(rig::Mul(hidden.model, hidden.world[4]));
    const auto current = actors.CameraAnchors();
    CheckAnchor(history[2], expected);
    CheckAnchor(current[2], expected);
    Check(!current[3] && !current[4] && !current[5],
          "Empty camera slot received a fabricated position");
    // 两个手机镜头的机位相同。后一次第三人已在远处。
    const auto angle = std::atan2(expected.y - .91f,
                                  std::hypot(expected.x, expected.z - 5.f)) *
                       180.f / 3.14152646f;
    Check((angle > settings.actor_angle) == (time < 30.),
          "Wrong camera threshold crossing in installed example");
    std::cout << "P3 time=" << time << " angle=" << angle << '\n';
  }
  actors.ResetPhysics();
  Check(!actors.CameraAnchors()[2], "Stale anchor survived reset");
}

// 新旧场景下标可不同，必须逐像素核对同一材质槽绑定的实际内容。
void EqualImage(const StageScene& a, int i, const StageScene& b, int j) {
  if (i < 0 || j < 0) {
    Check(i == j, "Image presence changed");
    return;
  }
  const auto& x = a.images.at(i);
  const auto& y = b.images.at(j);
  Check(!x.rgba.empty() && x.width == y.width && x.height == y.height &&
            x.cube == y.cube && x.rgba == y.rgba &&
            x.mip_format == y.mip_format &&
            x.source_levels == y.source_levels &&
            x.source_mips == y.source_mips,
        "Resident image mismatch");
}

// 比较增量提交与独立整组加载后的可见状态、顶点、阴影、眼部锚点及所有纹理。
void Compare(const Actors& active, const Actors& fresh) {
  auto& a = active.scene;
  auto& b = fresh.scene;
  Check(active.size() == fresh.size() && active.Props() == fresh.Props() &&
            active.VisibleSlots() == fresh.VisibleSlots(),
        "Live slot or prop mismatch");
  Check(a.batches.size() == b.batches.size() &&
            a.images.size() == b.images.size(),
        "Leaked cast resources");
  Check(a.heads == b.heads && a.head_slots == b.head_slots &&
            a.face_depth == b.face_depth &&
            a.shadow_centers == b.shadow_centers &&
            a.eye_anchors == b.eye_anchors,
        "Mismatched Live metering or eye anchors");
  for (size_t i = 0; i < a.batches.size(); i++) {
    const auto& x = a.batches[i];
    const auto& y = b.batches[i];
    auto& m = x.material;
    auto& n = y.material;
    Check(x.name == y.name && m.name == n.name && x.indices == y.indices &&
              x.transforms == y.transforms && x.cast_shadow == y.cast_shadow &&
              x.chara_color_enabled == y.chara_color_enabled &&
              x.is_prop == y.is_prop && x.vertices.size() == y.vertices.size(),
          "Live mesh order, transforms or indices changed");
    if (!x.transforms.empty()) {
      Check(!x.vertices.empty() &&
                !std::memcmp(x.vertices.data(), y.vertices.data(),
                             x.vertices.size() * sizeof(SceneVertex)),
            "Live skinned vertices differ from direct load");
      Check(x.weave_bend == y.weave_bend, "Live cloth mask mismatch");
    }
    EqualImage(a, x.image, b, y.image);
    EqualImage(a, m.normal_image, b, n.normal_image);
    EqualImage(a, m.specular_image, b, n.specular_image);
    EqualImage(a, m.second_image, b, n.second_image);
    EqualImage(a, m.opacity_image, b, n.opacity_image);
    EqualImage(a, m.cube_image, b, n.cube_image);
  }
}

// 预览和回滚会交换资源所有权。先拒绝重叠目的地，保证反向表一一对应。
void CheckReverse() {
  StageScene target;
  target.batches.resize(3);
  target.images.resize(2);
  CastReuse forward{{1, SIZE_MAX, 0}, {SIZE_MAX, 1}, 3, true};
  auto inverse = forward.Reverse(target);
  Check(inverse.batches == std::vector<size_t>({2, 0, SIZE_MAX}) &&
            inverse.images == std::vector<size_t>({SIZE_MAX, 1}),
        "Invalid inverse mapping");
  Check(inverse.KeptBatches() == 2 && inverse.KeptImages() == 1 &&
            inverse.props && inverse.slots == 3,
        "Missing inverse flags");
  forward.batches[1] = 1;
  bool failed = false;
  try {
    (void)forward.Reverse(target);
  } catch (const std::logic_error&) {
    failed = true;
  }
  Check(failed, "Duplicate resource destination accepted");
}

// 仅比较两种装载路径会漏掉两边同时未提交的饰品。逐槽确认实际网格有可见、
// 有限且随动作变化的蒙皮顶点，避免静止在角色原点的挂件也通过对照。
void CheckItemAnimation(Actors& actors, const Rom& rom, const std::string& key,
                        double at) {
  const auto outfit = ResolveCostume(rom, key);
  actors.Sample(at);
  std::vector<std::pair<size_t, SceneVertex>> samples;
  for (auto slot : {CostumeSlot::kHair, CostumeSlot::kHead, CostumeSlot::kFace,
                    CostumeSlot::kNeck, CostumeSlot::kBack}) {
    if (CostumeSelection(key, slot) < 0)
      continue;
    const auto part =
        std::find_if(outfit.parts.begin(), outfit.parts.end(),
                     [slot](const auto& p) { return p.slot == int(slot); });
    Check(part != outfit.parts.end() && !part->objects.empty(),
          "Selected part absent");
    for (auto object : part->objects) {
      for (auto& c : object)
        if (c >= 'A' && c <= 'Z')
          c += 'a' - 'A';
      object += '/';
      const auto& batches = actors.scene.batches;
      auto it =
          std::find_if(batches.begin(), batches.end(), [&](const auto& b) {
            return b.name.starts_with(object) && !b.transforms.empty() &&
                   !b.vertices.empty();
          });
      Check(it != batches.end(), "Selected accessory does not draw");
      samples.emplace_back(it - batches.begin(), it->vertices.front());
    }
  }
  actors.Sample(at + .55);
  for (const auto& [index, first] : samples) {
    const auto& next = actors.scene.batches.at(index).vertices.at(0);
    float distance =
        std::hypot(next.x - first.x, next.y - first.y, next.z - first.z);
    Check(std::isfinite(distance) && distance > 1e-5f,
          "Accessory did not follow the animated rig");
  }
  actors.Sample(at);
}

// 取消、错误服装和丢弃候选不得消费原网格。成功时保留未改演员的指针与物理状态。
void CheckCast(const Rom& rom, int pv, double at, const std::string& initial,
               const std::vector<std::string>& edits) {
  auto src = rom.Find(pv);
  Check(src && src->Choose(), "Missing Live chart");
  auto song = src->ForChart(*src->Choose());
  auto timeline = ChartTimeline::Load(src->Choose()->path);
  auto wardrobe_list = LoadWardrobe({}, rom.root);
  auto actors = std::make_unique<Actors>(rom, song, timeline, initial);
  actors->Sample(at);
  auto before = ResolveCast(song, wardrobe_list, initial);
  auto& first = actors->scene.batches.at(0);
  auto first_vertices = first.vertices.data();
  auto unchanged = [&] {
    actors->Sample(at);
    Check(first_vertices == actors->scene.batches.at(0).vertices.data(),
          "Failure consumed active cast");
  };
  std::atomic_bool cancelled = true;
  bool rejected = false;
  try {
    (void)actors->PrepareCast(rom, song, before, at, true, &cancelled);
  } catch (const std::runtime_error&) {
    rejected = true;
  }
  Check(rejected, "Cancelled cast accepted");
  unchanged();
  auto bad = before;
  bad.rbegin()->second = "MIK:4999";
  rejected = false;
  try {
    (void)actors->PrepareCast(rom, song, bad, at);
  } catch (const std::exception&) {
    rejected = true;
  }
  Check(rejected, "Bad outfit accepted");
  unchanged();
  // 模拟已完成 CPU 准备、尚未交给 GPU 时用户按下 Esc。
  {
    auto unused = actors->PrepareCast(
        rom, song, ResolveCast(song, wardrobe_list, edits.front()), at);
  }
  unchanged();
  for (auto& edit : edits) {
    auto current = ResolveCast(song, wardrobe_list, edit);
    unsigned slots = 0;
    bool same_codes = true;
    for (auto& [slot, name] : current) {
      if (name == before.at(slot))
        slots |= 1u << slot;
      if (name.substr(0, 3) != before.at(slot).substr(0, 3))
        same_codes = false;
    }
    auto change = actors->PrepareCast(rom, song, current, at);
    auto& plan = change.Reuse();
    Check(plan.slots == slots && plan.props == same_codes,
          "Wrong slot ownership");
    std::vector<std::pair<size_t, const SceneVertex*>> retained;
    for (size_t j = 0; j < plan.batches.size(); j++)
      if (plan.batches[j] != SIZE_MAX) {
        auto dst = plan.batches[j];
        Check(change.Additions().batches.at(dst).vertices.empty(),
              "Unchanged vertex stream rebuilt");
        retained.emplace_back(dst, actors->scene.batches[j].vertices.data());
      }
    std::vector<std::pair<size_t, const uint8_t*>> resident;
    for (size_t j = 0; j < plan.images.size(); j++)
      if (plan.images[j] != SIZE_MAX) {
        auto dst = plan.images[j];
        Check(change.Additions().images.at(dst).rgba.empty(),
              "Unchanged texture decoded");
        resident.emplace_back(dst, actors->scene.images[j].rgba.data());
      }
    if (slots || (actors->Props() && same_codes))
      Check(!retained.empty() && !resident.empty(),
            "No model resources reused");
    Check(plan.KeptBatches() == retained.size() &&
              plan.KeptImages() == resident.size(),
          "Live retained statistics mismatch");
    actors = std::move(change).Commit();
    for (auto& [i, p] : retained)
      Check(actors->scene.batches.at(i).vertices.data() == p,
            "Vertex storage not retained");
    for (auto& [i, p] : resident)
      Check(actors->scene.images.at(i).rgba.data() == p,
            "Pixel storage not retained");
    std::array<float, 6> depths{};
    for (const auto& [slot, key] : current)
      depths.at(slot) = ResolveCostume(rom, key).face_depth;
    Actors reference(rom, song, timeline, edit);
    for (double t : {at, at + 1. / 60., at + .55, at}) {
      actors->Sample(t);
      reference.Sample(t);
      Compare(*actors, reference);
      CheckAnchors(*actors, t);
      // 验证实际演出槽，一旦换人或隐藏，就不能沿用上一演员的面饰偏移。
      const auto& scene = actors->scene;
      for (size_t slot = 0; slot < depths.size(); ++slot) {
        const bool active = (scene.head_slots & (1u << slot)) != 0;
        Check(scene.face_depth[slot] == (active ? depths[slot] : 0.f),
              "Stale face probe offset after Live change");
      }
    }
    if (current.size() == 1 && edit.find('+') != edit.npos)
      CheckItemAnimation(*actors, rom, current.begin()->second, at);
    std::cout << "PV " << pv << " [" << edit << "] slots " << slots
              << " retained " << retained.size() << " draws and "
              << resident.size() << " textures\n";
    before = std::move(current);
  }
}

// PV413 以服装开关在两套造型之间切换。隐藏期间仍须能查询骨架，回跳后不能留下旧投影。
void CheckCostumeVisibility(const Rom& rom) {
  const auto* src = rom.Find(413);
  Check(src && src->Choose(), "Missing costume visibility chart");
  auto song = src->ForChart(*src->Choose());
  auto display = ChartTimeline::Load(src->Choose()->path, 1);
  Actors actors(rom, song, display, "");
  for (double time : {9.70, 9.75, 11.90, 9.75, 9.70}) {
    actors.Sample(time);
    CheckAnchors(actors, time);
    unsigned expected = 0;
    unsigned metered = 0;
    for (int slot = 0; slot < 2; ++slot) {
      rig::RigFrame frame;
      if (!actors.Inspect(slot, frame, false))
        continue;
      metered |= 1u << slot;
      if (display.CostumeVisible(slot, time))
        expected |= 1u << slot;
    }
    Check(expected && actors.VisibleSlots() == expected,
          "PARTS_DISP did not reach the costume mesh");
    Check(actors.scene.shadow_centers.size() == std::popcount(expected),
          "Hidden costume changed shadow fitting");
    Check(actors.scene.heads.size() == std::popcount(metered) &&
              actors.scene.head_slots == metered,
          "PARTS_DISP removed an active exposure slot");
    if (time == 9.70) {
      rig::RigFrame hidden;
      Check(actors.Inspect(1, hidden, true),
            "PARTS_DISP incorrectly removed the skeleton");
      Check(expected == 1, "Unexpected PV413 body visibility at 9.70");
      // 原版 FT 在 9.691502 和 9.707736 秒仅显示第一套衣服，但两槽权重均为正。
      Check(metered == 3 && actors.scene.shadow_slots == 1,
            "active face and visible costume masks were conflated");
    }
  }
}

// 抓帧 27614 的近景在 4.76666 秒关闭 15、16、19、18 号对象。
// 网格显隐不能中止骨骼采样，也不能让换装后的新部件绕过已有的开关。
void CheckPartVisibility(const Rom& rom) {
  const auto* src = rom.Find(639);
  Check(src && src->Choose(), "Missing part visibility chart");
  const auto song = src->ForChart(*src->Choose());
  const auto tl = ChartTimeline::Load(src->Choose()->path);
  Actors actors(rom, song, tl, "");
  auto check = [](const Actors& cast, std::string_view uid, bool expected) {
    bool found = false;
    for (const auto& batch : cast.scene.batches) {
      // 第二个槽位是尚未进场的同款服装，只检查当前演员的所有材质批次。
      if (batch.is_prop || batch.shadow_index != 0 ||
          batch.name.find(uid) == std::string::npos)
        continue;
      found = true;
      Check(batch.transforms.empty() != expected,
            "PARTS_DISP inconsistent within a split mesh");
    }
    Check(found, "Missing costume UID");
  };
  constexpr double kPhone = 5.923286;
  for (double t : {4.75, kPhone, 6.95, kPhone}) {
    actors.Sample(t);
    check(actors, "_atam_atama_", t != kPhone);
    check(actors, "_joha_outer_", t != kPhone);
    check(actors, "_ude_hand_", true);
    check(actors, "_atam_head_", true);
    Check(actors.VisibleSlots() == 1 && actors.scene.head_slots == 1,
          "Partial hide incorrectly removed performer");
  }

  auto wardrobe = LoadWardrobe({}, rom.root);
  auto cast = ResolveCast(song, wardrobe, "MIK:002+H528+T120+F0+N124+B131");
  auto change = actors.PrepareCast(rom, song, cast, kPhone);
  auto replaced = std::move(change).Commit();
  replaced->Sample(kPhone);
  for (const auto* uid :
       {"_atam_atama_", "_joha_outer_", "_atam_zujo_", "_face_face_"})
    check(*replaced, uid, false);
  check(*replaced, "_joha_neck_", true);

  // 31 批量后重开 16，下一拍反过来。8 是表情装备，不是 sub_id 为 8 的项饰。
  constexpr std::uint32_t words[]{0x16030121, 1,  0, 57,     0,  31, 0,  57, 0,
                                  16,         1,  1, 600000, 57, 0,  31, 1,  57,
                                  0,          16, 0, 57,     0,  8,  0,  0};
  std::vector<std::uint8_t> bytes(sizeof(words));
  std::memcpy(bytes.data(), words, sizeof(words));
  const auto display = ChartTimeline::Project(DscScript::Decode(bytes));
  for (double t : {kPhone, 6., kPhone}) {
    replaced->Sample(t, &display);
    check(*replaced, "_joha_outer_", t < 6.);
    check(*replaced, "_joha_neck_", t >= 6.);
    check(*replaced, "_atam_atama_", t >= 6.);
    Check(replaced->VisibleSlots() == 1 && replaced->scene.shadow_slots == 1 &&
              replaced->scene.head_slots == 1 &&
              replaced->scene.eye_anchors.empty() == (t < 6.),
          "PARTS_DISP bulk or individual override lost live bindings");
  }
}

// PV625 的原装头饰含角主体和发光边，两批的静态顶点透明度都接近零。
// 检查它们仍通过主图着色，并跟随独立的 CHARA_ALPHA 缩放，回跳后不残留淡出。
void CheckCostumeAlpha(const Rom& rom) {
  const auto* source = rom.Find(625);
  Check(source && source->Choose(), "Missing PV625 head accessory");
  const auto song = source->ForChart(*source->Choose());
  const auto timeline = ChartTimeline::Load(source->Choose()->path);
  Actors actor(rom, song, timeline, "");
  constexpr std::uint32_t words[]{0x16030121, 1, 0, 96, 0, 250, 0, 0, 0};
  std::vector<std::uint8_t> bytes(sizeof(words));
  std::memcpy(bytes.data(), words, sizeof(words));
  const auto fade = ChartTimeline::Project(DscScript::Decode(bytes));
  auto verify = [&](double time, const ChartTimeline* opacity, float alpha) {
    actor.Sample(time, opacity);
    bool body = false, light = false;
    for (const auto& batch : actor.scene.batches) {
      if (!batch.name.ends_with("/headparts_mz"))
        continue;
      const auto& shader = batch.material.shader;
      if (shader == "CLOTH")
        body = true;
      else if (shader == "ITEM")
        light = true;
      else
        continue;
      Check(!batch.transforms.empty() && !batch.vertices.empty(),
            "PV625 missing head accessory geometry");
      // 主体写深度，描边单独混合。临时淡出只影响当前帧，恢复后仍须回到原队列。
      Check(batch.transparent == (shader == "ITEM" || alpha < 1),
            "Head accessory opaque/emissive queues or live fade changed");
      Check(std::all_of(
                batch.vertices.begin(), batch.vertices.end(),
                [alpha](const SceneVertex& v) { return v.color[3] == alpha; }),
            "PV625 baked vertex alpha overrode the live fade");
    }
    Check(body && light, "PV625 head accessory or emissive border absent");
  };
  verify(17.5, nullptr, 1);
  verify(23.5, &fade, .25f);
  verify(17.5, nullptr, 1);
}

}  // namespace

// 一个六人舞台与一个含道具的单人舞台，覆盖换人、换装及复位。
int main(int argc, char** argv) {
  try {
    if (argc == 3) {
      CheckHiddenAnchor(argv[1], argv[2]);
      return 0;
    }
    if (argc != 2)
      return 2;
    CheckReverse();
    auto rom = anydiva::Rom::Open(argv[1]);
    CheckCostumeVisibility(rom);
    CheckPartVisibility(rom);
    CheckCostumeAlpha(rom);
    CheckCast(rom, 268, 9.7, "", {"-,RIN:001", "-,RIN:003", ""});
    // 同角色独立更换发型和四类饰品时仍复用手持道具。对照全量加载验证蒙皮、物理、纹理和跳转。
    CheckCast(rom, 45, 10, "MIK:001",
              {"MIK:002", "MIK:002+H528+T120+F0+N124+B131", "MIK:001+T193+F25",
               "RIN:001", "RIN:001+T-", "MIK:001"});
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
