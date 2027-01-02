#include "app/arguments.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

#include "app/preferences.h"

namespace {
using namespace anydiva;
namespace fs = std::filesystem;

// 直接复用进程入口的解析器，不创建窗口、音频设备或配置文件。
Launch Parse(std::initializer_list<std::string> args) {
  std::vector<std::string> argv{"AnyDIVA"};
  argv.insert(argv.end(), args);
  return Launch::Parse(argv, fs::current_path(), fs::current_path());
}

// Release 构建也要报告失败，不能依赖被 NDEBUG 关闭的 assert。
void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

// 校验输入错误走参数诊断，不能在读取配置或初始化图形设备时才报错。
template <class F>
void Rejects(F&& attempt) {
  try {
    attempt();
  } catch (const std::invalid_argument&) {
    return;
  }
  throw std::runtime_error("Expected argument rejection");
}

void StoragePaths() {
  const auto home = fs::current_path() / "installation";
  const auto files = fs::current_path() / u8"私有存储";
  auto launch = Launch::Parse(std::vector<std::string>{"AnyDIVA"}, home, files);
  auto prefs = std::make_shared<Preferences>();
  prefs->rom_path = "rom";
  prefs->mods_path = "mods";
  launch.ApplyPreferences(prefs);
  const auto& options = launch.options;
  Require(options.home == home && options.DataDirectory() == files &&
              options.rom == home / "rom" && options.assets.mods_dir == home / "mods" &&
              options.output == files / "checks",
          "Data directory changed the resource base");
  const auto explicit_path = Parse({"--data-dir", "自定义 目录", "--audit-dsc"});
  const auto data = fs::current_path() / u8"自定义 目录";
  Require(explicit_path.options.DataDirectory() == data &&
              explicit_path.options.output == data / "checks",
          "Failed to resolve data directory");
  for (const auto& parsed : {Parse({"--output", "report", "--data-dir", "user"}),
                             Parse({"--data-dir", "user", "--output", "report"})})
    Require(parsed.options.output == fs::current_path() / "report",
            "Output option order changed the report path");
  Rejects([] { Parse({"--data-dir", ""}); });
  Rejects([] { Parse({"--data-dir", "--no-mods"}); });
  Rejects([&] {
    Launch::Parse(std::vector<std::string>{"AnyDIVA"}, home, "relative");
  });
}

// 原始运行时记录首拍可带非零倍率，且不保证相邻脚本秒差正好等于 M/60。
void MeasuredClock() {
  const auto file =
      "actor-clock-" +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()) +
      ".csv";
  auto write = [&](std::string_view text) {
    std::ofstream data(file, std::ios::binary);
    Require(bool(data << text), "Could not create clock fixture");
  };
  write(
      "\xef\xbb\xbfseq,M,ns,window\r\n0,2.937,0,0\r\n1,1.0332,17229000,1\r\n");
  const auto clock = Parse({"--frame-clock", file}).options;
  Require(clock.check && clock.mode == Mode::kMovie && clock.frames == 2 &&
              clock.frame_times == std::vector<double>({0., .017229}) &&
              clock.measured_ratios == std::vector<float>({2.937f, 1.0332f}),
          "Lost original frame clock values");
  Require(clock.camera_steps.empty(), "Unexpected legacy camera steps");
  write("ns,task_dt,M\n0,0,1\n17229000,0.017224,1.03\n");
  const auto measured = Parse({"--frame-clock", file}).options;
  Require(measured.camera_steps == std::vector<float>({0.f, .017224f}),
          "Camera step must not be inferred from M");
  Rejects([&] { Parse({"--frame-clock", file, "--frame-times", "1"}); });
  Rejects([&] { Parse({"--frame-times", "0", "--frame-clock", file}); });
  for (const auto* key : {"--samples", "--start", "--frames", "--capture-fps"})
    Rejects([&] { Parse({"--frame-clock", file, key, "2"}); });
  for (const auto* text :
       {"ns,M\n", "ns,ns,M\n0,0,1", "ns,m\n0,1", "ns,M\n0,1\n0,2", "ns,M\n-1,2",
        "ns,M\n0,nan", "ns,M\n0,0", "ns,M\n1,", "ns,M\n1,1,2", "ns,M\n2,1\n1,2",
        "ns,M,task_dt\n0,1,nan", "ns,M,task_dt\n0,1,-1",
        "ns,M,task_dt,task_dt\n0,1,0,1"}) {
    write(text);
    Rejects([&] { Parse({"--frame-clock", file}); });
  }
  fs::remove(file);
}

