#include "actors/item_binding.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

#include "actors/item_animation.h"
#include "actors/props.h"
#include "resources/a3da.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using Registry = std::map<ItemKey, const AuthEntry*>;
using Keys = std::map<ItemKey, int>;

// 失败时给出脚本、时刻或绑定条件，避免混淆读取和求值阶段。
void Require(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 25F874 只检查前缀从字节零开始。仅完整的 _ddd 替换默认键 1。
void ParseBoundaries() {
  auto lookup = [](std::string_view name,
                   std::string_view category = "ITMPV001") {
    return PersonalItemKey("ITMPV001",
                           {12, std::string(name), std::string(category)});
  };
  Require(lookup("ITMPV001_1P") == ItemKey{0, 1} &&
              lookup("ITMPV001_6P_999") == ItemKey{5, 999} &&
              lookup("ITMPV001_3P_000") == ItemKey{2, 0} &&
              lookup("ITMPV001_2P_007") == ItemKey{1, 7},
          "Wrong actor slot or explicit item key");
  for (auto name : {"ITMPV001_1P_", "ITMPV001_1P_09", "ITMPV001_1P_12A",
                    "ITMPV001_1P_1000", "ITMPV001_1P009", "ITMPV001_1Px009"})
    Require(lookup(name) == ItemKey{0, 1},
            "Malformed suffix replaced default key");
  for (auto name : {"ITMPV001", "ITMPV001_1", "ITMPV001_0P", "ITMPV001_7P",
                    "xITMPV001_1P", "ITMPV001_1p", "ITMPV0010_1P"})
    Require(!lookup(name), "Invalid actor prefix accepted");
  Require(!lookup("ITMPV001_1P", "EFFSTGPV001"),
          "Stage category became a personal item");
}

// 原包的 26 个归档只使用无尾缀和三位尾缀。按目录位置独立解出槽、键，
// 再用完整成员名核验 UID。禁止用待测的 PersonalItemKey 生成预期值。
Registry Archive(const Rom& rom, const std::string& category) {
  const a3da::Clips clips(rom.Local("auth_3d/" + category + ".farc"));
  Registry expected;
  for (const auto& [member, _] : clips.entries) {
    Require(member.ends_with(".A3DA"), "Unexpected member " + member);
    const auto name = member.substr(0, member.size() - 5);
    const auto* entry = rom.Auth(name);
    Require(entry && entry->category == category && entry->name == name &&
                rom.Auth(entry->uid) == entry,
            "Wrong AUTH binding " + name);
    const auto suffix = name.substr(category.size() + 1);
    Require(suffix.size() == 2 || suffix.size() == 6, "Unknown member " + name);
    ItemKey key{suffix[0] - '1',
                suffix.size() == 2 ? 1 : std::stoi(suffix.substr(3))};
    Require(expected.emplace(key, entry).second, "Duplicate item " + name);
  }
  Require(expected == PersonalItems(rom, category),
          "AUTH/FARC differ for " + category);
  return expected;
}

struct Counts {
  int commands{}, matched{}, sync{}, clocks{};
};

// 保留同刻命令的原始顺序。4 只广播显隐，不计入 61 调度次数或键数。
Keys CheckBranch(const ChartTimeline& tl, const Registry& items,
                 Counts& counts) {
  Keys expected;
  auto next = tl.item_animations.begin();
  for (const auto& command : tl.script.commands) {
    if (command.op != 61 || !command.Enabled(tl.branch))
      continue;
    const auto args = tl.script.Args(command);
    while (next != tl.item_animations.end() && next->animation == -1)
      ++next;
    Require(next != tl.item_animations.end() && next->performer == args[0] &&
                next->animation == args[1] && next->mode == args[2] &&
                next->state == args[3],
            "61 projection differs at " + tl.script.name + " offset " +
                std::to_string(command.offset));
    ++next;
    ++counts.commands;
    counts.sync += args[2] == 2;
    const ItemKey key{args[0], args[1]};
    if (auto it = items.find(key); it != items.end()) {
      ++counts.matched;
      expected[key] = it->second->uid;
    }
  }
  Require(std::all_of(next, tl.item_animations.end(),
                      [](const auto& e) { return e.animation == -1; }),
          "Spurious 61 in " + tl.script.name);
  counts.clocks += static_cast<int>(expected.size());
  return expected;
}

// 仅用个人动画与真实 61 轨道装配，避免每张难度重复装入场景特效。
// 同名动作在多个谱面复用时，逐个分支核对本次真正生成的时钟。
void CheckClocks(const Rom& rom, const Song& song, const ChartTimeline& tl,
                 const Keys& expected) {
  ItemAnimationClocks clocks;
  PropTracks(rom, song, tl, song.cast, nullptr, &clocks);
  Keys actual;
  for (const auto& clock : clocks) {
    Require(clock && !clock->Empty(), "Unbound item clock");
    const ItemKey key{clock->Slot(), clock->Key()};
    Require(actual.emplace(key, clock->Uid()).second, "Duplicate item clock");
  }
  Require(actual == expected, "Incorrect clock bindings for " + tl.script.name);
}

// 对全部物理脚本分别统计一次原始命令和两个分支。共用段在原始统计中只计一次。
void Corpus(const Rom& rom) {
  int scripts = 0, used = 0;
  std::map<std::string, Registry> archives;
  Counts raw;
  std::array<Counts, 2> path{};
  for (const auto& file :
       std::filesystem::directory_iterator(rom.Local("script"))) {
    if (file.path().extension() != ".dsc")
      continue;
    ++scripts;
    const auto script = DscScript::Load(file.path());
    const auto id = script.name.substr(3, 3);
    const auto category = "ITMPV" + id;
    auto [it, inserted] = archives.try_emplace(category);
    if (inserted)
      it->second = Archive(rom, category);
    const auto& entries = it->second;
    const int before = raw.commands;
    for (const auto& command : script.commands) {
      if (command.op != 61)
        continue;
      const auto args = script.Args(command);
      ++raw.commands;
      raw.sync += args[2] == 2;
      raw.matched += entries.contains({args[0], args[1]});
    }
    const bool has_items = raw.commands > before;
    used += has_items;
    for (int branch : {1, 2}) {
      auto tl = ChartTimeline::Project(script, branch);
      const auto expected = CheckBranch(tl, entries, path[branch - 1]);
      if (!has_items)
        continue;
      Song song;
      song.id = std::stoi(id);
      tl.fields.clear();
      tl.instruments.clear();
      CheckClocks(rom, song, tl, expected);
    }
  }
  std::cout << scripts << " DSC, " << used << " with ITEM_ANIM, "
            << raw.commands << " commands, " << raw.matched << " bound, "
            << raw.commands - raw.matched << " missing, " << path[0].clocks
            << "/" << path[1].clocks << " branch clocks\n";
  Require(scripts == 1061 && used == 185 && raw.commands == 26123 &&
              raw.matched == 11326 && raw.sync == 25608,
          "Unexpected ITEM_ANIM corpus");
  auto verify = [](Counts got, Counts want) {
    Require(got.commands == want.commands && got.matched == want.matched &&
                got.sync == want.sync && got.clocks == want.clocks,
            "Unexpected branch totals");
  };
  verify(path[0], {24266, 10703, 23888, 178});
  verify(path[1], {24270, 10832, 23759, 219});
}

// 089、619 用场次驱动个人层级，620 的反射层用场次而主体用 61。
// 268 的同名前缀来自 EFFSTGPV 类，不能分配到任何个人槽。
void Fields(const Rom& rom) {
  struct Example {
    int id;
    std::string_view mesh;
    int slot;
    std::size_t clocks;
  };

  constexpr Example kExamples[] = {
      {89, "ITMPV089_STANDMIC_01__DIVSKN", 0, 0},
      {619, "ITMPV619_GUITAR_01__DIVSKN", 0, 0},
      {620, "ITMPV620_CHAIR_02_REFLECT__DIVSKN", 1, 2},
      {268, "ITMPV268_CARRYBAG_01__DIVSKN", -1, 0},
  };
  for (const auto& [id, mesh, slot, count] : kExamples) {
    const auto* source = rom.Find(id);
    Require(source && source->Choose(), "Missing field fixture");
    const auto song = source->ForChart(*source->Choose());
    auto timeline = ChartTimeline::Load(song.Choose()->path);
    auto check = [&](bool present) {
      ItemAnimationClocks clocks;
      auto props = PropTracks(rom, song, timeline, song.cast, nullptr, &clocks);
      Require(clocks.size() == count, "Field produced a personal clock");
      const auto matches =
          std::count_if(props.begin(), props.end(), [&](const auto& prop) {
            return prop.uid == mesh &&
                   (slot < 0 ? prop.performer < 0 : prop.performer == slot);
          });
      Require(matches == int(present),
              "Incorrect field owner for " + std::string(mesh));
    };
    check(true);
    timeline.fields.clear();
    check(false);
  }
}

// 731 的 UID 10968 声明为 D。733 的后两名替身虽引用主角造型，仍使用各自的空树。
void Missing(const Rom& rom) {
  Require(!rom.Auth(10968) && !rom.Auth("ITMPV731_2P_003") &&
              !PersonalItems(rom, "ITMPV731").contains({1, 3}),
          "Disabled AUTH record promoted to a live item");
  const auto items = PersonalItems(rom, "ITMPV733");
  Require(items.size() == 4 && items.at({0, 1})->uid == 10245 &&
              items.at({0, 2})->uid == 10244 &&
              items.at({1, 1})->uid == 10243 && items.at({1, 2})->uid == 10246,
          "Actor slot, key or UID conflated");
}

// 将原版稳定拍的槽、键、UID 和启用位逐项与生产时钟对照。相邻采样的间隔
// 不一定等于原版实际倍率，只核对键和启停状态，不由稀疏记录推断动画帧号。
void Playback(const Rom& rom, const std::filesystem::path& input) {
  std::ifstream stream(input);
  Require(stream.good(), "Cannot read captured item keys");
  int id, branch, samples, total = 0;
  while (stream >> id) {
    Require(bool(stream >> branch >> samples) && (branch == 1 || branch == 2) &&
                samples > 0,
            "Invalid playback segment");
    const auto* source = rom.Find(id);
    Require(source, "Unknown song in playback");
    const auto chart =
        std::find_if(source->charts.begin(), source->charts.end(),
                     [](const Chart& chart) { return chart.label == "HARD"; });
    Require(chart != source->charts.end(), "Missing HARD chart");
    const auto song = source->ForChart(*chart);
    const auto timeline = ChartTimeline::Load(chart->path, branch);
    ItemAnimationClocks clocks;
    PropTracks(rom, song, timeline, song.cast, nullptr, &clocks);
    // 25F71C 按类别登记两个分支的所有成员，2492C0 初始为停用。
    // 当前分支未引用的登记键没有时钟，不能凭此把它判作缺失。
    using Snapshot = std::map<ItemKey, std::pair<int, bool>>;
    Snapshot registered;
    for (const auto& [key, entry] : PersonalItems(rom, "ITMPV" + a3da::Id3(id)))
      registered.emplace(key, std::pair{entry->uid, false});
    double prior = -1;
    int differences = 0;
    for (int n = 0; n < samples; ++n) {
      double seconds;
      int count;
      Require(bool(stream >> seconds >> count) && std::isfinite(seconds) &&
                  seconds >= 0 && seconds > prior && count >= 0 && count <= 256,
              "Invalid item sample");
      Snapshot expected, actual = registered;
      for (int j = 0; j < count; ++j) {
        int slot, key, uid;
        bool enabled;
        Require(
            bool(stream >> slot >> key >> uid >> enabled) &&
                expected.emplace(ItemKey{slot, key}, std::pair{uid, enabled})
                    .second,
            "Invalid or duplicate captured key");
      }
      const float ratio = prior < 0 ? 0.f : float((seconds - prior) * 60);
      for (auto& clock : clocks) {
        const ItemKey binding{clock->Slot(), clock->Key()};
        Require(registered.contains(binding) &&
                    registered.at(binding).first == clock->Uid(),
                "Clock not found in registered items");
        clock->Advance(seconds, ratio);
        actual[{clock->Slot(), clock->Key()}] = {clock->Uid(),
                                                 clock->At(seconds).enabled};
      }
      if (actual != expected && ++differences <= 3)
        std::cerr << "PV" << id << " item state differs at " << seconds
                  << "s\n";
      prior = seconds;
    }
    std::cout << "PV" << id << " branch " << branch << ": " << samples
              << " samples, " << registered.size() << " registered, "
              << clocks.size() << " clocks, " << differences << " mismatches\n";
    Require(!differences, "Live key comparison failed");
    total += samples;
  }
  Require(total > 0 && stream.eof(), "Empty or incomplete playback");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Require(argc == 2 || argc == 3, "Expected ROM path [captured keys]");
    ParseBoundaries();
    const auto rom = Rom::Open(argv[1]);
    if (argc == 3)
      Playback(rom, argv[2]);
    Missing(rom);
    Fields(rom);
    Corpus(rom);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
