#include "app/preferences.h"

#include <barrier>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

using namespace anydiva;
namespace fs = std::filesystem;

namespace {
// 固定读取原始字节，不让文件时间分辨率掩盖误覆盖或未知字段丢失。
std::string Bytes(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

// 同一配置用两个独立实例同时保存。一个提交后，另一个必须保留获胜者原文并返回明确错误。
void TestConflict(const fs::path& file) {
  Preferences first = Preferences::Load(file);
  Preferences second = Preferences::Load(file);
  first.pv = 832;
  second.pv = 268;
  std::barrier ready(2);
  bool a = false, b = false;
  {
    std::jthread other([&] {
      ready.arrive_and_wait();
      a = first.Save(file);
    });
    ready.arrive_and_wait();
    b = second.Save(file);
  }
  auto& stale = a ? second : first;
  if (a == b || stale.error.empty())
    throw std::runtime_error("Concurrent writers did not report one conflict");
  const auto selected = Preferences::Load(file);
  if (!selected.writable || selected.pv != (a ? 832 : 268))
    throw std::runtime_error("Concurrent winner was overwritten");
  const auto disk = Bytes(file);
  if (stale.Save(file) || Bytes(file) != disk)
    throw std::runtime_error("Stale retry replaced a newer version");
}
}  // namespace

int main() {
  auto check = [](bool value, const char* message) {
    if (!value)
      throw std::runtime_error(message);
  };
  const auto root =
      fs::temp_directory_path() /
      ("anydiva-preferences-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  check(fs::create_directory(root), "cannot create temporary folder");

  struct Cleanup {
    fs::path path;

    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  } cleanup{root};

  auto file = root / u8"用户设置🎵.json";
  auto check_only = Preferences::Load(file, true);
  check(!check_only.writable && !check_only.Save(file) && !fs::exists(file),
        "check-only settings wrote a file");

  Preferences p = Preferences::Defaults();
  p.rom_path = fs::path(u8"D:/音乐游戏/初音ミク🎵/rom");
  p.mods_path = fs::path(u8"数据/模组 一");
  p.mods_enabled = false;
  p.dlc_enabled = false;
  p.pv = 832;
  p.level = 4;
  p.branch = 2;
  p.auto_branch = true;
  p.alternate_track = 3;
  p.cast = "MIK:001,LUK:002";
  p.menu = "imgui";
  p.menu_language = "tw";
  p.view = "list";
  p.style = "ft";
  p.theme = 1;
  p.selector_theme = 2;
  p.play_mode = 2;
  p.no_fail = true;
  p.auto_preview = false;
  p.aa = 1;
  p.scale = 2;
  p.msaa = 4;
  p.offset = -37;
  p.offsets_by_pv = {{39, -150}, {832, 150}};
  p.rhythm_display = {false, false, .65f, 3};
  p.rhythm_display.assist = false;
  p.rhythm_display.clear_marks = 2;
  p.rhythm_display.rhythm_icons = 12;
  p.rhythm_display.vibration = false;
  p.rhythm_display.touch_vibration = true;
  p.rhythm_display.arcade_controller = true;
  p.rhythm_display.arcade_offset = 116;
  p.rhythm_display.sing_on_miss = false;
  p.custom_scope = 3;
  p.custom_vp = 9999999;
  p.cast_presets = {"MIK:001:33,-,LEN:002", "", "RIN:005:37"};
  p.hit_presets[2] = {4, 5, 6, 0, 3, 1};
  p.hits_by_pv[832] = {1, 0, 0, 1, 3, 4};
  p.owned_items = {0, 65535};
  p.owned_modules = {13, 40};
  p.rhythm_display.hit_selection = {24, 6, 17, 1, 5, 5};
  p.music_volume = .7f;
  p.sfx_volume = .3f;
  p.voice_volume = .8f;
  p.stage_volume = .4f;
  for (size_t i = 0; i < p.keys.size(); ++i)
    p.keys[i] = 100 + i;
  for (size_t i = 0; i < p.buttons.size(); ++i)
    p.buttons[i] = i + 1;
  p.playlist = {39, 45, 832};
  p.favorites = {832, 626, 999999};
  p.cast_by_pv[39] = "RIN:002";
  p.cast_by_pv[832] = "MIK:003,LEN:001";
  p.started_charts[39] = (1 << 2) | (1 << 4);
  p.track_by_pv[39] = 2;
  p.track_by_pv[832] = 4;
  check(!fs::exists(file), "test file unexpectedly exists");
  check(p.Save(file), "preferences save failed");
  auto q = Preferences::Load(file);
  check(q.error.empty() && q.writable && q.HasFile(),
        "valid preferences rejected");
  check(q.mods_path == p.mods_path && !q.mods_enabled && !q.dlc_enabled,
        "resource configuration was not persisted");
  // 重复保存不应再次刷盘，先回拨时间，避免测试误依赖操作系统的时间分辨率。
  fs::last_write_time(file, fs::last_write_time(file) - std::chrono::hours(2));
  auto modified = fs::last_write_time(file);
  check(q.Save(file) && fs::last_write_time(file) == modified,
        "Unchanged preferences were rewritten");
  check(q.rom_path == p.rom_path && q.pv == 832 && q.level == 4 &&
            q.branch == 2 && q.auto_branch && q.alternate_track == 3,
        "scalar settings mismatch");
  check(q.cast == p.cast && q.menu == p.menu && q.menu_language == "tw" &&
            q.view == p.view && q.style == p.style,
        "text settings mismatch");
  check(q.theme == 1 && q.selector_theme == 2 && q.play_mode == 2 &&
            !q.auto_preview,
        "menu settings mismatch");
  check(q.aa == 1 && q.scale == 2 && q.msaa == 4 && q.offset == -37,
        "quality settings mismatch");
  check(q.offsets_by_pv == p.offsets_by_pv && !q.rhythm_display.assist,
        "Per-song timing or assist did not round-trip");
  check(!q.rhythm_display.lyrics && !q.rhythm_display.hit_sounds &&
            q.rhythm_display.dim == .65f && q.rhythm_display.modifier == 3,
        "rhythm options mismatch");
  check(q.rhythm_display.clear_marks == 2 && !q.rhythm_display.vibration &&
            q.rhythm_display.touch_vibration,
        "operation settings lost");
  check(q.rhythm_display.rhythm_icons == 12, "melody icons lost");
  check(q.rhythm_display.arcade_controller &&
            q.rhythm_display.arcade_offset == 116 && q.offset == -37 &&
            !q.rhythm_display.sing_on_miss,
        "arcade timing or singing preference lost");
  check(q.custom_scope == 3 && q.cast_presets == p.cast_presets &&
            q.hit_presets == p.hit_presets && q.hits_by_pv == p.hits_by_pv &&
            q.custom_vp == 9999999 && q.owned_items == p.owned_items &&
            q.owned_modules == p.owned_modules,
        "custom presets, ownership or VP lost");
  check(q.rhythm_display.hit_selection == p.rhythm_display.hit_selection,
        "ROM sound IDs changed while hit sounds were disabled");
  check(std::abs(q.music_volume - .7f) < .001f &&
            std::abs(q.stage_volume - .4f) < .001f,
        "volume settings mismatch");
  check(q.keys == p.keys && q.buttons == p.buttons && q.playlist == p.playlist,
        "mapping settings mismatch");
  check(q.started_charts == p.started_charts, "chart history missing");
  check(q.favorites == p.favorites && q.no_fail,
        "favorites or no-fail preference missing");
  check(q.cast_by_pv == p.cast_by_pv && q.track_by_pv == p.track_by_pv,
        "per-song settings mismatch");
  auto invalid = q;
  invalid.offset = 999;
  check(!invalid.Save(file), "invalid preference was written");
  check(invalid.error.find("offset") != std::string::npos,
        "invalid preference error missing");
  // 失败时不得覆盖上一次保存的合法值，特别是滑块经计算后出现的非有限值。
  invalid = q;
  invalid.rhythm_display.dim = std::numeric_limits<float>::quiet_NaN();
  check(
      !invalid.Save(file) && Preferences::Load(file).rhythm_display.dim == .65f,
      "invalid dim replaced settings");
  for (int style : {-1, 13}) {
    invalid = q;
    invalid.rhythm_display.rhythm_icons = style;
    check(!invalid.Save(file) &&
              Preferences::Load(file).rhythm_display.rhythm_icons == 12,
          "invalid melody icons replaced the saved layout");
  }
  invalid = q;
  invalid.hit_presets[0][1] = 7;
  check(!invalid.Save(file), "invalid shared hit preset saved");
  invalid = q;
  invalid.hits_by_pv[832][2] = 18;
  check(!invalid.Save(file), "invalid song hit preset saved");
  invalid = q;
  invalid.owned_items.insert(-1);
  check(!invalid.Save(file), "negative accessory ID saved");
  invalid = q;
  invalid.rhythm_display.arcade_offset = 201;
  check(!invalid.Save(file), "out-of-range arcade offset saved");
  invalid = q;
  invalid.offsets_by_pv[39] = -151;
  check(!invalid.Save(file), "out-of-range song offset saved");
  invalid = q;
  invalid.offset = 151;
  check(!invalid.Save(file), "new full offset exceeded 150 ms");
  for (size_t i = 0; i < anydiva::kHitCounts.size(); ++i) {
    invalid = q;
    invalid.rhythm_display.hit_selection[i] = anydiva::kHitCounts[i];
    check(!invalid.Save(file) &&
              Preferences::Load(file).rhythm_display.hit_selection ==
                  p.rhythm_display.hit_selection,
          "invalid category ID replaced sound settings");
  }

  auto before = fs::file_size(file);
  check(!q.Save(file, true), "check mode wrote preferences");
  check(fs::file_size(file) == before, "check mode changed file");
  {
    std::ofstream out(file, std::ios::trunc);
    out << R"({"pv":999999999,"level":2})";
  }
  auto bad = Preferences::Load(file);
  check(!bad.error.empty() && !bad.writable, "corrupt preferences accepted");
  check(!bad.Save(file), "corrupt preferences overwritten");
  std::string preserved;
  {
    std::ifstream in(file);
    preserved.assign((std::istreambuf_iterator<char>(in)), {});
  }
  check(preserved.find("999999999") != std::string::npos,
        "corrupt file was replaced");
  fs::remove(file);
  auto missing = Preferences::Load(file);
  check(missing.error.empty() && missing.writable && !missing.HasFile() &&
            missing.mods_enabled && missing.dlc_enabled,
        "missing preferences not defaulted");
  check(missing.Save(file), "default preferences cannot be saved");
  auto defaults = Preferences::Load(file);
  check(defaults.writable && defaults.cast_by_pv.empty() &&
            defaults.track_by_pv.empty(),
        "empty per-PV maps rejected");
  auto write = [&](const std::string& bytes) {
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    check(bool(f << bytes), "could not create test input");
  };
  // 直接读取旧版两个 16 槽数组，单键保持原顺序。保存后组合键可独立写回。
  write(
      R"({"keys":[119,100,115,97,113,101,105,108,107,106,117,111,1073741904,1073741903,114,121],)"
      R"("buttons":[4,2,1,3,10,8,12,15,13,14,11,9,0,0,0,0]})");
  auto legacy_keys = Preferences::Load(file);
  check(legacy_keys.writable && legacy_keys.keys[0] == 119 &&
            legacy_keys.keys[15] == 121 && legacy_keys.buttons[11] == 9 &&
            !legacy_keys.keys[16] && !legacy_keys.buttons[37],
        "legacy 16-slot bindings not preserved");
  legacy_keys.keys[0] = 0;
  legacy_keys.keys[37] = 122;
  legacy_keys.buttons[16] = 4;
  legacy_keys.buttons[0] = 0;
  check(legacy_keys.Save(file), "cannot save expanded bindings");
  const auto expanded = Preferences::Load(file);
  check(expanded.keys == legacy_keys.keys &&
            expanded.buttons == legacy_keys.buttons,
        "empty or multi-press bindings lost on reload");
  write(R"({"keys":[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17]})");
  check(!Preferences::Load(file).writable, "truncated bindings accepted");
  write(
      "\xef\xbb\xbf"
      R"({"romPath":"D:/\u97f3\u4E50/\ud83c\udfb5","castByPv":{},"trackByPv":{},"other":[{},null]})");
  auto unicode = Preferences::Load(file);
  check(unicode.writable && unicode.rom_path == fs::path(u8"D:/音乐/🎵"),
        "escaped Unicode path failed");
  check(unicode.Save(file) &&
            Bytes(file).find(R"("other":[{},null])") != std::string::npos,
        "Saving settings discarded an unknown JSON value");
  write(R"({"future" : {"matrix":[null,true,"\u2605"]},"other":1.25E+1})");
  auto future = Preferences::Load(file);
  future.offset = 90;
  check(future.Save(file) && future.Save(file) &&
            Preferences::Load(file).offset == 90 &&
            Bytes(file).find(R"("future" : {"matrix":[null,true,"\u2605"]})") !=
                std::string::npos &&
            Bytes(file).find(R"("other":1.25E+1)") != std::string::npos,
        "Upcoming settings did not survive older-format saves");
  TestConflict(file);
  auto previous = Preferences::Load(file);
  write(R"({"broken":)");
  check(!previous.Save(file) && Bytes(file) == R"({"broken":)",
        "Damaged settings from another session were replaced");
  fs::remove(file);
  TestConflict(file);
#ifdef _WIN32
  auto marker = file;
  marker += L".saving";
  {
    std::ofstream held(marker);
    held << "already in use";
  }
  auto busy = Preferences::Load(file);
  busy.offset = 50;
  auto original = Bytes(file);
  check(!busy.Save(file) && Bytes(marker) == "already in use" &&
            Bytes(file) == original,
        "Busy preference marker was modified or ignored");
  fs::remove(marker);
  check(busy.Save(file) && busy.error.empty(), "Retry after busy save failed");
#endif
  write("{}");
  auto legacy = Preferences::Load(file);
  check(legacy.rhythm_display.vibration &&
            !legacy.rhythm_display.touch_vibration &&
            legacy.rhythm_display.assist && legacy.offsets_by_pv.empty() &&
            legacy.rhythm_display.clear_marks == 0 &&
            legacy.rhythm_display.rhythm_icons == 0 &&
            legacy.rhythm_display.sing_on_miss &&
            !legacy.rhythm_display.arcade_controller &&
            legacy.rhythm_display.arcade_offset == 0 &&
            legacy.custom_scope == 0 && legacy.hits_by_pv.empty() &&
            legacy.owned_items.empty() && legacy.owned_modules.empty(),
        "legacy operation defaults");
  check(legacy.rhythm_display.lyrics && legacy.rhythm_display.hit_sounds &&
            legacy.rhythm_display.hit_selection == anydiva::HitSelection{} &&
            legacy.rhythm_display.dim == 0.f &&
            legacy.rhythm_display.modifier == 0,
        "unset display options must preserve MV brightness");
  write(
      R"({"offset":-200,"arcadeOffsetMs":196,"offsetsByPv":{"1":0,"2":1},"pv":44})");
  auto migrated = Preferences::Load(file);
  check(migrated.writable && migrated.error.empty() &&
            migrated.offset == -150 &&
            migrated.rhythm_display.arcade_offset == 150 && migrated.pv == 44 &&
            migrated.offsets_by_pv.size() == 1 &&
            migrated.offsets_by_pv.at(2) == 1 && migrated.Save(file) &&
            Preferences::Load(file).offset == -150,
        "legacy offset migration failed");
  write(R"({"rhythmDim":0.35})");
  check(Preferences::Load(file).rhythm_display.dim == .35f,
        "explicit background dim overwritten by the new default");
  check(!legacy.no_fail && legacy.favorites.empty(),
        "legacy settings changed no-fail or favorites defaults");
  write(R"({"favorites":[625,219],"playlist":[625,625,44],"noFail":true})");
  auto lists = Preferences::Load(file);
  lists.playlist.clear();
  lists.play_mode = 0;
  check(lists.Save(file), "updates to playlist or mode failed");
  lists = Preferences::Load(file);
  check(lists.playlist.empty() &&
            lists.favorites == std::vector<int>({625, 219}) && lists.no_fail,
        "clearing playlist or changing mode altered independent preferences");
  check(Preferences::Load(file).writable &&
            Preferences::Load(file).selector_theme == -1,
        "Missing theme must use automatic BGM");
  for (auto invalid_json : {"",
                            R"({"pv":0x10})",
                            R"({"pv":01})",
                            R"({"offset":+1})",
                            R"({"offset":201})",
                            R"({"rhythmAssist":"true"})",
                            R"({"offsetsByPv":{"39":-151}})",
                            R"({"offsetsByPv":{"39":151}})",
                            R"({"offsetsByPv":{"39":0,"39":0}})",
                            R"({"offsetsByPv":{"39":1.5}})",
                            R"({"pv":1,"pv":2})",
                            R"({"selectorTheme":3})",
                            R"({"menuLanguage":"../cn"})",
                            R"({"lyrics":1})",
                            R"({"hitSounds":null})",
                            R"({"rhythmIcons":-1})",
                            R"({"rhythmIcons":13})",
                            R"({"rhythmIcons":3.5})",
                            R"({"arcadeController":4})",
                            R"({"arcadeOffsetMs":-201})",
                            R"({"singOnMiss":null})",
                            R"({"customScope":4})",
                            R"({"customVp":10000000})",
                            R"({"ownedItems":[1,1]})",
                            R"({"ownedModules":[65536]})",
                            R"({"castPresets":["",""]})",
                            R"({"hitPresets":[[],[],[]]})",
                            R"({"hitsByPv":{"44":[0,0,18,0,0,0]}})",
                            R"({"hitSelection":[0,0,0,0,0]})",
                            R"({"hitSelection":[0,0,0,0,0,0,0]})",
                            R"({"hitSelection":[0,7,0,0,0,0]})",
                            R"({"hitSelection":[0,0,-1,0,0,0]})",
                            R"({"hitSelection":[0,0,0,0.5,0,0]})",
                            R"({"favorites":[-1]})",
                            R"({"favorites":[1.5]})",
                            R"({"noFail":1})",
                            R"({"rhythmDim":-0.001})",
                            R"({"rhythmModifier":4})",
                            R"({"rhythmModifier":-1})",
                            R"({"rhythmDim":1.00000001})",
                            R"({"romPath":"\ud800"})",
                            R"({"romPath":"\u0000"})",
                            R"({"modsPath":"\u0000"})",
                            R"({"modsEnabled":1})",
                            R"({"dlcEnabled":"false"})",
                            R"({"pv":123,})",
                            "{\"cast\":\"\xff\"}"}) {
    write(invalid_json);
    auto damaged = Preferences::Load(file);
    check(!damaged.writable && !damaged.Save(file) && !damaged.error.empty(),
          "invalid data was accepted");
  }
  write("{\"future\":" + std::string(512, '[') + "1" + std::string(512, ']') +
        "}");
  check(!Preferences::Load(file).writable,
        "excessive JSON nesting not rejected");
  fs::remove(file);
  fs::create_directory(file);
  check(!p.Save(file) && fs::is_directory(file), "cannot replace a directory");
  for (const auto& entry : fs::directory_iterator(root))
    check(entry.path() == file, "temporary write file was leaked");
  std::cout
      << "Preferences: round-trip, no-op, unknown fields, conflicting writers, atomic write, "
         "corruption preservation and check mode passed\n";
}
