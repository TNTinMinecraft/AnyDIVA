#include "app/startup.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>

#include "actors/props.h"
#include "app/arguments.h"
#include "app/preferences.h"
#include "player/player.h"
#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "scene/stages.h"

namespace fs = std::filesystem;
using namespace anydiva;

// 环境、工作目录和祖先内故意存在可用资源。默认启动不能读到其中任何一份。
static void IsolateSearchPaths(const fs::path& root) {
  const auto outside = root / "Steam_DLC" / "rom";
  fs::create_directories(outside);
  std::ofstream(outside / "pv_db.txt") << "pv_004.song_name=Outside\n";
#ifdef _WIN32
  if (_wputenv_s(L"ANYDIVA_ROM", outside.c_str()) != 0 ||
      _wputenv_s(L"DIVAMEGAMIX_ROM", outside.c_str()) != 0)
#else
  if (setenv("ANYDIVA_ROM", outside.c_str(), 1) != 0 ||
      setenv("DIVAMEGAMIX_ROM", outside.c_str(), 1) != 0)
#endif
    throw std::runtime_error("could not configure startup test paths");

  Options options;
  options.home = root / "portable";
  fs::create_directory(options.home);
  const auto cwd = fs::current_path();
  fs::current_path(root);
  const auto probe = InspectStartup(options.home);
  fs::current_path(cwd);
  if (probe.Valid() || probe.candidates.size() != 1 ||
      !fs::equivalent(probe.requested, options.home))
    throw std::runtime_error(
        "Default inspection searched outside the EXE directory");
  try {
    (void)OpenLibrary(options);
    throw std::logic_error("Missing local library was accepted");
  } catch (const std::runtime_error& error) {
    if (std::string_view(error.what()).find("diva_main.cpk") ==
        std::string_view::npos)
      throw;
  }
  // CPK 在同目录优先，损坏时须保留原始错误，不换到旁边的解包库。
  fs::create_directory(options.home / "rom");
  std::ofstream(options.home / "rom" / "pv_db.txt")
      << "pv_005.song_name=Local\n";
  std::ofstream(options.home / "diva_main.cpk") << "broken";
  if (InspectStartup(options.home).Summary().find("Invalid CPK header") ==
      std::string::npos)
    throw std::runtime_error("Invalid local CPK was ignored");
  std::ofstream(options.home / "diva_main.cpk") << "CPK ";
  const auto package = InspectStartup(options.home);
  if (!package.Valid() || !fs::equivalent(package.resolved, options.home))
    throw std::runtime_error("Local CPK did not take precedence");
}

// 使用替身验证首次启动和重选，不创建窗口或碰触用户的偏好文件。
static void StartupSelection(const fs::path& root) {
  Launch request;
  auto& o = request.options;
  o.home = root / "app";
  o.data_dir = root / "data";
  fs::create_directory(o.home);
  o.prefs = std::make_shared<Preferences>();
  Rom library;
  StartupDialogs dialogs;
  dialogs.retry = [](const char* reason) -> bool {
    throw std::logic_error(reason);
  };
  dialogs.choose = [](const fs::path&) -> std::optional<fs::path> {
    return {};
  };
  if (MountStartupLibrary(request, library, dialogs) ||
      !o.prefs->rom_path.empty() || fs::exists(o.data_dir))
    throw std::runtime_error("First-run cancellation changed preferences");

  // 已有本地 ROM 时直接挂载，不将默认位置保存为绝对路径。
  const auto local = o.home / "rom";
  fs::create_directory(local);
  std::ofstream(local / "pv_db.txt") << "pv_001.song_name=Fixture\n";
  if (!MountStartupLibrary(request, library, dialogs) || !library.Find(1) ||
      !o.prefs->rom_path.empty())
    throw std::runtime_error("Local library triggered first-run setup");

  const auto missing = root / "offline";
  o.rom = o.prefs->rom_path = missing;
  dialogs.retry = [](const char* reason) {
    if (std::string_view(reason).find("offline") == std::string_view::npos)
      throw std::logic_error("Recovery dialog lost the configured path");
    return true;
  };
  if (MountStartupLibrary(request, library, dialogs) ||
      o.prefs->rom_path != missing || fs::exists(o.data_dir))
    throw std::runtime_error("Cancelling recovery changed preferences");
  dialogs.choose = [](const fs::path& initial) -> std::optional<fs::path> {
    return initial.parent_path() / "app";
  };
  if (!MountStartupLibrary(request, library, dialogs) ||
      o.prefs->rom_path != o.home || !fs::equivalent(o.rom, local))
    throw std::runtime_error("Recovery lost the selected parent directory");

  o.rom = missing;
  o.action = "--probe";
  try {
    MountStartupLibrary(request, library, dialogs);
    throw std::logic_error("Non-interactive launch opened a recovery dialog");
  } catch (const std::runtime_error& error) {
    if (std::string_view(error.what()).find("offline") ==
        std::string_view::npos)
      throw;
  }
}

