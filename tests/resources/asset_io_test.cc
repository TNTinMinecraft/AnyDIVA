#include "resources/asset_io.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "platform/resource_path.h"
#include "resources/archive.h"
#include "resources/mod_source.h"
#include "resources/rom.h"

namespace {

namespace fs = std::filesystem;
using anydiva::AssetFiles;
using anydiva::AssetInput;
using anydiva::AssetIsFile;
using anydiva::AssetLabel;
using anydiva::AssetOptions;
using anydiva::AssetSize;
using anydiva::AssetSource;
using anydiva::AssetTables;
using anydiva::MountAssets;
using std::string;
using std::string_view;

void Require(bool condition, const string& message) {
  if (!condition)
    throw std::runtime_error(message);
}

// 实盘参照始终用系统文件流，不经虚拟资源层，防止同一份错误实现自证。
string DiskBytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  Require(in.good(), "missing reference " + path.filename().string());
  return string(std::istreambuf_iterator<char>(in), {});
}

// 将成员边界和 seek 的语义一起核对，确保不会把下一个归档成员读入当前资源。
string AssetBytes(const fs::path& path) {
  Require(AssetIsFile(path), "missing " + path.filename().string());
  AssetInput in(path, std::ios::binary | std::ios::ate);
  const auto size = AssetSize(path);
  Require(in && in.tellg() == std::streampos(size), "ate/size mismatch");
  Require(size <= 16 * 1024 * 1024, "unexpected test asset size");
  string data(static_cast<std::size_t>(size), '\0');
  in.seekg(0, std::ios::beg);
  in.read(data.data(), static_cast<std::streamsize>(size));
  Require(in && in.gcount() == static_cast<std::streamsize>(size),
          "short read");
  Require(in.peek() == std::char_traits<char>::eof(),
          "member boundary crossed");
  return data;
}

// 各线程只共享只读参照。交错绝对、相对和文件尾定位，覆盖缓存页和成员边界。
void CheckSeeks(const fs::path& path, const string& expected, int phase) {
  AssetInput in(path, std::ios::binary);
  std::array<char, 113> block{};
  Require(in && !expected.empty(), "cannot open seek fixture");
  const auto end = static_cast<std::streamoff>(expected.size());
  for (int i = 0; i < 63; ++i) {
    const auto offset = (i * 8191 + phase * 137) % end;
    const auto count = std::min<std::streamoff>(block.size(), end - offset);
    if (i % 3 == 0)
      in.seekg(offset, std::ios::beg);
    else if (i % 3 == 1)
      in.seekg(offset - end, std::ios::end);
    else
      in.seekg(offset - static_cast<std::streamoff>(in.tellg()), std::ios::cur);
    in.read(block.data(), count);
    Require(in && in.gcount() == count &&
                expected.compare(offset, count, block.data(), count) == 0,
            "seek read mismatch at " + std::to_string(offset));
  }
}

// 同一路径的两个流必须保留独立游标，同时另一挂载不能改变已有流的来源。
void ConcurrentReads(const fs::path& first, const string& a,
                     const fs::path& second, const string& b) {
  auto one = std::async(std::launch::async, [&] { CheckSeeks(first, a, 0); });
  auto two = std::async(std::launch::async, [&] { CheckSeeks(first, a, 1); });
  CheckSeeks(second, b, 2);
  one.get();
  two.get();
}

struct Fixture {
  fs::path dir =
      fs::temp_directory_path() /
      ("anydiva-assets-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));

  Fixture() {
    Require(fs::create_directory(dir), "fixture directory exists");
  }

  ~Fixture() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }

  // 只允许创建合成资源，实盘测试不复用写入接口。
  void Put(const fs::path& name, string_view data) const {
    const auto file = dir / name;
    fs::create_directories(file.parent_path());
    std::ofstream output(file, std::ios::binary);
    Require(static_cast<bool>(output << data), "cannot create fixture");
  }
};