// 命令行未指定的字段来自用户偏好。选中合法的零值或第一个枚举值也算显式指定。
void TestPreferences() {
  auto prefs = std::make_shared<Preferences>();
  prefs->rom_path = "old";
  prefs->mods_path = fs::path(u8"资源/模组");
  prefs->dlc_enabled = false;
  prefs->menu_language = "tw";
  prefs->aa = 2;
  prefs->scale = 2;
  prefs->msaa = 4;
  prefs->branch = 2;
  prefs->auto_branch = true;
  prefs->style = "ft";
  prefs->offset = -125;
  auto saved = Parse({});
  saved.ApplyPreferences(prefs);
  const auto& a = saved.options;
  Require(a.rom == a.home / "old" &&
              a.assets.mods_dir == a.home / prefs->mods_path && !a.assets.dlc &&
              a.prefs == prefs && a.menu_language == "tw" &&
              a.assets.language == "tw" && !a.toon && a.auto_branch &&
              a.aa == 2 && a.scale == 2 && a.msaa == 4 && a.branch == 2 &&
              a.offset == -125,
          "Lost saved settings");
  auto override = Parse(
      {"--rom",           "原始资源", "--aa",     "mlaa",   "--style", "mm",
       "--offset",        "0",        "--msaa",   "0",      "--scale", "1",
       "--branch",        "success",  "--branch", "normal", "--menu",  "imgui",
       "--menu-language", "en"});
  override.ApplyPreferences(prefs);
  const auto& b = override.options;
  Require(b.rom == fs::path(u8"原始资源") && b.menu_language == "en" &&
              b.assets.language == "en" && b.toon && !b.aa && !b.scale &&
              !b.msaa && b.branch == 1 && !b.auto_branch && !b.offset &&
              b.menu == "imgui",
          "Preference replaced an explicit value");
  auto check = Parse({"--check-live", "--pv", "832", "--mute"});
  check.ApplyPreferences(prefs);
  Require(!check.Interactive() && !check.options.prefs &&
              check.options.mode == Mode::kLibrary &&
              check.options.action == "--check-live" &&
              check.options.rom == check.options.home / "old" &&
              check.options.assets.mods_dir == a.assets.mods_dir &&
              !check.options.assets.dlc && check.options.aa == -1,
          "Window check did not isolate mount settings");
  auto cli = Parse({"--cpk", "custom", "--no-mods", "--dlc", "--probe"});
  cli.ApplyPreferences(prefs);
  Require(cli.options.rom == "custom" && cli.options.assets.dlc &&
              !cli.options.assets.mods && cli.options.assets.mods_dir.empty() &&
              !cli.options.prefs,
          "CLI did not override read-only settings");
  prefs->mods_enabled = false;
  auto custom = Parse({"--mods", "custom"});
  custom.ApplyPreferences(prefs);
  Require(custom.options.assets.mods &&
              custom.options.assets.mods_dir.filename() == "custom",
          "Explicit mod root did not override config");
}