// EXE、rom、mods 和 config.toml 放在同一目录。校验子目录不能丢掉同级模组顺序。
static void LocalMods(const fs::path& root) {
  const auto home = root / "local-mods";
  fs::create_directories(home / "rom");
  std::ofstream(home / "rom" / "pv_db.txt")
      << "pv_001.song_name=Base\npv_001.date=1\npv_001.bpm=120\n"
         "pv_001.song_name_reading=base\npv_001.song_file_name=rom/sound/test.ogg\n";
  std::ofstream(home / "config.toml") << "priority = [\"B\", \"A\"]\n";
  for (auto id : {"A", "B"}) {
    const auto mod = home / "mods" / id;
    fs::create_directories(mod / "rom");
    std::ofstream(mod / "config.toml") << "enabled = true\ninclude = [\".\"]\n";
    std::ofstream(mod / "rom" / "probe.txt") << id;
  }
  Options settings;
  settings.home = home;
  auto library = OpenLibrary(settings);
  char value = 0;
  AssetInput file(library.Local("probe.txt"));
  if (!library.mount || !file.get(value) || value != 'B' ||
      !fs::equivalent(library.source, home))
    throw std::runtime_error("Sibling data mods lost their configured order");
  settings.rom.clear();
  settings.assets.mods = false;
  auto plain = OpenLibrary(settings);
  if (plain.mount || AssetIsFile(plain.Local("probe.txt")))
    throw std::runtime_error("Disabled sibling mod was still mounted");
}

// 无论失效路径来自配置还是参数，不允许在解析失败后改挂其他目录。
static void MalformedPreference(const fs::path& root) {
  const auto stale = root / "bad-library";
  fs::create_directory(stale);
  std::ofstream(stale / "pv_db.txt") << "not a valid PV entry\n";
  Options opts;
  opts.home = root;
  opts.rom = stale;
  for (bool explicit_rom : {true, false}) {
    try {
      (void)OpenLibrary(opts, explicit_rom);
      throw std::logic_error("Invalid path silently selected another source");
    } catch (const std::runtime_error& error) {
      if (std::string_view(error.what()).find("bad-library") ==
              std::string_view::npos ||
          opts.rom != stale)
        throw std::runtime_error("Startup failure hid or changed the path");
    }
  }
}