// 可选文件允许缺失。文件链接和悬空链接都必须在资源查询和 ROM 定位时被拒绝。
void ResourcePaths() {
  using anydiva::platform::InspectResourcePath;
  using State = anydiva::platform::ResourcePathState;
  Fixture temp;
  temp.Put("rom/data.bin", "asset");
  anydiva::Rom rom;
  rom.root = temp.dir / "rom";
  const auto file = rom.Local("data.bin");
  const auto absent = rom.Local("optional/missing.bin");
  Require(InspectResourcePath(rom.root) == State::kPlain &&
              InspectResourcePath(file) == State::kPlain &&
              AssetBytes(file) == "asset",
          "regular resource path rejected");
  Require(InspectResourcePath(absent) == State::kMissing &&
              !AssetIsFile(absent) && !AssetInput(absent),
          "missing optional resource misclassified");

  std::error_code ec;
  const auto link = rom.root / "link.bin";
  fs::create_symlink(file, link, ec);
  if (ec) {
    std::cout << "file symlink fixture unavailable (" << ec.value() << ")\n";
    return;
  }
  const auto check_link = [&] {
    Require(InspectResourcePath(link) == State::kRedirected &&
                !AssetIsFile(link) && !AssetInput(link),
            "linked file exposed as a resource");
    try {
      (void)rom.Local("link.bin");
    } catch (const std::runtime_error& error) {
      Require(string_view(error.what()).starts_with("Redirected ROM path: "),
              "unexpected ROM path error");
      return;
    }
    throw std::runtime_error("linked ROM path accepted");
  };
  check_link();
  Require(fs::remove(file), "could not prepare dangling symlink");
  check_link();
}

