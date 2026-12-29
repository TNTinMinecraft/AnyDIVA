#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "actors/assets.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

// 让每个失败点保留稳定的提示，方便区分索引错误、丢失的物件和装配问题。
void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 把合成的 32 位 DSC 字写成小端字节，经过与 ROM 相同的解码路径。
DscScript Fixture(std::span<const std::int32_t> words) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint32_t>(word) >> shift);
  return DscScript::Decode(bytes);
}

// EDIT_BLUSH 沿用当前演员，角色显隐、部件开关与装备编号是独立状态。
void Commands() {
  const std::int32_t words[]{
      0x16030121, 1,      0,  25, 48,     4,  48, 2,  4,  1,  1,  48, 5,
      1,          100000, 57, 1,  8,      0,  4,  0,  0,  48, 2,  1,  200000,
      65,         1,      4,  1,  1,      48, 0,  65, 2,  4,  1,  1,  48,
      3,          65,     0,  1,  300000, 57, 1,  8,  1,  48, -1, 4,  0,
      1,          48,     15, 1,  400000, 4,  6,  1,  48, 1,  0};
  const auto script = Fixture(words);
  const auto normal = ChartTimeline::Project(script, 1);
  const auto success = ChartTimeline::Project(script, 2);
  Require(normal.EditBlush(0, -.01) == 0 && normal.EditBlush(0, 0) == 2 &&
              normal.EditBlush(1, 0) == 5,
          "EDIT_BLUSH performer selection or same-frame order");
  Require(!normal.PartVisible(1, 8, 1) && normal.EditBlush(1, 1) == 5 &&
              normal.EditBlush(0, 1) == 2 && normal.PartVisible(0, 8, 1),
          "EDIT_BLUSH independent visibility");
  Require(normal.EditBlush(1, 2) == 0 && success.EditBlush(1, 2) == 3 &&
              success.EditBlush(1, 3) == 0 && success.EditBlush(0, 3) == 0 &&
              success.EditBlush(1, 1) == 5,
          "EDIT_BLUSH branch, clear, bounds or seek");
  const auto left = normal.EditBlushParts(0), right = success.EditBlushParts(1);
  Require(left.size() == 1 && left[0].id == 2 && left[0].suffix == "CHEEK_03" &&
              right.size() == 2 && right[0].id == 5 &&
              right[0].suffix == "TEAR_01" && right[1].id == 3 &&
              right[1].suffix == "CHEEK_05" &&
              normal.EditBlushParts(1).size() == 1,
          "EDIT_BLUSH branch-specific object selection");
  Require(!normal.routed[normal.routed.size() - 2] &&
              normal.EditBlush(-1, 4) == 0 && normal.EditBlush(6, 4) == 0 &&
              normal.EditBlushParts(6).empty(),
          "EDIT_BLUSH invalid performer");
}

// 原版装备表顺序与文件名编号不同。全部角色都应在本人的 ITM000 文件中找到 14 个物件。
void Objects(const Rom& rom) {
  std::vector<std::int32_t> words{0x16030121, 1, 0, 25};
  for (int id = 1; id <= 14; ++id)
    words.insert(words.end(), {1, id * 100000, 48, id});
  words.push_back(0);
  const auto tl = ChartTimeline::Project(Fixture(words));
  const auto parts = tl.EditBlushParts(0);
  Require(parts.size() == 14 && tl.EditBlushParts(1).empty(),
          "EDIT_BLUSH object count");
  for (const auto& part : parts) {
    Require(tl.EditBlush(0, part.id) == part.id,
            "EDIT_BLUSH missing mapped ID");
    for (const auto* code : {"MIK", "RIN", "LEN", "LUK", "MEI", "KAI", "NER",
                             "HAK", "SAK", "TET"}) {
      const auto bank = std::string(code) + "ITM000";
      const auto* owner =
          rom.Owner(bank + "_EQUIP_" + std::string(part.suffix) + "__DIVSKN");
      Require(owner && owner == rom.FindObjectSet(bank),
              "EDIT_BLUSH missing character-specific object");
    }
  }
}

// 双分支和各难度使用同一演出段，确认泪滴、脸红和三人同时显示的边界。
void Tracks(const Rom& rom) {
  for (int pv : {441, 442}) {
    const auto* song = rom.Find(pv);
    Require(song && song->Choose(), "missing EDIT_BLUSH song");
    for (const auto& chart : song->charts)
      if (chart.exists) {
        for (int branch : {1, 2}) {
          const auto tl = ChartTimeline::Load(chart.path, branch);
          if (pv == 441) {
            Require(tl.EditBlush(2, 20.99999) == 0 &&
                        tl.EditBlush(2, 21) == 5 && tl.EditBlush(2, 31) == 0 &&
                        tl.EditBlush(2, 51.73333) == 3 &&
                        tl.EditBlush(2, 54.5) == 0 && tl.EditBlush(2, 25) == 5,
                    "PV441 tear, cheek or seek");
          } else {
            Require(tl.EditBlush(2, 90) == 5 &&
                        tl.EditBlush(2, 91.26666) == 5 &&
                        tl.EditBlush(2, 91.26667) == 2 &&
                        tl.EditBlush(2, 106.83333) == 0,
                    "PV442 immediate tear to cheek switch");
            for (int slot = 0; slot < 3; ++slot)
              Require(tl.EditBlush(slot, 103) == 2,
                      "PV442 simultaneous cheek equipment");
          }
        }
      }
  }
}