// 只复制三个小型舞台包到临时目录。使用原始曲库索引，所有模拟损坏操作仅作用于临时副本。
static void StageRecovery(Rom rom, const fs::path& temp) {
  const fs::path mounted = temp / "stage-test";
  fs::create_directories(mounted / "objset");
  auto put = [&](const fs::path& source, bool damage = false) {
    const auto destination = mounted / "objset" / source.filename();
    std::ofstream out(destination, std::ios::binary | std::ios::trunc);
    if (damage)
      out << "bad";
    else
      out << std::ifstream(source, std::ios::binary).rdbuf();
    if (!out)
      throw std::runtime_error("Failed to stage test archive");
  };
  const auto first = rom.StagePath("STGPV001S01");
  const auto second = rom.StagePath("STGPV001S02");
  const auto third = rom.StagePath("STGPV001S03");
  if (first.empty() || second.empty() || third.empty())
    throw std::runtime_error("PV001 stages unavailable");
  put(first);
  put(second, true);
  put(third);
  rom.root = mounted;
  Song song;
  song.id = 1;
  song.fields = {{1, "STGPV001S01"}, {2, "STGPV001S02"}, {3, "STGPV001S03"}};
  ChartTimeline tl;
  tl.fields = {{0, 1}, {1, 2}, {2, 3}, {3, 1}};
  // 本地变体在构造后立即销毁，后续同步读取、异步预取均须使用 Stages 自己的副本。
  auto create = [&] {
    CastEffects effects(rom, song, {});
    return Stages(rom, song, tl, &effects);
  };
  auto stages = create();
  auto initial = stages.Sample(.25);
  if (!initial || stages.name != "STGPV001S01")
    throw std::runtime_error("First stage failed");
  std::size_t base = initial->scene.stream_bytes;
  for (const auto& batch : initial->scene.batches)
    base += batch.vertices.size() * sizeof(SceneVertex) +
            batch.indices.size() * sizeof(std::uint32_t);
  for (const auto& image : initial->scene.images)
    if (!image.revision)
      base += image.rgba.size();
  if (stages.Bytes() <= base)
    throw std::runtime_error("Static texture mipmaps omitted from residency");
  // 同步查询兼作后台预取的确定性等待点，不用 sleep 猜测读取耗时。
  if (stages.Sample(1.25, true) || !stages.name.empty() ||
      stages.error.find("STGPV001S02") == std::string::npos)
    throw std::runtime_error("Synchronous seek hid the damaged package");
  auto previous = stages.Sample(1.25);
  if (!previous || previous->sampled_at != .25 ||
      stages.name != "STGPV001S01" || stages.error.empty())
    throw std::runtime_error(
        "A failed cut discarded the previous scene or advanced its clock");
  put(second);
  if (!stages.Sample(1.25, true) || !stages.error.empty() ||
      stages.name != "STGPV001S02")
    throw std::runtime_error(
        "Same-time synchronous retry ignored repaired stage");
  if (stages.Cached() != 2)
    throw std::runtime_error("Stage recovery duplicated a resident scene");

  // 再以全新会话走异步入口。返回上一场只切换时钟，重入后须允许重新发起读取。
  put(second, true);
  auto live = create();
  if (!live.Sample(0, true) || live.Sample(1.5, true) || live.error.empty())
    throw std::runtime_error("Damaged archive bypassed the stage loader");
  put(second);
  if (!live.Sample(.5, true) || !live.Sample(1.5) || !live.error.empty())
    throw std::runtime_error("Stale stage error blocked async retry");
  if (!live.Sample(1.5, true) || !live.error.empty() ||
      live.name != "STGPV001S02" || live.Cached() != 2)
    throw std::runtime_error("Repaired archive not retried after re-entry");

  // 先预取第二舞台，立刻跨过它。已经过期的任务不得排挤所需场景或破坏其时间戳。
  auto jumps = create();
  if (!jumps.Sample(0) || !jumps.Sample(2.25, true) ||
      jumps.name != "STGPV001S03" || jumps.Cached() != 2 ||
      !jumps.error.empty())
    throw std::runtime_error("Stale prefetch survived a seek");
  if (!jumps.Sample(3.25, true) || jumps.name != "STGPV001S01" ||
      jumps.Cached() != 2)
    throw std::runtime_error(
        "Returning to the first scene replaced a cached package");
  // 析构时预取可能尚未返回，退出后才允许根目录清理。
  for (int i = 0; i < 3; ++i) {
    auto cancel = create();
    if (!cancel.Sample(0))
      throw std::runtime_error("Stage startup failed during rapid leave");
  }
  std::cout
      << "PV001 stage recovery, stale prefetch and rapid release passed\n";
}