// 在同一份已解包 ROM 上同时打开两组模组，验证普通文件、追加表、标签互不污染。
void OverlayFixture() {
  Fixture temp;
  const auto rom = temp.dir / "rom";
  const fs::path note = "script/chart.dsc";
  const string first(33000, 'a');
  const string second(12841, 'b');
  temp.Put("rom/pv_db.txt", "base");
  temp.Put("rom/mdata_pv_db.txt", "base DLC");
  temp.Put("rom/2d/title.bin", "base");
  temp.Put("rom_steam_cn/rom/2d/title.bin", "localized");
  temp.Put("rom_steam_cn/rom/2d/overlay.bin", "localized");
  temp.Put("rom_steam_cn/rom/pv_db.txt", "different library");
  temp.Put("one/A/high/rom/2d/overlay.bin", "mod");
  temp.Put("rom/script/chart.dsc", "original");
  temp.Put("rom/script/shared.dsc", "shared");
  temp.Put("one/A/config.toml", "include=['high','low']\n");
  temp.Put("one/A/high/rom/script/chart.dsc", "generic");
  temp.Put("one/A/high/rom_steam_cn/rom/script/chart.dsc", first);
  temp.Put("one/A/high/rom/lang2/mod_str_array.toml", "cn.module.7='first'");
  temp.Put("one/A/high/rom/mod_pv_db.txt", "high");
  const std::array code{"test.DLL", "test.exe", "test.com", "test.BAT",
                        "test.cmd", "test.Ps1", "test.asi"};
  for (const auto* leaf : code)
    temp.Put(fs::path("one/A/high/rom/script") / leaf, "fixture");
  temp.Put("one/A/high/rom/mod_test.dll", "fixture");
  temp.Put("one/A/high/rom/data.dll.txt", "text");
  temp.Put("one/A/high/rom_ps4_patch/rom/sound/effect.bin", "patch");
  temp.Put("one/A/high/rom_ps4/rom/sound/effect.bin", "hidden");
  temp.Put("one/A/high/rom_ps4_dlc/rom/sound/only.bin", "hidden");
  temp.Put("one/A/high/rom_ps4/rom/sound/bgm/menu.bin", "menu");
  temp.Put("one/A/high/rom_ps4/rom/sound/song/theme.bin", "theme");
  temp.Put("one/A/high/rom_ps4/rom/image.bin", "texture");
  temp.Put("one/A/low/rom/sound/effect.bin", "se");
  temp.Put("one/A/low/rom/mod_pv_db.txt", "low");
  temp.Put("one/A/low/rom/mod_pv_field.txt", "low-field");
  temp.Put("one/A/low/rom/script/extra.dsc", "extra");
  temp.Put("one/A/low/rom/script/CHART.DSC", "hidden");
  temp.Put(u8"one/A/low/rom/data/明日.bin", "UTF-8");
  temp.Put("one/B/config.toml", "enabled=false\ninclude=['.']");
  temp.Put("one/B/rom/script/disabled.dsc", "disabled");
  temp.Put("two/A/config.toml", "include=['.']");
  temp.Put("two/A/rom/script/chart.dsc", second);
  temp.Put("two/A/rom/lang2/mod_str_array.toml", "module.7='second'");
  temp.Put("outside/sub/hidden.bin", "not a mod");
  const auto link = temp.dir / "one/A/high/rom/linked";
  std::error_code link_error;
  fs::create_directory_symlink(temp.dir / "outside", link, link_error);
  if (link_error)
    std::cout << "symlink fixture unavailable (" << link_error.value() << ")\n";
  else
    Require(!anydiva::AssetIsDirectory(link) &&
                !AssetIsFile(link / "sub/hidden.bin") &&
                !AssetInput(link / "sub/hidden.bin"),
            "redirected directory exposed a loose resource");

  AssetOptions options;
  options.language = "cn";
  options.dlc = true;
  options.mods = true;
  options.mods_dir = temp.dir / "one";
  const auto one = MountAssets(rom, options);
  const auto a = one->Root();
  Require(anydiva::IsModAsset(a / note) &&
              anydiva::IsModAsset(a / "script/extra.dsc") &&
              !anydiva::IsModAsset(a / "pv_db.txt") &&
              !anydiva::IsModAsset(a / "2d/title.bin") &&
              !anydiva::IsModAsset(a / "script/missing.dsc"),
          "Winning asset source must distinguish mod, locale and base ROM");
  // 散装外接模组时，原有语言 AET/SPR 仍应该覆盖基础图，同时不能抢占模组。
  const auto japanese_base = one->LanguageOverlay("base");
  Require(AssetBytes(a / "2d/title.bin") == "localized" &&
              AssetBytes(a / "2d/overlay.bin") == "mod" &&
              AssetBytes(a / "pv_db.txt") == "base" && japanese_base &&
              AssetBytes(japanese_base->Root() / "2d/title.bin") == "base" &&
              AssetBytes(japanese_base->Root() / "2d/overlay.bin") == "mod",
          "Loose locale or mod precedence mismatch");
  options.mods_dir = temp.dir / "two";
  auto two = MountAssets(rom, options);
  const auto b = two->Root();
  Require(
      a != b && AssetBytes(a / note) == first && AssetBytes(b / note) == second,
      "mount priority or isolation");
  Require(AssetBytes(a / "script/shared.dsc") == "shared", "base fallback");
  for (const auto* leaf : code) {
    const auto path = a / "script" / leaf;
    Require(
        !AssetIsFile(path) && !AssetInput(path) && AssetSource(path).empty(),
        "code file exposed as an asset");
  }
  Require(AssetTables(a / "test.dll").empty() &&
              AssetBytes(a / "data.dll.txt") == "text",
          "code suffix handling in appended tables or ordinary files");
  Require(AssetBytes(a / "SOUND/effect.bin") == "se" &&
              !AssetIsFile(a / "sound/only.bin") &&
              AssetBytes(a / "sound/bgm/menu.bin") == "menu" &&
              AssetBytes(a / "sound/song/theme.bin") == "theme" &&
              AssetBytes(a / "image.bin") == "texture",
          "PS4 sound exception leaked to BGM, songs or ordinary assets");
  Require(AssetBytes(a / "ScRiPt/ChaRT.dSc") == first &&
              AssetBytes(a / u8"DATA/明日.BIN") == "UTF-8",
          "ASCII case folding or UTF-8 component mismatch");
  Require(!AssetIsFile(a / "script/../script/chart.dsc") &&
              !AssetIsFile(a / "script/chart.dsc:other") &&
              !AssetIsFile(a / "linked/sub/hidden.bin") &&
              !AssetInput(a / "linked/sub/hidden.bin"),
          "redirected asset was readable");
  Require(!AssetIsFile(b / "script/extra.dsc") &&
              !AssetIsFile(a / "script/disabled.dsc"),
          "leaked or disabled overlay");
  Require(AssetLabel(a, "module", 7) == "first" &&
              AssetLabel(b, "module", 7) == "second" &&
              AssetLabel(a, "btn_se", 7).empty(),
          "label lookup");
  const auto tables = AssetTables(a / "pv_db.txt");
  Require(tables.size() == 2 && AssetBytes(tables[0]) == "low" &&
              AssetBytes(tables[1]) == "high" &&
              AssetTables(b / "pv_db.txt").empty(),
          "append tables not low to high");
  const auto pv = anydiva::AssetPvTables(a);
  Require(pv.size() == 3 && AssetBytes(pv[0]) == "low" &&
              AssetBytes(pv[1]) == "low-field" && AssetBytes(pv[2]) == "high",
          "PV field adjacency");
  const auto files = AssetFiles(a / "script");
  std::set<fs::path> leaves;
  for (const auto& path : files) {
    Require(AssetIsFile(path) && path.parent_path() == a / "script",
            "bad listing");
    leaves.insert(path.filename());
  }
  Require(
      files.size() == 3 &&
          leaves == std::set<fs::path>{"chart.dsc", "shared.dsc", "extra.dsc"},
      "listing duplicates or omissions");
  ConcurrentReads(a / note, first, b / note, second);
  two.reset();
  Require(!AssetIsFile(b / note) && !AssetInput(b / note) &&
              AssetBytes(a / note) == first,
          "stale mount was reused");
  options.mods = false;
  const auto plain = MountAssets(rom, options);
  Require(AssetBytes(plain->Root() / note) == "original" &&
              anydiva::AssetPvTables(plain->Root()).empty(),
          "explicit mods disable");
  Require(DiskBytes(rom / note) == "original", "loose source modified");
}

