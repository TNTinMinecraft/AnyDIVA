#include "resources/mod_plan.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
using anydiva::AssetPrefixes;
using anydiva::ReadModPlan;
using Paths = std::vector<fs::path>;

void Require(bool value, const char* error) {
  if (!value)
    throw std::runtime_error(error);
}

// 所有合成数据只写入本次独占的临时目录，实盘验证全程只读。
struct Fixture {
  fs::path directory =
      fs::temp_directory_path() /
      ("anydiva-mod-plan-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));

  Fixture() {
    Require(fs::create_directory(directory), "temporary directory exists");
  }

  ~Fixture() {
    std::error_code ec;
    fs::remove_all(directory, ec);
  }
};

void Write(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  Require(static_cast<bool>(out << text), "cannot write fixture");
}

// 检查原版前缀相对顺序，尤其是 DLC 开关不影响 PS4 的内置附加目录。
void Prefixes() {
  auto cn = AssetPrefixes("cn", true);
  Require(
      cn ==
          std::vector<std::string>{
              "rom_steam_region_dlc_kr", "rom_steam_region_dlc",
              "rom_steam_dlc", "rom_steam_region_cn", "rom_steam_cn",
              "rom_steam_region", "rom_steam", "rom_switch_cn", "rom_switch",
              "rom_ps4_patch", "rom_ps4_dlc", "rom_ps4", "", "rom_ps4_fix"},
      "Chinese roots");
  auto fr = AssetPrefixes("fr", false);
  Require(fr.at(2) == "rom_steam_region_en" && fr.at(3) == "rom_steam_en" &&
              std::find(fr.begin(), fr.end(), "rom_switch_fr") == fr.end(),
          "European English fallback");
  Require(AssetPrefixes("base", false).at(0) == "rom_steam_region",
          "base locale");
  try {
    AssetPrefixes("../invalid", true);
  } catch (const std::invalid_argument&) {
    return;
  }
  throw std::runtime_error("accepted unsafe locale");
}

// 配置顺序是白名单，重复项保留。字符串只读原始 include 内的表。
void Precedence() {
  Fixture fixture;
  const auto game = fixture.directory;
  const auto mods = game / "custom";
  const auto a = mods / u8"高";
  const auto b = mods / "B";
  const auto table = "rom/lang2/mod_str_array.toml";
  Write(game / "config.toml",
        "\xef\xbb\xbf"
        R"(enabled = true
mods='custom'
priority = [
  "\u9ad8", 'off', # this mod is disabled
  "B", "B",
]
)");
  Write(a / "config.toml", R"(include=['sub\.', '.', '', false]
dll=['ignored.dll']
[settings]
enabled=false
)");
  fs::create_directories(a / "sub");
  fs::create_directories(a / "rom_steam_dlc");
  Write(mods / "off/config.toml", "enabled=false\ninclude=['.']");
  Write(mods / "unlisted/config.toml", "include=['.']");
  Write(b / "config.toml", "include=['.']");
  Write(a / table, R"(101 = "global"
cn.101 = "local#\U0001F3B5"
jp.101 = "日本語"
en.101 = "English"
jp.module.42 = "衣装"
base.module.42 = "wrong section"
module.42 = 'first'
customize.12 = "alias-first"
cn.cstm_item.12 = "alias-second"
cn.cstm_item.13 = "only-alias"
btn_se.42 = "separate"
slide_se.-1 = "negative"
slidertouch_se."+5" = "positive"
)");
  Write(a / "rom_steam_cn" / table, "888='wrong branch'");
  Write(b / table, R"(module.43 = "next"
chainslide_se.001 = "padded"
[cn]
102 = "extra"
[cn.module]
42 = "second"
)");
  auto plan = ReadModPlan(game, "cn");
  Require(plan.warnings.empty(), "unexpected warning");
  Require(plan.includes == Paths{a / "sub", a, b, b}, "include ordering");
  Require(plan.roots == Paths{a / "sub", a / "rom_steam_dlc",
                              a / "rom_steam_cn", a, b, b},
          "per-mod root order");
  Require(plan.StringCount() == 10 &&
              plan.Lookup("default", 101) == "local#🎵" &&
              plan.Lookup("default", 102) == "extra" &&
              plan.Lookup("default", 888).empty() &&
              plan.Lookup("module", 42) == "first" &&
              plan.Lookup("module", 43) == "next" &&
              plan.Lookup("customize", 12) == "alias-first" &&
              plan.Lookup("cstm_item", 13) == "only-alias" &&
              plan.Lookup("btn_se", 42) == "separate" &&
              plan.Lookup("slide_se", -1) == "negative" &&
              plan.Lookup("chainslide_se", 1) == "padded" &&
              plan.Lookup("slidertouch_se", 5) == "positive",
          "string merge");
  Require(ReadModPlan(game, "en", mods).includes == plan.includes,
          "same path priority");
  const auto japanese = ReadModPlan(game, "base", {}, false);
  Require(japanese.Lookup("default", 101) == "日本語" &&
              japanese.Lookup("module", 42) == "衣装" &&
              japanese.Lookup("module", 43) == "next",
          "Japanese strings must use jp before global values");
  Require(ReadModPlan(game, "fr").Lookup("default", 101) == "global" &&
              ReadModPlan(game, "en").Lookup("default", 101) == "English",
          "Texture fallback leaked into string tables");
  Require(japanese.roots == Paths{a / "sub", a, b, b} &&
              ReadModPlan(game, "cn", {}, false).roots ==
                  Paths{a / "sub", a / "rom_steam_cn", a, b, b},
          "Disabled DLC or inactive language mod root retained");
  Write(game / "config.toml", "enabled=false\nmods='custom'");
  Require(ReadModPlan(game, "cn").roots.empty() &&
              ReadModPlan(game, "cn", mods).roots.empty(),
          "root disabled");
  Write(game / "elsewhere/G/config.toml", "include=['.']");
  Require(ReadModPlan(game, "cn", game / "elsewhere").roots ==
              Paths{game / "elsewhere/G"},
          "independent override");
}

// 外接另一个安装的模组时应保留它的优先级、重复项和禁用状态。
// 缺少明确归属时忽略父级的其它配置，不能从外接目录跳到同级目录。
void ExternalPriority() {
  Fixture fixture;
  const auto game = fixture.directory / "game";
  const auto install = fixture.directory / "install";
  const auto mods = install / "packs";
  Write(game / "config.toml", "enabled=false\npriority=['A']");
  for (auto name : {"A", "B", "C"})
    Write(mods / name / "config.toml", "include=['.']");
  Write(install / "config.toml", "mods='./packs/'\npriority=['C','A','C']");
  const Paths expected{mods / "C", mods / "A", mods / "C"};
  Require(ReadModPlan(game, "cn", mods).includes == expected &&
              ReadModPlan({}, "cn", mods / "").includes == expected,
          "external priority or trailing slash");
  Write(install / "config.toml", "mods='packs'\nenabled=false");
  Require(ReadModPlan(game, "cn", mods).includes.empty(), "external disabled");
  for (auto table : {"mods='other'\npriority=['A']", "enabled=false"}) {
    Write(install / "config.toml", table);
    auto names = ReadModPlan(game, "cn", mods).includes;
    std::sort(names.begin(), names.end());
    Require(names == Paths{mods / "A", mods / "B", mods / "C"},
            "independent directory inherited unrelated config");
  }
}

// 错误项隔离，路径边界对所有平台按 Windows 语义检查。
void InvalidInput() {
  Fixture fixture;
  const auto game = fixture.directory;
  const auto a = game / "mods/A";
  const auto b = game / "mods/B";
  Write(
      a / "config.toml",
      R"(include=['../B','..\B','\root','C:foo','bad:stream','trailing.','NUL','missing','.'])");
  Write(a / "rom/lang2/mod_str_array.toml", R"(2147483648='overflow'
bad='bad'
4=true
5='ok'
)");
  Write(b / "config.toml", "invalid!");
  Write(game / "mods/C/config.toml", "dll=['ignored.dll']");
  Write(game / "config.toml", "priority=[]");
  auto plan = ReadModPlan(game, "cn");
  Require(plan.includes == Paths{a} && plan.warnings.size() >= 10,
          "invalid entry escaped or suppressed valid mod");
  Require(plan.StringCount() == 1 && plan.Lookup("default", 5) == "ok",
          "invalid keys");
  Write(game / "config.toml", "priority=['B'");
  Require(ReadModPlan(game, "cn").includes.empty(),
          "broken root enabled discovery");
  Write(game / "config.toml", "# bad utf8 \xed\xa0\x80");
  Require(ReadModPlan(game, "cn").includes.empty(),
          "malformed UTF-8 enabled discovery");
  Write(game / "config.toml", "mods='../outside'");
  Require(ReadModPlan(game, "cn").includes.empty(),
          "unsafe root enabled discovery");
  Write(game / "config.toml", "priority=['A']");
  Write(a / "rom/lang2/mod_str_array.toml", "1='partial'\n2='unfinished");
  Require(ReadModPlan(game, "cn").StringCount() == 0,
          "incomplete table committed");
  std::error_code ec;
  fs::create_directory_symlink(b, a / "linked", ec);
  if (!ec) {
    Write(a / "config.toml", "include=['linked']");
    Require(ReadModPlan(game, "cn").roots.empty(), "followed directory link");
  }
}

// 不固定用户安装的模组或数目，保留安装目录变化后的可复验性。
void Installed(const fs::path& game) {
  auto plan = ReadModPlan(game, "cn");
  for (const auto& root : plan.roots)
    Require(root.is_absolute() && fs::is_directory(root),
            "invalid search root");
  for (const auto& include : plan.includes)
    Require(std::find(plan.roots.begin(), plan.roots.end(), include) !=
                plan.roots.end(),
            "base include missing");
  for (const auto& warning : plan.warnings)
    std::cout << warning << '\n';
  std::cout << "includes=" << plan.includes.size()
            << " roots=" << plan.roots.size()
            << " strings=" << plan.StringCount()
            << " warnings=" << plan.warnings.size() << '\n';
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Prefixes();
    Precedence();
    ExternalPriority();
    InvalidInput();
    if (argc == 2)
      Installed(argv[1]);
    std::cout << "mod plan OK\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
