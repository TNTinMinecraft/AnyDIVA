#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "resources/asset_io.h"
#include "resources/mod_plan.h"
#include "resources/rom.h"

namespace {
namespace fs = std::filesystem;
using anydiva::Chart;
using anydiva::Rom;
using std::string;

void Check(bool value, std::string_view message) {
  if (!value)
    throw std::runtime_error(string(message));
}

// 测试产生的临时表与真实资源完全隔离，测试结束只释放自己创建的目录。
struct Fixture {
  fs::path root;

  Fixture() {
    const auto time =
        std::chrono::steady_clock::now().time_since_epoch().count();
    root =
        fs::temp_directory_path() / ("anydiva-catalog-" + std::to_string(time));
    Check(fs::create_directory(root), "Could not create catalog fixture");
  }

  ~Fixture() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

// 构造可通过 4B1020 五键检查的精简定义，日期可以晚于或早于相同 PV 的上一层。
string Definition(int pv, int date) {
  const auto prefix = "pv_" + std::to_string(pv) + ".";
  return prefix + "date=" + std::to_string(date) + "\n" + prefix +
         "song_name=Title " + std::to_string(date) + "\n" + prefix +
         "song_name_reading=title\n" + prefix + "bpm=120 # valid\n" + prefix +
         "song_file_name=rom/audio.ogg\n";
}

// 同号新定义要清空上一版难度。field-only 文件不能创建曲目，也不能覆盖歌曲属性。
void Replacement() {
  Fixture dir;
  std::ofstream(dir.root / "pv_db.txt")
      << Definition(1003, 100)
      << "pv_1003.difficulty.easy.0.script_file_name=rom/a.dsc\n"
         "pv_1003.difficulty.easy.length=1\n"
         "pv_1003.motion.01=OBSOLETE\n"
      << Definition(1001, 90)
      << "pv_1001.difficulty.hard.length=1\n"
         "pv_1001.difficulty.hard.0.script_file_name=rom/b.dsc\n";
  std::ofstream(dir.root / "mdata_pv_db.txt")
      << Definition(1001, 80) << Definition(1003, 110)
      << "pv_1003.difficulty.extreme.0.edition=1\n"
         "pv_1003.difficulty.extreme.0.version=12\n"
         "pv_1003.difficulty.extreme.0.script_file_name='rom\\a.dsc' ; note\n"
         "pv_1003.difficulty.extreme.1.edition=0 # base\n"
         "pv_1003.difficulty.extreme.1.script_file_name=rom/./b.dsc // base\n"
         "pv_1003.difficulty.extreme.2.edition=0\n"
         "pv_1003.difficulty.extreme.2.script_file_name=rom/b.dsc\n"
         "pv_1003.difficulty.extreme.3.script_file_name=rom/../bad.dsc\n"
         "pv_1003.difficulty.extreme.3.motion.02=INVALID\n"
         "pv_1003.difficulty.extreme.4.script_file_name=rom/a.dsc\n"
         "pv_1003.difficulty.extreme.4.motion.01=INACTIVE\n"
         "pv_1003.difficulty.extreme.length=4 # declaration after entries\n"
         "pv_1003.difficulty.encore.0.script_file_name=rom/a.dsc\n"
         "pv_1003.difficulty.invalid.length=1\n"
         "pv_1003.difficulty.invalid.0.script_file_name=rom/a.dsc\n"
         "pv_1003.difficulty.normal.length=2\n"
         "pv_1003.difficulty.normal.0.edition=0\n"
         "pv_1003.difficulty.normal.0.script_file_name=rom/missing.dsc\n"
         "pv_1003.difficulty.normal.1.edition=0\n"
         "pv_1003.difficulty.normal.1.script_file_name=rom/a.dsc\n";
  std::ofstream(dir.root / "patch_pv_db.txt")
      << "pv_1003.song_name=Incomplete\n"
         "pv_1003.difficulty.extreme.length=0\n";
  std::ofstream(dir.root / "mdata_pv_field.txt")
      << "pv_1001.field.length=1\n"
         "pv_1001.field.0.stage=TEMPORARY\n"
         "pv_1001.field.1.stage=REPLACED\n";
  std::ofstream(dir.root / "pv_field.txt") << "pv_1001.field.length=0\n"
                                              "pv_1001.field.0.stage=FINAL\n"
                                              "pv_1001.song_name=Ignored\n"
                                              "pv_1010.field.length=0\n"
                                              "pv_1010.field.0.stage=ORPHAN\n";
  std::ofstream(dir.root / "a.dsc") << 'a';
  std::ofstream(dir.root / "b.dsc") << 'b';

  const auto rom = Rom::Open(dir.root);
  const auto* first = rom.Find(1001);
  const auto* next = rom.Find(1003);
  Check(rom.songs.size() == 2 && first && next && !rom.Find(1010),
        "Invalid high PV ID or field-only song");
  Check(first->title == "Title 90" && first->fields.size() == 1 &&
            first->fields.at(0) == "FINAL" && first->charts.size() == 1,
        "Retail date comparison or trailing pv_field pass");
  Check(next->title == "Title 110" && next->charts.size() == 5 &&
            next->motions.empty() && next->bpm == 120,
        "Replaced PV retained invalid entries");
  auto ex = next->Choose("extreme", 1);
  auto normal = next->Choose("EXTREME", 0);
  Check(ex && ex->label == "EX EXTREME" && ex->slot == 0 && ex->version == 12 &&
            normal && normal->slot == 1 && normal == next->Choose(),
        "Difficulty slot, edition and version were conflated");
  Check(!next->Choose("normal", 0) && !next->Choose("easy", 0),
        "Missing or deleted chart silently changed slot");
  for (const auto& chart : next->charts)
    if (chart.exists)
      Check(next->ForChart(chart).charts.front().slot == chart.slot,
            "ForChart matched a different variant");
}

// 构造只含一个集合的原始 obj_db。物件行直接给出组合值，以便测试孤立行和哨兵。
void ObjectTable(
    const fs::path& file, std::uint16_t set,
    std::initializer_list<std::pair<string, std::uint32_t>> items) {
  constexpr int table = 20;
  constexpr int list = table + 36;
  string data(list + 8 * items.size(), '\0');
  auto word = [&](int offset, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      data[offset + i] = static_cast<char>((value >> (i * 8)) & 255);
  };
  auto text = [&](int offset, const string& name) {
    word(offset, static_cast<std::uint32_t>(data.size()));
    data += name;
    data += '\0';
  };
  word(0, 1);
  word(8, table);
  word(12, static_cast<std::uint32_t>(items.size()));
  word(16, list);
  text(table, "SET" + std::to_string(set));
  word(table + 4, set);
  text(table + 8, "set.bin");
  text(table + 12, "texture.bin");
  text(table + 16, "set.farc");
  int row = list;
  for (const auto& [name, packed] : items) {
    word(row, packed);
    text(row + 4, name);
    row += 8;
  }
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << data;
}

// 新集合覆盖旧集合时必须同步清掉消失的 UID。同名跨集合只保留高优先级的完整行。
void ObjectBindings() {
  Fixture dir;
  const auto folder = dir.root / "objset";
  std::ofstream(dir.root / "pv_db.txt") << Definition(1024, 7);
  ObjectTable(folder / "obj_db.bin", 3,
              {{"shared", 0x00030002}, {"solo", 0x00030000}});
  ObjectTable(folder / "mdata_obj_db.bin", 0x9000,
              {{"stale", 0x90000013}, {"shared", 0x90000001}});
  ObjectTable(folder / "patch_obj_db.bin", 0x9000,
              {{"SHARED", 0x9000f001},
               {"sentinel", 0x9000ffff},
               {"orphan", 0x00070001},
               {"invalid", 0xffff0000}});
  const auto rom = Rom::Open(dir.root);
  Check(rom.Owner("shared") && rom.Owner("shared")->id == 0x9000 &&
            rom.ObjectId("Shared") == 0xf001 && rom.ObjectId("solo") == 0,
        "Incorrect set/object priority or truncated unsigned ID");
  Check(rom.Owner("sentinel") && !rom.ObjectId("sentinel"),
        "Invalid object ID treated as a valid member");
  for (auto name : {"stale", "orphan", "invalid", "absent"})
    Check(!rom.Owner(name) && !rom.ObjectId(name), "Dangling object UID");
}

// 两个根提供同名追加表。低层贡献新 PV，高层用较早日期替换其中一首。
// 同一路径的普通脚本仍由高层遮挡，关闭模组后再次挂载不能复用其结果。
void ModLayers() {
  Fixture dir;
  auto base = dir.root / "rom";
  auto low = dir.root / "mods" / "low" / "data" / "rom";
  auto high = dir.root / "mods" / "high" / "data" / "rom";
  fs::create_directories(base);
  std::ofstream(dir.root / "config.toml")
      << "mods='mods'\npriority = [\"high\", \"low\"]\n";
  auto unlisted = dir.root / "mods" / "unlisted";
  fs::create_directories(unlisted / "rom");
  std::ofstream(unlisted / "config.toml") << "include=['.']\n";
  std::ofstream(unlisted / "rom" / "mod_pv_db.txt") << Definition(1003, 30);
  for (const auto& layer : {low, high}) {
    fs::create_directories(layer / "auth_3d");
    std::ofstream(layer.parent_path().parent_path() / "config.toml")
        << "include = [\"data\"]\n";
  }
  std::ofstream(base / "pv_db.txt")
      << Definition(1001, 100)
      << "pv_1001.difficulty.easy.length=1\n"
         "pv_1001.difficulty.easy.0.script_file_name=rom/base.dsc\n";
  std::ofstream(base / "base.dsc") << 'b';
  std::ofstream(low / "mod_pv_db.txt")
      << Definition(1001, 40)
      << "pv_1001.difficulty.hard.length=1\n"
         "pv_1001.difficulty.hard.0.script_file_name=rom/extra.dsc\n"
      << Definition(1002, 20)
      << "pv_1002.ex_song.0.file=rom/vocal.ogg\n"
         "pv_1002.another_song.0.song_file_name=rom/another.ogg\n"
         "pv_1002.difficulty.extreme.length=1\n"
         "pv_1002.difficulty.extreme.0.script_file_name=rom/extra.dsc\n";
  std::ofstream(low / "mod_pv_field.txt")
      << "pv_1002.field.length=0\npv_1002.field.0.stage=FIRST\n";
  std::ofstream(low / "extra.dsc") << 'l';
  std::ofstream(low / "audio.ogg") << 'l';
  std::ofstream(low / "vocal.ogg") << 'v';
  std::ofstream(low / "auth_3d" / "mod_auth_3d_db.bin")
      << "uid.0.org_uid=15000\nuid.0.category=CATEGORY\nuid.0.value=A CLIP_A\n";
  std::ofstream(high / "mod_pv_db.txt")
      << Definition(1001, 1)
      << "pv_1001.difficulty.normal.length=1\n"
         "pv_1001.difficulty.normal.0.script_file_name=rom/extra.dsc\n"
         "pv_1002.date=99\npv_1002.song_name=Rejected\n"
         "pv_1002.difficulty.extreme.length=0\n";
  std::ofstream(high / "mod_pv_field.txt")
      << "pv_1001.field.length=0\npv_1001.field.0.stage=HIGH\n"
         "pv_1002.field.length=0\npv_1002.field.0.stage=SECOND\n";
  std::ofstream(high / "extra.dsc") << 'h';
  std::ofstream(high / "audio.ogg") << 'h';
  std::ofstream(high / "another.ogg") << 'a';
  std::ofstream(high / "mod_game_db.txt") << "game.npr_chara_lightness=1.5\n";
  std::ofstream(high / "auth_3d" / "mod_auth_3d_db.bin")
      << "uid.0.org_uid=16000\nuid.0.category=CATEGORY\nuid.0.value=A CLIP_B\n";

  const auto rom = Rom::Open(dir.root);
  auto first = rom.Find(1001);
  auto second = rom.Find(1002);
  Check(first && second && first->mod_definition && second->mod_definition &&
            first->title == "Title 1" && second->title == "Title 20",
        "Mod PV queue lost or inherited a definition");
  Check(first->charts.size() == 1 && first->Choose("normal", -1) &&
            second->Choose("extreme", -1) && first->fields.at(0) == "HIGH" &&
            second->fields.at(0) == "SECOND",
        "Mod PV fields or active slots out of order");
  Check(anydiva::AssetInput(second->Choose()->path).get() == 'h' &&
            rom.Auth(15000) && rom.Auth(16000) && first->npr_lightness == 1.5f,
        "Ordinary assets and additive tables used the same lookup");

  anydiva::AssetOptions options;
  options.mods_dir = dir.root / "mods";
  // 直接指定散装 ROM 和另一个根下的模组时，谱面和音轨仍逐件独立查找。
  const auto external = Rom::Open(base, options);
  const auto* song = external.Find(1002);
  Check(external.songs.size() == 2 && !external.Find(1003) && song &&
            song->Choose() &&
            anydiva::AssetInput(song->Choose()->path).get() == 'h' &&
            anydiva::AssetInput(song->audio_path).get() == 'h' &&
            anydiva::AssetInput(song->vocal_files.at(0)).get() == 'v' &&
            anydiva::AssetInput(song->alternate_files.at(0)).get() == 'a',
        "External mount lost script or audio priority");
  options.mods = false;
  auto vanilla = Rom::Open(dir.root, options);
  Check(vanilla.songs.size() == 1 &&
            vanilla.songs.front().title == "Title 100" &&
            vanilla.songs.front().Choose("easy", -1) && !vanilla.Auth(15000),
        "Disabled mod mount retained an override");
}

struct Entry {
  string logical;
  bool exists;
  string source;
};

using Catalog = std::map<string, Entry>;

// 此参考目录前八列没有转义或换行。物理来源核对档案与成员，不要求安装目录相同。
Catalog Reference(const fs::path& file) {
  std::ifstream input(file);
  string line;
  Check(bool(std::getline(input, line)) &&
            line.find("pv,difficulty,edition,logical,declared_by,kind,") !=
                string::npos,
        "Invalid catalog.csv header");
  Catalog result;
  while (std::getline(input, line)) {
    std::istringstream row(line);
    string pv, slot, edition, logical, declared, kind, package, physical;
    Check(std::getline(row, pv, ',') && std::getline(row, slot, ',') &&
              std::getline(row, edition, ',') &&
              std::getline(row, logical, ',') &&
              std::getline(row, declared, ',') &&
              std::getline(row, kind, ',') && std::getline(row, package, ',') &&
              std::getline(row, physical, ',') &&
              (kind == "cpk" || kind == "mod" || kind == "missing"),
          "Unexpected catalog.csv row");
    if (kind == "cpk")
      physical = package + "!/" + physical;
    Check(result
              .emplace(pv + "." + slot + "." + edition,
                       Entry{logical, kind != "missing", physical})
              .second,
          "Duplicate catalog.csv row");
  }
  Check(input.eof() && !result.empty(), "Empty reference catalog");
  return result;
}

// 逻辑名不包含本次挂载分配的临时标记，便于对照不同的资源根。
string Logical(const Rom& rom, const fs::path& file) {
  auto relative = file.lexically_relative(rom.root).generic_u8string();
  return "rom/" + string(relative.begin(), relative.end());
}

// 路径与存在性分别核对，保留已定义但缺件的槽。复用路径不减少入口数。
Catalog Charts(const Rom& rom) {
  Catalog actual;
  int available = 0;
  for (const auto& song : rom.songs) {
    for (const auto& chart : song.charts) {
      auto key = std::to_string(song.id) + ".difficulty." + chart.difficulty +
                 "." + std::to_string(chart.slot) + "." +
                 std::to_string(chart.edition);
      auto path = Logical(rom, chart.path);
      Check(actual
                .emplace(key, Entry{path, chart.exists,
                                    anydiva::AssetSource(chart.path)})
                .second,
            "Duplicate chart key");
      if (chart.exists)
        ++available;
      else
        std::cout << "Missing chart " << key << " " << path << '\n';
      const Chart* first = nullptr;
      for (const auto& peer : song.charts) {
        if (peer.difficulty == chart.difficulty &&
            peer.edition == chart.edition &&
            (!first || peer.slot < first->slot))
          first = &peer;
      }
      Check(song.Choose(chart.difficulty, chart.edition) ==
                (first && first->exists ? first : nullptr),
            "Incorrect slot choice");
    }
  }
  Check(!actual.empty(), "No indexed charts");
  std::cout << "Songs " << rom.songs.size() << ", slots " << actual.size()
            << ", available " << available << '\n';
  return actual;
}

// 主音轨找不到时路径会清空，仍需从原始声明恢复缺件名。只检查容器签名，不启动音频设备。
Catalog Audio(const Rom& rom) {
  Catalog tracks;
  int main = 0;
  int variants = 0;
  for (const auto& song : rom.songs) {
    auto add = [&](string name, const fs::path& path) {
      const auto key = std::to_string(song.id) + "." + name;
      const bool present = !path.empty() && anydiva::AssetIsFile(path);
      string logical;
      if (!path.empty())
        logical = Logical(rom, path);
      else if (song.direct.contains("song_file_name"))
        logical = song.direct.at("song_file_name");
      if (present) {
        char magic[4]{};
        anydiva::AssetInput input(path, std::ios::binary);
        if (!input.read(magic, 4) || std::string_view(magic, 4) != "OggS")
          throw std::runtime_error("Bad audio header " + key + " " + logical);
      } else {
        std::cout << "Missing audio " << key << " " << logical << '\n';
      }
      tracks.emplace(key, Entry{logical, present, anydiva::AssetSource(path)});
      return present;
    };
    main += add("song", song.audio_path);
    for (const auto& [id, path] : song.vocal_files)
      variants += add("ex_song." + std::to_string(id), path);
    for (const auto& [id, path] : song.alternate_files)
      variants += add("another_song." + std::to_string(id), path);
  }
  std::cout << "OggS main " << main << "/" << rom.songs.size() << ", variants "
            << variants << "/" << tracks.size() - rom.songs.size() << '\n';
  return tracks;
}

// 主包内容在散装根查找，同名模组资源仍应由同一个物理文件提供。
void CompareMounts(const Catalog& game, const Catalog& external,
                   const fs::path& loose) {
  Check(game.size() == external.size(), "External catalog size mismatch");
  for (const auto& [key, value] : game) {
    auto it = external.find(key);
    if (it == external.end() || it->second.exists != value.exists ||
        it->second.logical != value.logical)
      throw std::runtime_error("External catalog mismatch at " + key);
    if (!value.exists)
      continue;
    const auto expected =
        value.source.find("!/") == string::npos
            ? value.source
            : anydiva::AssetSource(loose / value.logical.substr(4));
    if (it->second.source != expected)
      throw std::runtime_error("External source mismatch at " + key + " " +
                               it->second.source);
  }
}

// 普通表只比较首份物理来源。参考文件前两列没有 CSV 转义，后方的 JSON 列不参与。
void CheckOrdinary(const fs::path& file, const Rom& game, const Rom& external) {
  std::ifstream input(file);
  string line;
  Check(std::getline(input, line) &&
            line.find("logical_key,first_mod,mod_count,") != string::npos,
        "Invalid ordinary.csv header");
  int count = 0;
  while (std::getline(input, line)) {
    std::istringstream row(line);
    string key, first;
    Check(std::getline(row, key, ',') && std::getline(row, first, ',') &&
              key.starts_with("rom/") && !first.empty(),
          "Invalid ordinary.csv row");
    const auto expected = anydiva::AssetSource(game.source / first);
    if (expected.empty() || anydiva::AssetSource(game.Local(key)) != expected ||
        anydiva::AssetSource(external.Local(key)) != expected)
      throw std::runtime_error("Ordinary source mismatch at " + key);
    ++count;
  }
  Check(input.eof() && count, "Empty ordinary.csv");
  std::cout << "Matched " << count << " ordinary sources\n";
}

// 有同批次的 layers.csv 时按实际表名遍历，字符串表单独沿原始 include 正序取值。
void CheckLayers(const fs::path& file, const Rom& game, const Rom& external,
                 const anydiva::ModPlan& plan) {
  std::ifstream input(file);
  string line;
  Check(std::getline(input, line) &&
            line.ends_with("filename_key,rank,root_rank,physical"),
        "Invalid layers.csv header");
  std::map<string, std::vector<fs::path>> layers;
  int count = 0;
  while (std::getline(input, line)) {
    std::istringstream row(line);
    string logical, rank, root_rank, physical;
    Check(std::getline(row, logical, ',') && std::getline(row, rank, ',') &&
              std::getline(row, root_rank, ',') &&
              std::getline(row, physical) && logical.starts_with("rom/") &&
              rank == std::to_string(layers[logical].size() + 1),
          "Invalid layers.csv row");
    layers[logical].push_back(game.source / physical);
    ++count;
  }
  Check(input.eof() && count, "Empty layers.csv");
  for (const auto& [name, expected] : layers) {
    if (name == "rom/lang2/mod_str_array.toml") {
      std::vector<fs::path> tables;
      for (const auto& include : plan.includes)
        if (anydiva::AssetIsFile(include / name))
          tables.push_back(include / name);
      Check(tables == expected, "Incorrect string table order");
      continue;
    }
    auto path = fs::path(name);
    auto leaf = path.filename().string();
    Check(leaf.starts_with("mod_"), "Expected an additive table");
    auto key = (path.parent_path() / leaf.substr(4)).generic_string();
    if (anydiva::AssetTables(game.Local(key)) != expected ||
        anydiva::AssetTables(external.Local(key)) != expected)
      throw std::runtime_error("Incorrect mod layer order at " + name);
  }
  std::cout << "Matched " << count << " ordered layers\n";
}

// 两次独立挂载复验配置归属，避免同一批资源偶然没有冲突而掩盖了目录顺序错误。
void Integration(const fs::path& root, const fs::path& reference,
                 const fs::path& loose, const fs::path& mods) {
  const auto rom = Rom::Open(root);
  const auto actual = Charts(rom);
  if (!reference.empty()) {
    const auto expected = Reference(reference);
    int available = 0;
    for (const auto& [key, value] : expected) {
      if (!actual.contains(key) || actual.at(key).exists != value.exists ||
          actual.at(key).logical != value.logical)
        throw std::runtime_error("Catalog mismatch at " + key);
      if (value.exists && !actual.at(key).source.ends_with("/" + value.source))
        throw std::runtime_error("Script source mismatch at " + key + " " +
                                 actual.at(key).source);
      available += value.exists;
    }
    Check(expected.size() == actual.size(), "Unexpected extra slots");
    std::cout << "Matched " << expected.size() << " catalog entries and "
              << available << " script sources\n";
  }
  if (loose.empty())
    return;
  anydiva::AssetOptions options;
  options.mods_dir = mods;
  const auto external = Rom::Open(loose, options);
  const auto plan = anydiva::ReadModPlan(rom.source, options.language);
  const auto other =
      anydiva::ReadModPlan(external.source, options.language, mods);
  Check(plan.includes == other.includes && plan.roots == other.roots,
        "External search order mismatch");
  const auto pv = anydiva::AssetPvTables(rom.root);
  Check(pv == anydiva::AssetPvTables(external.root),
        "External PV table order mismatch");
  std::cout << "Matched " << plan.roots.size() << " roots, " << pv.size()
            << " additive PV tables\n";
  auto layers = reference.parent_path() / "layers.csv";
  if (!reference.empty() && fs::is_regular_file(layers))
    CheckLayers(layers, rom, external, plan);
  auto ordinary = reference.parent_path() / "ordinary.csv";
  if (!reference.empty() && fs::is_regular_file(ordinary))
    CheckOrdinary(ordinary, rom, external);
  CompareMounts(actual, Charts(external), external.source);
  const auto songs = Audio(rom);
  CompareMounts(songs, Audio(external), external.source);
  std::cout << "Matched external script and audio sources\n";
}
}  // namespace

// 无参运行合成测试。对照参数依次为游戏根、catalog.csv、可选散装 ROM 和外接模组目录。
int main(int argc, char** argv) {
  try {
    Replacement();
    ObjectBindings();
    ModLayers();
    Check(argc <= 3 || argc == 5, "Expected [game [catalog.csv [rom mods]]]");
    if (argc > 1)
      Integration(argv[1], argc > 2 ? argv[2] : "", argc == 5 ? argv[3] : "",
                  argc == 5 ? argv[4] : "");
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