// 每个本地化文件独立查询。语言层不能带入其它曲库或启用相邻的独立 DLC。
void LooseLanguageLayers() {
  Fixture temp;
  temp.Put("rom/pv_db.txt", "main");
  temp.Put("rom/2d/title.bin", "base");
  temp.Put("rom/2d/thumb.bin", "base");
  temp.Put("rom_steam_region_cn/rom/2d/title.bin", "region");
  temp.Put("rom_steam_cn/rom/2d/title.bin", "steam");
  temp.Put("rom_steam_cn/rom/2d/menu.bin", "steam");
  temp.Put("rom_switch_cn/rom/2d/menu.bin", "switch");
  temp.Put("rom_switch_cn/rom/2d/thumb.bin", "switch");
  temp.Put("rom_switch_cn/rom/pv_db.txt", "other");
  temp.Put("rom_steam_fr/rom/2d/title.bin", "French");
  temp.Put("rom_steam_en/rom/2d/title.bin", "English");
  temp.Put("rom_steam_en/rom/2d/menu.bin", "English");
  temp.Put("rom_switch_en/rom/2d/thumb.bin", "English");
  temp.Put("diva_dlc00.cpk", "not an archive");
  AssetOptions options;
  options.mods = false;
  const auto cn = MountAssets(temp.dir, options);
  const auto fr = cn->LanguageOverlay("fr");
  const auto jp = cn->LanguageOverlay("base");
  Require(cn->DlcCount() == 0 && cn->InstalledDlcCount() == 0 &&
              AssetBytes(cn->Root() / "2d/title.bin") == "region" &&
              AssetBytes(cn->Root() / "2d/menu.bin") == "steam" &&
              AssetBytes(cn->Root() / "2d/thumb.bin") == "switch" &&
              AssetBytes(cn->Root() / "pv_db.txt") == "main",
          "Language layers shadowed an unrelated asset");
  Require(fr && jp && AssetBytes(fr->Root() / "2d/title.bin") == "French" &&
              AssetBytes(fr->Root() / "2d/menu.bin") == "English" &&
              AssetBytes(fr->Root() / "2d/thumb.bin") == "base" &&
              AssetBytes(jp->Root() / "2d/title.bin") == "base",
          "Incorrect European fallback or Japanese base");
}

