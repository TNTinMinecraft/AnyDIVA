#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <iostream>
#include <set>
#include <stdexcept>

#include "actors/assets.h"
#include "actors/props.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
namespace fs = std::filesystem;

// 在 Release 构建也保留断言。错误须能定位曲目、物件或时间。
void Require(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 两个临时挂载使用相同时间戳、相同文件长度，只有路径和一个握姿字母不同。
struct HandFiles {
  fs::path root;

  // 仅在成功创建独占目录后允许测试写入。
  HandFiles()
      : root(fs::temp_directory_path() /
             ("AnyDIVA-grip-" + std::to_string(std::chrono::steady_clock::now()
                                                   .time_since_epoch()
                                                   .count()))) {
    Require(fs::create_directory(root), "Cannot create hand item fixture");
  }

  // 回收本测试新建的两个文件和目录。不得以命令行传入的 ROM 路径作为目标。
  ~HandFiles() {
    std::error_code error;
    for (auto name : {"first", "second"}) {
      fs::remove(root / name / "hand_item_data.txt", error);
      fs::remove(root / name, error);
    }
    fs::remove(root, error);
  }

  // 写入 BOM、CRLF、无效倍率和左侧占位网格，覆盖不同平台的表格读取路径。
  Rom Mount(const char* name, char pose) const {
    Rom rom;
    rom.root = root / name;
    Require(fs::create_directory(rom.root), "Cannot create synthetic ROM");
    std::ofstream file(rom.root / "hand_item_data.txt", std::ios::binary);
    file << "\xef\xbb\xbf"
            "data.0.item_str=ITEM\r\n"
         << "data.0.hand_motion=MTP_HAND_" << pose << "\r\n"
         << "data.0.hand_scale=3\r\ndata.0.objname_left=__DIVSKN\r\n"
         << "data.0.objname_right=HNDITM001_MIC_R__DIVSKN\r\n";
    Require(bool(file), "Cannot write hand item fixture");
    return rom;
  }
};

// 并发读取应共用只读表。切换根目录只替换缓存入口，仍在使用的旧表必须保持独立。
void HandCache() {
  HandFiles files;
  auto left = files.Mount("first", 'A'), right = files.Mount("second", 'B');
  fs::last_write_time(right.root / "hand_item_data.txt",
                      fs::last_write_time(left.root / "hand_item_data.txt"));
  auto task =
      std::async(std::launch::async, [&] { return LoadHandItemTable(left); });
  auto first = LoadHandItemTable(left);
  Require(first == task.get(),
          "Concurrent hand readers received separate tables");
  auto second = LoadHandItemTable(right);
  const auto& original = first->at("ITEM");
  Require(original.gesture == "A" && second->at("ITEM").gesture == "B",
          "Hand cache crossed ROM roots");
  Require(original.scale == 1 && original.mesh[0].empty() &&
              original.mesh[1] == "HNDITM001_MIC_R__DIVSKN",
          "Invalid scale, sentinel mesh or CRLF in hand item table");
}

// 原始记录包含单手拨片、双手扇子和不同麦克风握姿。共用表必须同时保留手势、模型与倍率。
void HandModels(const Rom& rom) {
  auto table = LoadHandItemTable(rom);
  const auto& pick = table->at("PV_PICK_RED_R");
  const auto& fan = table->at("FAN_BOTH");
  const auto& mic = table->at("MIC_BLK_R");
  Require(pick.gesture == "PICK" && pick.mesh[0].empty() &&
              pick.mesh[1] == "HNDITM402_PV_PICK_RED_R__DIVSKN",
          "Wrong grip or mesh for PV084/085");
  Require(fan.scale == .9f && fan.gesture == "FAN" &&
              fan.mesh[0] == "HNDITM003_FAN_L__DIVSKN" &&
              fan.mesh[1] == "HNDITM003_FAN_R__DIVSKN",
          "Wrong two-handed fan scale or mesh");
  Require(mic.gesture == "MIC" && mic.scale == 1.f &&
              mic.mesh[1] == "HNDITM002_MIC_BLK_R__DIVSKN",
          "Wrong black microphone grip or mesh");

  Song song;
  song.hand_items = {{1, "FAN_BOTH"}, {2, "PV_PICK_RED_R"}};
  ChartTimeline timeline;
  timeline.hand_items = {{1, 0, -1, 1}, {2, 0, -1, -1}, {2, 0, 0, 1},
                         {2, 0, 1, -1}, {2, 0, 1, 2},   {3, 0, 0, -1},
                         {3, 0, 1, -1}};
  auto props = PropTracks(rom, song, timeline, {});
  Require(props.size() == 3, "Unexpected duplicate hand models");
  for (auto& prop : props) {
    PropTrack::Nodes nodes;
    SceneMatrix matrix{};
    bool is_pick = prop.uid == pick.mesh[1];
    Require(!prop.Sample(3, nodes, matrix) &&
                prop.Sample(2, nodes, matrix) == (prop.hand == 0 || is_pick) &&
                prop.Sample(1, nodes, matrix) == !is_pick &&
                !prop.Sample(.99, nodes, matrix),
            "Wrong hand ownership at switch frame " + prop.uid);
  }
}

// 从同一条原始谱面产生场次覆盖和时间轴，避免用基础场次误测分支。
struct Performance {
  Song song;
  ChartTimeline timeline;

  explicit Performance(const Rom& rom, int id) {
    auto source = rom.Find(id);
    auto chart = source ? source->Choose() : nullptr;
    Require(chart != nullptr, "Missing chart " + std::to_string(id));
    song = source->ForChart(*chart);
    timeline = ChartTimeline::Load(chart->path);
  }

  // 查找指定时刻已提交的实例。先检查场次，避免用另一舞台的常驻资源误判成功。
  void CheckVisible(const Rom& rom, const CastEffects& selection, double time,
                    std::string_view stage, std::string_view expected,
                    std::string_view previous) const {
    auto cue = std::find_if(timeline.fields.rbegin(), timeline.fields.rend(),
                            [&](auto field) { return field.time <= time; });
    Require(
        cue != timeline.fields.rend() && song.fields.at(cue->index) == stage,
        "Unexpected stage at " + std::to_string(time));
    auto scene = StageScene::Load(rom, song, stage, &timeline, &selection);
    scene.Sample(cue->index, time - cue->time, time);
    bool found = false;
    for (const auto& batch : scene.batches) {
      if (batch.transforms.empty())
        continue;
      found |= batch.name.starts_with(expected);
      Require(!batch.name.starts_with(previous),
              "Leaked previous instance " + batch.name);
    }
    Require(found, "Missing instance " + std::string(expected));
  }
};

// 角色变化只影响挂接资源。相同角色换装、无关联的槽、缺少目标归档均可复用舞台。
void Reuse(const Rom& rom) {
  const auto& plain = Performance(rom, 45).song;
  Require(CastEffects(rom, plain, plain.cast) ==
              CastEffects(rom, plain, {{0, "RIN:001"}}),
          "PV045 unexpectedly depends on cast");
  const auto& snow = Performance(rom, 244).song;
  Require(CastEffects(rom, snow, snow.cast) ==
              CastEffects(rom, snow, {{0, "RIN:001"}}),
          "PV244 missing snowman variant changed the selection");
  Performance monitor(rom, 739);
  const auto& song = monitor.song;
  CastEffects standard(rom, song, song.cast);
  Require(standard == CastEffects(rom, song, {{0, "MIK:065"}, {1, "MIK:001"}}),
          "PV739 outfit or unrelated slot invalidated stage");
  CastEffects changed(rom, song, {{0, "RIN:051:03"}});
  Require(
      standard != changed && changed == CastEffects(rom, song, {{0, "RIN"}}),
      "PV739 inconsistent cast signature");
  Require(changed.Animation("EFFCHRPV739_MIK_100") == "EFFCHRPV739_RIN_100" &&
              changed.Animation("EFFCHRPV739_RIN_001") == "EFFCHRPV739_RIN_001",
          "PV739 lead and missing guest monitor confused");
  monitor.CheckVisible(rom, changed, 104.5, "STGPV739S01", "effchrpv739rin100_",
                       "effchrpv739mik100_");
}

// 只替换 AUTH3D_OBJ 声明的库。重名 A3DA、自定义后缀和其它位置仍使用原资源。
void BankSelection(const Rom& rom) {
  const auto& blog = Performance(rom, 641).song;
  CastEffects blogs(rom, blog, {{0, "RIN:001"}, {1, "LUK"}, {2, "RIN"}});
  Require(rom.Auth("EFFCHRPV641_RIN_002") &&
              blogs.Animation("EFFCHRPV641_MIK_002") == "EFFCHRPV641_MIK_002",
          "PV641 object-only mapping replaced the animation");
  Require(blogs.Object(rom, "EFFCHRPV641MIK002_BLOG_B") ==
                  "EFFCHRPV641RIN002_BLOG_B" &&
              blogs.Object(rom, "EFFCHRPV641LUK003_BLOG_C") ==
                  "EFFCHRPV641LUK003_BLOG_C" &&
              blogs.Object(rom, "EFFCHRPV641MIK002_MISSING") ==
                  "EFFCHRPV641MIK002_MISSING",
          "PV641 swapped an unrelated or missing object");
  Performance glasses(rom, 614);
  CastEffects lenses(rom, glasses.song, {{0, "RIN"}});
  Require(lenses.Object(rom, "EFFCHRPV614LUK010_LENS_000") ==
                  "EFFCHRPV614RIN010_LENS_000" &&
              lenses.Animation("EFFCHRPV614_LUK_009") == "EFFCHRPV614_LUK_009",
          "PV614 should change the lens but retain the original cheek clip");
  glasses.CheckVisible(rom, lenses, 86.0, "STGPV614S03", "effchrpv614rin010_",
                       "effchrpv614luk010_");
}

// PV262 的演唱音轨控制招牌，出镜演员控制绳子和项链，两者彼此独立。
void VocalEffects(const Rom& rom) {
  Performance signboard(rom, 262);
  auto& song = signboard.song;
  CastEffects lead(rom, song, {{0, "RIN"}});
  Require(lead.Animation("EFFCHRPV262MEI100") == "EFFCHRPV262MEI100" &&
              lead.Animation("EFFCHRPV262MEI001") == "EFFCHRPV262RIN001",
          "PV262 lead changed the vocal sign");
  song.audio_path = song.vocal_files.at(0);
  CastEffects alternate(rom, song, {{0, "RIN"}});
  Require(alternate.Animation("EFFCHRPV262MEI100") == "EFFCHRPV262MIK100" &&
              alternate.Animation("EFFCHRPV262RIN101") == "EFFCHRPV262MIK101" &&
              alternate.Animation("EFFCHRPV262MEI002") == "EFFCHRPV262RIN002",
          "PV262 alternate take and cast override lost");
  signboard.CheckVisible(rom, alternate, 224.0, "STGPV262S12",
                         "effchrpv262mik100_", "effchrpv262mei100_");
}

// 检查 A3DA 实际挂接结果。PV609 同组只交换两个相同后缀的人偶，其余两个保持不变。
void Figures(const Rom& rom) {
  Performance pv(rom, 609);
  auto props = PropTracks(rom, pv.song, pv.timeline, {{0, "RIN:001"}});
  std::set<std::string> expected{
      "EFFCHRPV609RIN001_CHIBI__DIVSKN", "EFFCHRPV609MIK002_CHIBI__DIVSKN",
      "EFFCHRPV609LEN003_CHIBI__DIVSKN", "EFFCHRPV609LUK004_CHIBI__DIVSKN"};
  for (auto& prop : props) {
    if (!prop.uid.starts_with("EFFCHRPV609"))
      continue;
    PropTrack::Nodes nodes;
    SceneMatrix world{};
    Require(expected.erase(prop.uid) == 1 && prop.Sample(60.0, nodes, world) &&
                !nodes.empty(),
            "PV609 unexpected or invisible figure " + prop.uid);
    Require(prop.Sample(30.0, nodes, world) ==
                prop.uid.starts_with("EFFCHRPV609RIN001_"),
            "PV609 figure inherited visibility from another slot " + prop.uid);
  }
  Require(expected.empty(), "PV609 missing paired figures");
}

// 两首歌复用同一套乐器，贝斯和吉他所属位置恰好相反。重复演员不能合并这两个槽位。
void Instruments(const Rom& rom) {
  for (int id : {84, 85}) {
    Performance pv(rom, id);
    auto props =
        PropTracks(rom, pv.song, pv.timeline, {{0, "RIN"}, {1, "RIN"}});
    int guitarist = id == 84 ? 1 : 0;
    int found = 0;
    for (auto& prop : props) {
      bool pick = prop.uid == "HNDITM402_PV_PICK_RED_R__DIVSKN";
      bool bass = prop.uid == "ITMPV085_BASS_01__DIVSKN";
      if (!pick && !bass && prop.uid != "ITMPV085_GUITAR_03__DIVSKN")
        continue;
      Require(prop.performer == (bass ? 1 - guitarist : guitarist) &&
                  prop.hand == (pick ? 1 : -1),
              "Wrong instrument owner " + prop.uid);
      PropTrack::Nodes nodes;
      SceneMatrix world{};
      Require(prop.Sample(45.0, nodes, world) && (pick || nodes.size() == 6),
              "Missing instrument hierarchy " + prop.uid);
      auto saved = nodes;
      Require(prop.Sample(60.0, nodes, world) &&
                  prop.Sample(45.0, nodes, world) && nodes == saved,
              "Instrument seek did not restore " + prop.uid);
      ++found;
    }
    Require(found == 3,
            "Missing guitar, bass or pick in PV" + std::to_string(id));
  }
}

// 原版 MM 抓帧 12649、13163 的 execute_3d 和 pass_shadow 都分别提交 8、16 名观众。
// 直接检查提交前的场景批次，覆盖共享蒙皮、逐实例显隐、场次延续和回跳后的缓存更新。
void Audience(const Rom& rom) {
  Performance pv(rom, 617);
  Actors actors(rom, pv.song, pv.timeline, "");
  auto sample = [&](double t, const std::multiset<size_t>& expected) {
    actors.Sample(t);
    std::multiset<size_t> counts;
    std::vector<SceneMatrix> matrices;
    for (const auto& batch : actors.scene.batches) {
      if (!batch.is_prop || !batch.cast_shadow || batch.transforms.empty())
        continue;
      counts.insert(batch.transforms.size());
      matrices.insert(matrices.end(), batch.transforms.begin(),
                      batch.transforms.end());
      Require(!batch.vertices.empty() &&
                  std::all_of(batch.vertices.begin(), batch.vertices.end(),
                              [](const auto& v) {
                                return std::isfinite(v.x) &&
                                       std::isfinite(v.y) && std::isfinite(v.z);
                              }),
              "Invalid shared skin at " + std::to_string(t));
    }
    Require(
        counts == expected &&
            std::set<SceneMatrix>(matrices.begin(), matrices.end()).size() ==
                matrices.size(),
        "Missing, duplicated or unbatched spectators at " + std::to_string(t));
    return matrices;
  };
  const auto first = sample(8.934024, {1, 2, 2, 3});
  sample(18.805269, {4, 4, 4, 4});
  sample(4, {});
  Require(first == sample(8.934024, {1, 2, 2, 3}),
          "Crowd placement changed after seeking");
}

// 两个层级各有两名男观众，第二个层级还驱动一名女观众。三批网格均未声明实例投影。
void MixedInstances(const Rom& rom) {
  Performance pv(rom, 602);
  auto props = PropTracks(rom, pv.song, pv.timeline, {});
  std::map<std::string, size_t> counts;
  for (auto& track : props) {
    if (!track.uid.starts_with("STGPV602HRC_TOWEL"))
      continue;
    PropTrack::Nodes nodes;
    SceneMatrix main{};
    auto current = track.evaluate(152.4, nodes, main);
    if (!current.visible)
      continue;
    Require(!current.casts_shadow && nodes.size() == 38,
            "Wrong mixed skeleton or shadow state");
    counts[track.uid] += current.instances.size();
  }
  Require(counts.size() == 2 &&
              counts["STGPV602HRC_TOWELMAN_01__DIVSKN"] == 4 &&
              counts["STGPV602HRC_TOWELWOMAN_01__DIVSKN"] == 1,
          "Mixed instance UIDs were collapsed");
}

// 原始低模手臂含九对透明和不透明子网格。合批只能减少不透明提交，原始三角形应全部保留。
void RepeatedMesh(const Rom& rom) {
  Performance pv(rom, 266);
  Actors actors(rom, pv.song, pv.timeline, "");
  actors.Sample(101.7);
  size_t opaque = 0, transparent = 0, indices = 0;
  for (const auto& batch : actors.scene.batches) {
    if (!batch.is_prop || batch.transforms.empty())
      continue;
    Require(
        batch.transforms.size() == 20 && batch.cast_shadow && !batch.alpha_test,
        "Wrong repeated mesh visibility, shadow or alpha test");
    Require(
        std::all_of(batch.indices.begin(), batch.indices.end(),
                    [&](auto index) { return index < batch.vertices.size(); }),
        "Rebased index outside shared skin");
    indices += batch.indices.size();
    if (batch.transparent)
      ++transparent;
    else
      ++opaque;
  }
  Require(opaque == 1 && transparent == 9 && indices == 9288,
          "Repeated mesh order or topology changed");
}

// 同一首歌和同一帧先换人再恢复，检查真正进入绘制队列的泪滴网格。
void Replacement(const Rom& rom) {
  Performance pv(rom, 605);
  CastEffects standard(rom, pv.song, pv.song.cast),
      preview(rom, pv.song, {{0, "RIN:001"}});
  for (int step : {0, 1, 2}) {
    bool changed = step == 1;
    constexpr std::string_view mik = "effchrpv605mik001_",
                               rin = "effchrpv605rin001_";
    pv.CheckVisible(rom, changed ? preview : standard, 91.0, "STGPV605S04",
                    changed ? rin : mik, changed ? mik : rin);
  }
}
}  // namespace

// 只用原始 ROM、CPU 舞台和时间轴。测试不需音频设备、窗口、显卡或转换缓存。
int main(int argc, char** argv) try {
  Require(argc == 2, "Expected ROM path");
  HandCache();
  auto rom = Rom::Open(argv[1]);
  HandModels(rom);
  Reuse(rom);
  BankSelection(rom);
  VocalEffects(rom);
  Figures(rom);
  Instruments(rom);
  Audience(rom);
  MixedInstances(rom);
  RepeatedMesh(rom);
  Replacement(rom);
  std::cout
      << "Cast effects: stage restore, audio takes, paired figures, instruments and crowds passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