// 只观察可见的面部批次。原始物件可能拆为多个材质，不能依赖导出后的批次数或下标。
std::set<std::string> VisibleFaces(Actors& actors, double seconds,
                                   const ChartTimeline* display = nullptr) {
  actors.Sample(seconds, display);
  std::set<std::string> result;
  for (const auto& b : actors.scene.batches) {
    if (b.name.find("_equip_") == std::string::npos || b.transforms.empty())
      continue;
    Require(!b.is_prop && !b.vertices.empty(),
            "Facial attachment lost its skinned vertices");
    for (const auto& v : b.vertices)
      Require(std::isfinite(v.x + v.y + v.z), "Invalid face position");
    result.insert(b.name.substr(0, b.name.find('/')));
  }
  return result;
}

// 同一时刻只允许使用当前角色的装备。换掉第三位再原位撤销，前两位的外观与物理状态应一直可用。
void Attachments(const Rom& rom) {
  const auto* pv = rom.Find(442);
  Require(pv && pv->Choose(), "PV442 missing");
  const auto song = pv->ForChart(*pv->Choose());
  auto timeline = ChartTimeline::Load(pv->Choose()->path);
  const auto catalog = LoadWardrobe({}, rom.root);
  Actors actors(rom, song, timeline, "MIK:001,RIN:001,KAI:001");
  auto tear = VisibleFaces(actors, 90.5);
  Require(tear.contains("kaiitm000_equip_tear_01__divskn"),
          "Third slot tear not visible");
  // 表情槽 8 与其他对象遵循相同的最后写入优先。批量关闭后单独恢复泪滴，
  // 批量打开后又只隐藏泪滴，反向定位必须恢复先前的姿态。
  constexpr std::int32_t words[]{
      0x16030121, 1, 0, 25, 4,       2,  1, 48, 5, 57, 2, 31, 0, 57,
      2,          8, 1, 1,  9060000, 57, 2, 31, 1, 57, 2, 8,  0, 0};
  const auto display = ChartTimeline::Project(Fixture(words));
  for (double t : {90.5, 90.7, 90.5}) {
    const auto faces = VisibleFaces(actors, t, &display);
    Require(faces.contains("kaiitm000_equip_tear_01__divskn") == (t < 90.6),
            "Facial attachment ignored a per-part override");
  }
  const auto earlier = VisibleFaces(actors, 100);
  Require(earlier.size() == 2 &&
              earlier.contains("mikitm000_equip_cheek_03__divskn") &&
              earlier.contains("kaiitm000_equip_cheek_03__divskn"),
          "Initial cheek equipment");
  // 103 秒三人的指令均为 2，但演员 0 已离场。107 秒仅第三位在场且已卸下装备。
  auto cheeks = VisibleFaces(actors, 103);
  Require(actors.VisibleSlots() == 6 && cheeks.size() == 2 &&
              !cheeks.contains("mikitm000_equip_cheek_03__divskn") &&
              cheeks.contains("rinitm000_equip_cheek_03__divskn") &&
              cheeks.contains("kaiitm000_equip_cheek_03__divskn"),
          "Wrong simultaneous expression set");
  Require(VisibleFaces(actors, 107).empty(),
          "Hidden performers leaked face equipment");
  Require(VisibleFaces(actors, 90.5) == tear,
          "Backward seek did not restore tears");
  auto change = actors.PrepareCast(
      rom, song, ResolveCast(song, catalog, "MIK:001,RIN:001,MIK:115"), 90.5,
      true);
  const auto reverse = change.Reuse().Reverse(change.Additions());
  Require((change.Reuse().slots & 7u) == 3u,
          "A face change invalidated unrelated performers");
  auto replaced = std::move(change).Commit();
  auto next = VisibleFaces(*replaced, 90.5);
  Require(next.contains("mikitm000_equip_tear_01__divskn") &&
              !next.contains("kaiitm000_equip_tear_01__divskn"),
          "Special head did not resolve original ITM000");
  actors.Retain(*replaced, reverse);
  Require(
      VisibleFaces(actors, 90.5) == tear && VisibleFaces(actors, 103) == cheeks,
      "Live face rollback failed");
  std::cout << "PV442 facial equipment and Live rollback passed\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Commands();
  if (argc > 1) {
    const auto rom = anydiva::Rom::Open(argv[1]);
    Objects(rom);
    Tracks(rom);
    Attachments(rom);
  }
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