#ifndef _WIN32
// 不依赖游戏安装。关闭的 DLC 用 -1 占位，不能误作已打开的包。
void DescriptorErrors() {
  auto files = std::make_shared<anydiva::CpkFiles>();
  files->Add("diva_dlc00.cpk", -1);
  for (auto name : {"diva_main.cpk", "../diva_dlc00.cpk", "DIVA_DLC00.CPK"}) {
    try {
      files->Add(name, -1);
    } catch (const std::invalid_argument&) {
      continue;
    }
    throw std::runtime_error("invalid or duplicate package accepted");
  }
  for (bool dlc : {false, true}) {
    AssetOptions options;
    options.dlc = dlc;
    try {
      MountAssets(files, options);
    } catch (const std::runtime_error& error) {
      const auto missing = dlc ? "diva_dlc00.cpk" : "diva_main.cpk";
      Require(string_view(error.what()).find(missing) != string_view::npos,
              "missing package not identified");
      continue;
    }
    throw std::runtime_error("unopened package accepted");
  }
}

// 使用与手机相同的调用约定。每个原描述符在 Add 返回后立即关闭。
void DescriptorLibrary(const fs::path& game, bool dlc) {
  AssetOptions options;
  options.dlc = dlc;
  options.mods = false;
  const auto disk = anydiva::Rom::Open(game, options);
  AssetInput retained;
  string expected;
  fs::path stale;
  {
    auto files = std::make_shared<anydiva::CpkFiles>();
    for (string_view name : {"diva_main.cpk", "diva_main_region.cpk",
                             "diva_dlc00.cpk", "diva_dlc00_region.cpk"}) {
      if (!AssetIsFile(game / name))
        continue;
      if (!dlc && name.starts_with("diva_dlc")) {
        files->Add(string(name), -1);
        continue;
      }
      std::unique_ptr<FILE, decltype(&std::fclose)> file(
          std::fopen((game / name).c_str(), "rb"), &std::fclose);
      Require(bool(file), "cannot open " + string(name));
      files->Add(string(name), ::fileno(file.get()));
    }
    const auto mobile = anydiva::Rom::Open(std::move(files), options);
    Require(mobile.source.empty() && mobile.mount && !mobile.songs.empty() &&
                mobile.songs.size() == disk.songs.size() &&
                mobile.mount->DlcCount() == disk.mount->DlcCount() &&
                mobile.mount->InstalledDlcCount() ==
                    disk.mount->InstalledDlcCount(),
            "descriptor library disagrees with disk");
    for (const auto& song : mobile.songs) {
      const auto* ref = disk.Find(song.id);
      Require(ref && ref->title == song.title &&
                  ref->charts.size() == song.charts.size(),
              "song mismatch at PV " + std::to_string(song.id));
      if (stale.empty() && song.Choose() && song.Choose()->exists) {
        const auto sample = mobile.Prepare(song);
        const auto reference = disk.Prepare(*ref);
        Require(ref->Choose() && !sample.files.empty() &&
                    sample.files.size() == reference.files.size() &&
                    sample.bytes_read == reference.bytes_read,
                "different asset headers");
        stale = song.Choose()->path;
        expected = AssetBytes(ref->Choose()->path);
        retained.open(stale, std::ios::binary);
      }
    }
    const auto overlay = mobile.mount->LanguageOverlay("base");
    const auto reference = disk.mount->LanguageOverlay("base");
    Require(overlay && reference &&
                mobile.mount->LanguageOverlay("base") == overlay,
            "lost descriptor language view");
    for (auto name : {"pv_db.txt", "2d/spr_gam_cmn.farc"}) {
      const auto path = overlay->Root() / name;
      const auto src = AssetSource(path);
      const auto ref = reference->Root() / name;
      Require(src.starts_with("diva_") && AssetSource(ref).ends_with(src),
              "wrong descriptor provenance");
      const auto delta = anydiva::AssetTime(ref) - anydiva::AssetTime(path);
      Require(delta >= std::chrono::seconds(0) &&
                  delta < std::chrono::seconds(1),
              "wrong descriptor timestamp");
    }
    std::cout << "FD library " << mobile.songs.size() << " songs, "
              << mobile.mount->Summary() << '\n';
  }
  Require(!expected.empty() && !AssetIsFile(stale) &&
              string(std::istreambuf_iterator<char>(retained), {}) == expected,
          "old cursor invalidated by unmount");
}
#endif