// 基础路径检查只依赖临时文件；提供 ROM 时另跑真实归档加载与切场测试。
int main(int argc, char** argv) try {
#ifdef ANYDIVA_TEST_NO_PICKER
  try {
    ChooseRomDirectory();
    throw std::logic_error("Unsupported picker treated as a cancelled dialog");
  } catch (const std::runtime_error& error) {
    const std::string text = error.what();
    if (text.find("--rom") == text.npos || text.find("--cpk") == text.npos)
      throw;
  }
#endif
  const auto root =
      fs::temp_directory_path() /
      ("anydiva-startup-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(root))
    throw std::runtime_error("cannot create startup test directory");

  struct Cleanup {
    fs::path path;

    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  } cleanup{root};

  IsolateSearchPaths(root);
  StartupSelection(root);
  const auto separate = InspectStartup(root, {}, root / "private");
  if (separate.Valid() || separate.Summary().find("private") == std::string::npos)
    throw std::runtime_error("Missing ROM diagnostic lost the data directory");
  LocalMods(root);
  fs::create_directory(root / "rom");
  std::ofstream(root / "rom" / "pv_db.txt") << "pv_001.song_name=Local\n";
  auto report = InspectStartup(root);
  if (!report.Valid() || !fs::equivalent(report.resolved, root / "rom"))
    throw std::runtime_error("local rom directory not selected");
  Options local;
  local.home = root;
  const auto local_rom = OpenLibrary(local);
  if (!local_rom.Find(1) || local_rom.Find(4))
    throw std::runtime_error("Mounted an unrelated library");
  local.data_dir = root / "rom" / "private";
  try {
    (void)OpenLibrary(local);
    throw std::logic_error("Data directory inside mounted ROM accepted");
  } catch (const std::invalid_argument& error) {
    const std::string_view message = error.what();
    if (message.find("--data-dir") == message.npos || fs::exists(local.data_dir))
      throw;
  }
  local.data_dir = root / "private";
  if (!OpenLibrary(local).Find(1) || fs::exists(local.data_dir))
    throw std::runtime_error("Opening a ROM touched its sibling data directory");

  const auto nested = root / u8"已解包の音楽🎵";
  fs::create_directories(nested / "rom");
  std::ofstream(nested / "rom" / "pv_db.txt") << "pv_002.song_name=Two\n";
  std::ofstream(nested / "rom" / "dlc1_pv_db.txt")
      << "pv_003.song_name=Three\n";
  std::ofstream(nested / "rom" / "stage_data.bin") << "bad";
  std::ofstream(nested / "pv_db.txt");
  report = InspectStartup(root, nested);
  if (!report.Valid() || !report.nested)
    throw std::runtime_error("nested ROM discovery failed");
  if (report.warnings.empty() ||
      report.Summary().find("pv_field.txt") == std::string::npos)
    throw std::runtime_error("optional ROM tables not diagnosed");
  Options recovery;
  recovery.rom = nested;
  if (!RecoverRom(recovery, root, false) || recovery.rom != report.resolved)
    throw std::runtime_error("recovery lost Unicode path");
  const auto partial = OpenLibrary(recovery, true);
  if (!partial.Find(2) || !partial.Find(3) || partial.stage_count != 0 ||
      partial.warnings.empty())
    throw std::runtime_error(
        "corrupt stage index blocked base and DLC song discovery");

  const auto missing = root / "missing";
  report = InspectStartup(root, missing);
  if (report.Valid() || report.errors.empty())
    throw std::runtime_error("missing ROM was accepted");

  fs::create_directory(missing);
  std::ofstream(missing / "pv_db.txt");
  if (InspectStartup(root, missing).Valid())
    throw std::runtime_error("empty index accepted");
  recovery.rom = missing;
  if (RecoverRom(recovery, root, false))
    throw std::runtime_error("accepted invalid explicit path");
  recovery.rom.clear();
  try {
    OpenLibrary(recovery, true);
    throw std::runtime_error("explicit empty --rom accepted");
  } catch (const std::invalid_argument&) {
  }
  MalformedPreference(root);
  if (argc > 1) {
    auto actual = InspectStartup(root, argv[1]);
    if (!actual.Valid() || !actual.warnings.empty())
      throw std::runtime_error(actual.Summary());
    recovery.rom = actual.resolved;
    auto library = OpenLibrary(recovery, true);
    std::cout << actual.Summary() << " / " << library.songs.size()
              << " songs / " << library.stage_count << " stages\n";
    StageRecovery(std::move(library), root);
  }
  std::cout
      << "Startup preflight, nested ROM and recovery diagnostics passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "startup_test: " << error.what() << '\n';
  return 1;
}