// 秒数按输入顺序保留，允许重复抽帧与反向定位。无 ROM 时也可独立确认程序版本。
void Actions() {
  auto mounted = Parse({"--cpk", "游戏", "--lang", "cn", "--no-mods",
                        "--no-dlc", "--where", "rom/pv_db.txt"});
  Require(mounted.explicit_rom && mounted.options.rom == fs::path(u8"游戏") &&
              !mounted.Interactive() && !mounted.options.assets.dlc &&
              !mounted.options.assets.mods &&
              mounted.options.assets.language == "cn" &&
              mounted.asset_query == "rom/pv_db.txt",
          "CPK selection");
  auto overlay = Parse({"--mods", "扩展", "--menu-language", "ja", "--dlc"});
  Require(overlay.options.assets.mods_dir.filename() == fs::path(u8"扩展") &&
              overlay.options.assets.mods &&
              overlay.options.assets.language == "base" &&
              overlay.options.assets.dlc,
          "Mod overlay and language");
  // 不同命令行拼写应当选择同一套 CPK 路由和菜单字符串。
  for (const auto* alias : {"--lang", "--menu-language"}) {
    for (const auto* jp : {"ja", "ja-JP", "JP", "base"}) {
      const auto ja = Parse({alias, jp});
      Require(ja.options.assets.language == "base" &&
                  ja.options.menu_language == "ja",
              "Japanese resource root and menu code");
    }
    Require(Parse({alias, "zh-Hant"}).options.assets.language == "tw" &&
                Parse({alias, "zh_CN"}).options.assets.language == "cn" &&
                Parse({alias, "DE-de"}).options.assets.language == "ge" &&
                Parse({alias, "ko"}).options.assets.language == "kr",
            "Language aliases differ between CLI and menu");
  }
  Rejects([] { Parse({"--lang", "../x"}); });
  Rejects([] { Parse({"--mods", ""}); });
  Require(Parse({}).options.menu_language.empty(), "Unspecified menu language");
  for (auto alias : {"cn", "zh-CN", "zh_HANS", "ZH"})
    Require(Parse({"--menu-language", alias}).options.menu_language == "cn",
            "Chinese ROM language alias");
  Require(Parse({"--menu-language", "ko-KR"}).options.menu_language == "kr",
          "Korean ROM language alias");
  Require(Parse({"--menu-language", "es"}).options.menu_language == "sp",
          "Spanish ROM language alias");
  Require(Parse({"--menu-language", "de"}).options.menu_language == "ge",
          "German ROM language alias");
  auto shot =
      Parse({"--samples", "12.25,0,12.25", "--offset", "-200", "--difficulty",
             "ex-extreme", "--style", "ft", "--cast", "MIK:001,RIN:001",
             "--debug-tab", "render", "--branch", "2"});
  const auto& o = shot.options;
  Require(o.samples == std::vector<double>({12.25, 0, 12.25}) &&
              o.offset == -150 && o.branch == 2 && o.check && !o.toon &&
              o.debug_tab == 13 && o.debug && o.mode == Mode::kMovie &&
              o.difficulty == "EX EXTREME" && o.cast == "MIK:001,RIN:001",
          "Sample option mismatch");
  const auto alternate =
      Parse({"--pv", "29", "--alternate-pv", "--samples", "11.6"}).options;
  Require(alternate.alternate_pv && alternate.pv == 29 && !o.alternate_pv &&
              alternate.mode == Mode::kMovie,
          "Alternate video selection leaked into the default MV request");
  const auto times = Parse({"--frame-times", "1,1.03,1.107"}).options;
  Require(!times.capture_each &&
              Parse({"--capture-each", "--frame-times", "1,1.0001"})
                  .options.capture_each &&
              Parse({"--frames", "3", "--capture-each"}).options.capture_each,
          "Sequential image export must be opt-in");
  Rejects([] { Parse({"--capture-each", "--samples", "1,2"}); });
  Rejects([] { Parse({"--capture-each"}); });
  Require(times.check && times.mode == Mode::kMovie && times.start == 1. &&
              times.frames == 3 && times.frame_times.back() == 1.107,
          "Recorded frame times");
  Require(Parse({"--meter-hz", "0"}).options.meter_hz == 0 &&
              Parse({"--meter-hz", "60"}).options.meter_hz == 60,
          "Exposure cadence mismatch");
  Require(Parse({"--frames", "2"}).options.capture_fps == 60 &&
              Parse({"--capture-fps", "29.97", "--frames", "32"})
                      .options.capture_fps == 29.97,
          "Sequential capture rate mismatch");
  Require(Parse({"--check-rhythm"}).options.mode == Mode::kPractice,
          "Practice check mode");
  const auto misses =
      Parse({"--check-misses", "--pv", "413", "--samples", "4"}).options;
  Require(misses.check && misses.mode == Mode::kRhythm && misses.replay_misses,
          "No-input capture mode");
  Rejects([] { Parse({"--check-misses", "--practice"}); });
  const auto paired = Parse({"--check-misses", "--samples", "1,2",
                             "--sample-steps", "0.03,0.06"})
                          .options;
  Require(paired.sample_steps == std::vector<double>({.03, .06}),
          "Capture clock");
  Rejects([] {
    Parse({"--check-misses", "--samples", "1,2", "--sample-steps", "0.03"});
  });
  Rejects([] {
    Parse({"--check-misses", "--samples", "1", "--sample-steps", "1.1"});
  });
  Rejects([] { Parse({"--samples", "1", "--sample-steps", "0.04"}); });
  const auto capture = Parse({"--samples", "18.583333", "--resolution",
                              "2560x1440", "--no-lyrics"})
                           .options;
  Require(capture.width == 2560 && capture.height == 1440 && !capture.lyrics,
          "GPU capture parameters");
  const auto optional = Parse({"--mod-lyrics", "--standard-cast"}).options;
  Require(optional.mod_lyrics && optional.standard_cast &&
              !capture.mod_lyrics && !capture.standard_cast,
          "External lyrics and standard outfits must be explicit");
  Rejects([] { Parse({"--cast", "MIK:001", "--standard-cast"}); });
  Require(Parse({"--audit-dsc"}).options.action == "--audit-dsc",
          "Audit entry");
  const auto follow = Parse({"--rhythm", "--branch", "auto"});
  Require(follow.options.mode == Mode::kRhythm && follow.options.auto_branch &&
              follow.options.branch == 1,
          "Automatic performance must start on the normal branch");
  Require(!Parse({"--check-branch"}).Interactive(),
          "Branch test must not use real preferences");
  std::ostringstream version;
  PrintUsage(version, true);
  Require(Parse({"--version"}).version &&
              version.str().starts_with("AnyDIVA ") &&
              version.str().find("--rom") == std::string::npos,
          "Version entry");
  Require(Parse({"--help"}).help && !Parse({"--help"}).Interactive(),
          "Help requires assets");
}