// 参照目录只提供原版脚本名和字节，不要求包内只有这批逻辑名。
// 开关 --all 可选写出逐项结果，报告不含文件内容和本机根路径。
void ScanCharts(const fs::path& root, const fs::path& loose,
                const fs::path& report) {
  std::ofstream out;
  if (!report.empty()) {
    Require(!fs::exists(report), "choose a new path for the DSC report");
    out.open(report);
    Require(out.good(), "cannot create DSC report");
    out << "name,reference_bytes,asset_bytes,listed,match\n";
  }
  std::set<fs::path> names;
  for (const auto& entry : fs::directory_iterator(loose / "script"))
    if (entry.is_regular_file() && entry.path().extension() == ".dsc")
      names.insert(entry.path().filename());
  Require(!names.empty(), "no reference charts");
  std::set<fs::path> listed;
  for (const auto& path : AssetFiles(root / "script"))
    if (path.extension() == ".dsc")
      Require(listed.insert(path.filename()).second, "duplicate chart");
  std::uintmax_t bytes = 0;
  std::size_t matched = 0;
  for (const auto& name : names) {
    const auto expected = DiskBytes(loose / "script" / name);
    const auto path = root / "script" / name;
    const auto found = AssetIsFile(path);
    const auto actual = found ? AssetBytes(path) : string();
    const bool same = found && listed.contains(name) && actual == expected;
    if (same)
      ++matched;
    else
      std::cerr << "chart mismatch " << name << '\n';
    if (out.is_open())
      out << name.string() << ',' << expected.size() << ',' << actual.size()
          << ',' << listed.contains(name) << ',' << same << '\n';
    bytes += expected.size();
  }
  if (out.is_open())
    Require(static_cast<bool>(out.flush()), "writing DSC report failed");
  std::cout << "DSC " << matched << '/' << names.size()
            << " reference bytes=" << bytes << " listed=" << listed.size()
            << '\n';
  Require(matched == names.size(), "DSC scan failed");
}

// 本机录制的安装基准见 cpk/mods/data/probes.csv 与 pv_inputs.csv。
// 比较各层实际文件，不把资源哈希、曲目号或绝对路径引入生产代码。
void Installed(const fs::path& game, const fs::path& loose, bool all,
               const fs::path& report) {
  AssetOptions options;
  options.language = "cn";
  options.dlc = true;
  options.mods = false;
  const auto original = MountAssets(game, options);
  const auto base = original->Root();
  const auto japanese = original->LanguageOverlay("base");
  const fs::path atlas = "2d/spr_gam_cmn.farc";
  Require(!original->LanguageOverlay("cn") && japanese &&
              japanese == original->LanguageOverlay("base") &&
              AssetSource(japanese->Root() / atlas).find("rom_steam/") !=
                  string::npos &&
              AssetSource(base / atlas).find("rom_steam_cn/") != string::npos,
          "language overlay reused wrong assets or changed the active mount");
  std::cout << original->Summary() << '\n';
  const fs::path song = "script/pv_832_easy.dsc";
  const fs::path dlc = "script/pv_428_extreme_1.dsc";
  const fs::path set = "objset/stgpv832s01.farc";
  Require(AssetSource(base / song).find("diva_main.cpk") != string::npos &&
              AssetSource(base / dlc).find("diva_dlc00.cpk") != string::npos,
          "main and DLC provenance");
  options.dlc = false;
  const auto without = MountAssets(game, options);
  options.dlc = true;
  Require(original->InstalledDlcCount() == 2 && original->DlcCount() == 2 &&
              without->InstalledDlcCount() == 2 && without->DlcCount() == 0 &&
              !AssetIsFile(without->Root() / dlc) &&
              !AssetIsFile(without->Root() / "mdata_pv_db.txt") &&
              AssetSource(without->Root() / song) == AssetSource(base / song),
          "Standalone DLC toggled a built-in asset or remained mounted");
  for (const auto* path : {"2d/spr_nswgam_adv.farc", "2d/aet_nswgam_adv.bin",
                           "lang2/cn/str_array.bin"}) {
    const auto source = AssetSource(base / path);
    Require(!source.empty() && AssetSource(without->Root() / path) == source,
            "DLC toggle changed title assets or language tables");
  }
  Require(AssetTables(base / "pv_db.txt").empty() &&
              AssetLabel(base, "module", 173).empty(),
          "mods present despite disabled setting");
  const auto base_bytes = DiskBytes(loose / song);
  const auto dlc_bytes = DiskBytes(loose / dlc);
  const auto farc = DiskBytes(loose / set);
  Require(AssetBytes(base / song) == base_bytes &&
              AssetBytes(base / "SCRIPT/PV_832_EASY.DSC") == base_bytes &&
              AssetBytes(base / dlc) == dlc_bytes &&
              AssetBytes(base / set) == farc,
          "original CPK data");
  ConcurrentReads(base / set, farc, base / dlc, dlc_bytes);
  const auto members = anydiva::ArchiveNames(loose / set);
  Require(!members.empty() && anydiva::ArchiveNames(base / set) == members,
          "Mounted FARC directory differs from loose ROM");
  for (const auto& name : members)
    Require(anydiva::ArchiveRead(base / set, name) ==
                anydiva::ArchiveRead(loose / set, name),
            "Mounted FARC member differs from loose ROM");

  options.mods = true;
  options.mods_dir = game / "mods";
  const auto overlay = MountAssets(game, options);
  std::cout << overlay->Summary() << '\n';
  const auto root = overlay->Root();
  const auto live = game / "mods/LIVE Projection/PV832/rom";
  const auto eden = game / "mods/EdenProject_Core";
  Require(AssetBytes(root / song) == DiskBytes(live / song) &&
              AssetBytes(root / set) == DiskBytes(live / set),
          "ordinary overlay");
  Require(AssetBytes(root / "2d/spr_db.bin") ==
              DiskBytes(eden / "rom_steam_cn/rom/2d/spr_db.bin"),
          "localized overlay");
  Require(AssetBytes(root / dlc) == dlc_bytes &&
              AssetBytes(base / song) == base_bytes,
          "DLC fallback or cross-mount contamination");
  Require(!AssetLabel(root, "module", 173).empty(),
          "missing localized module label");
  const auto tables = AssetTables(root / "pv_db.txt");
  Require(
      tables.size() == 19 &&
          AssetBytes(tables.front()) ==
              DiskBytes(game /
                        "mods/LIVE Projection/Plus33/rom/mod_pv_db.txt") &&
          AssetBytes(tables.back()) ==
              DiskBytes(game / "mods/EdenMasochistEditPack/rom/mod_pv_db.txt"),
      "installed append precedence");
  ConcurrentReads(root / song, DiskBytes(live / song), base / song, base_bytes);
  std::cout << "mod tables=" << tables.size()
            << " CPK bytes=" << base_bytes.size()
            << " override bytes=" << AssetSize(root / song) << '\n';
  if (all)
    ScanCharts(base, loose, report);
}
}  // namespace

int main(int argc, char** argv) {
  try {
#ifndef _WIN32
    // 这个入口仅作只读对照，不需要解包资源、模组目录或可写的临时目录。
    if (argc >= 2 && string_view(argv[1]) == "--cpk") {
      Require(argc == 3, "asset_io_test --cpk game_dir");
      DescriptorLibrary(argv[2], false);
      DescriptorLibrary(argv[2], true);
      return 0;
    }
    DescriptorErrors();
#endif
    Require(argc == 1 || argc == 3 ||
                ((argc == 4 || argc == 5) && string_view(argv[3]) == "--all"),
            "asset_io_test [game_dir loose_rom [--all [new_report.csv]]]");
    ResourcePaths();
    OverlayFixture();
    LooseLanguageLayers();
    if (argc >= 3)
      Installed(argv[1], argv[2], argc >= 4, argc == 5 ? argv[4] : fs::path{});
    std::cout << "asset IO OK\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