// 验证边界值和输出目录，测试过程不会实际创建任何目录。
void Invalid() {
  Rejects([] { Parse({"--menu-language", ""}); });
  Rejects([] { Parse({"--menu-language", "../cn"}); });
  Rejects([] { Parse({"--menu-language", "xx"}); });
  Rejects([] { Parse({"--rom", ""}); });
  Rejects([] { Parse({"--pv", "--mute"}); });
  Rejects([] { Parse({"--samples", "0,"}); });
  Rejects([] { Parse({"--samples", "nan"}); });
  Rejects([] { Parse({"--offset", "201"}); });
  Rejects([] { Parse({"--msaa", "3"}); });
  Rejects([] { Parse({"--resolution", "1280"}); });
  Rejects([] { Parse({"--resolution", "1280x0"}); });
  Rejects([] { Parse({"--resolution", "1920x1080px"}); });
  Rejects([] { Parse({"--scale", "3"}); });
  Rejects([] { Parse({"--frames", "42", "--samples", "2"}); });
  Rejects([] { Parse({"--frame-times", "1,0"}); });
  Rejects([] { Parse({"--frame-times", "1,1"}); });
  Rejects([] { Parse({"--frame-times", "1", "--frames", "2"}); });
  Rejects([] { Parse({"--frame-times", "1", "--samples", "2"}); });
  Rejects([] { Parse({"--frame-times", "1", "--start", "0"}); });
  Rejects([] { Parse({"--frame-times", "1", "--capture-fps", "30"}); });
  Rejects([] { Parse({"--frame-times", "1", "--rhythm"}); });
  Rejects([] { Parse({"--meter-hz", "31"}); });
  const auto trace = Parse({"--pv", "81", "--trace-playback", "300"});
  Require(!trace.Interactive() && !trace.options.check &&
              trace.options.mode == Mode::kMovie &&
              trace.options.trace_frames == 300,
          "Live trace must not override playback or save preferences");
  Rejects([] { Parse({"--trace-playback", "1"}); });
  auto sync = Parse({"--pv", "600", "--trace-sync", "--test-scale", "2"});
  Require(!sync.Interactive() && sync.options.trace_sync &&
              sync.options.Tracing() && !sync.options.check &&
              !sync.options.muted && sync.options.trace_volume == 1.f &&
              sync.options.clean &&
              sync.options.mode == Mode::kMovie && sync.options.test_scale == 2,
          "Full sync trace must use the live MV without user preferences");
  auto prefs = std::make_shared<Preferences>();
  prefs->stage_volume = .375f;
  sync.ApplyPreferences(prefs);
  auto silent = Parse({"--pv", "600", "--mute", "--trace-sync"});
  silent.ApplyPreferences(prefs);
  Require(!sync.options.prefs && !silent.options.prefs &&
              sync.options.trace_volume == prefs->stage_volume &&
              silent.options.muted && silent.options.trace_volume == 0.f,
          "Sync audio must respect stage volume and explicit mute");
  Require(sync.options.NeedsAudioOutput() && silent.options.NeedsAudioOutput() &&
              !Parse({"--pv", "600", "--mute"}).options.NeedsAudioOutput() &&
              !Parse({"--check-flow"}).options.NeedsAudioOutput(),
          "Muted sync needs a device before background song loading");
  Rejects([] { Parse({"--trace-sync"}); });
  Rejects([] { Parse({"--pv", "600", "--trace-sync", "--start", "1"}); });
  Rejects([] { Parse({"--pv", "600", "--trace-sync", "--backend", "noop"}); });
  Rejects(
      [] { Parse({"--pv", "600", "--trace-sync", "--trace-playback", "1"}); });
  Rejects([] { Parse({"--pv", "600", "--trace-sync", "--practice"}); });
  Rejects([] { Parse({"--pv", "600", "--trace-sync", "--test-scale", "3"}); });
  Rejects([] { Parse({"--test-scale", "2"}); });
  const auto fullscreen = Parse({"--pv", "1", "--trace-sync", "--fullscreen"});
  Require(fullscreen.options.fullscreen && !fullscreen.options.muted &&
              !fullscreen.Interactive() && !fullscreen.options.check,
          "Fullscreen trace must use visible live playback");
  const auto clicks = Parse({"--check-fullscreen-menu", "--test-scale", "2"});
  Require(clicks.options.check && !clicks.Interactive() &&
              clicks.options.mode == Mode::kLibrary && clicks.options.test_scale == 2 &&
              clicks.options.action == "--check-fullscreen-menu",
          "Fullscreen menu check must not save player preferences");
  Rejects([] { Parse({"--check", "--fullscreen"}); });
  Rejects([] { Parse({"--probe", "--fullscreen"}); });
  Rejects([] { Parse({"--check-fullscreen-menu", "--cpu-aet"}); });
  Rejects(
      [] { Parse({"--pv", "81", "--trace-playback", "2", "--frames", "2"}); });
  Rejects([] { Parse({"--pv", "81", "--trace-playback", "1", "--rhythm"}); });
  Rejects([] { Parse({"--capture-fps", "60"}); });
  Rejects([] { Parse({"--capture-fps", "nan", "--frames", "4"}); });
  Rejects([] { Parse({"--capture-fps", "0", "--frames", "4"}); });
  Rejects([] { Parse({"--capture-fps", "361", "--frames", "4"}); });
  Rejects([] { Parse({"--choose-rom", "--audit"}); });
  Rejects([] { Parse({"--rom", "rom", "--choose-rom"}); });
  const auto root = fs::current_path();
  Rejects([&] { ValidateOutput(root, root); });
  Rejects([&] { ValidateOutput(root / "absent" / ".." / "shots", root); });
  ValidateOutput(root.parent_path() / "checks", root);
  ValidateOutput(root / "checks", root, root);
  Rejects([&] { ValidateOutput(root / "rom", root, root); });
  Rejects([&] { ValidateOutput(root / "checks", root, root.parent_path()); });
}
}  // namespace

// 用与发行程序相同的 C++ 参数入口跑独立单元测试。
int main() {
  try {
    StoragePaths();
    MeasuredClock();
    TestPreferences();
    Actions();
    Invalid();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
