#include "app/arguments.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <ostream>
#include <stdexcept>

#include "app/preferences.h"
#include "menu/menu_language.h"
#include "platform/number.h"
#include "platform/platform.h"

namespace anydiva {
namespace fs = std::filesystem;

namespace {
// from_chars 不依赖区域设置。要求完整消费输入，拒绝 NaN、越界和带尾缀的数值。
template <class T>
T Number(std::string_view value, T min, T max) {
  T x{};
  auto [ptr, error] =
      platform::FromChars(value.data(), value.data() + value.size(), x);
  if (error != std::errc{} || ptr != value.data() + value.size() ||
      !(x >= min && x <= max))
    throw std::invalid_argument("Invalid number: " + std::string(value));
  return x;
}

// --samples 可按任意顺序重复时刻，以便复测回跳。空项会触发同样的数值校验。
void AppendSamples(std::vector<double>& samples, std::string_view times) {
  for (;;) {
    auto end = times.find(',');
    samples.push_back(Number<double>(times.substr(0, end), 0, 36000));
    if (end == std::string_view::npos)
      return;
    times.remove_prefix(end + 1);
  }
}

// 原版时钟表只取 ns 和 M 两列。数值表不接受带引号的字段，防止嵌入的
// 逗号改变列号。多余观测列不参与求解，尤其不读取骨骼、曝光和恢复值。
std::vector<std::string_view> ClockFields(std::string_view line) {
  if (line.ends_with('\r'))
    line.remove_suffix(1);
  if (line.find('"') != line.npos)
    throw std::invalid_argument("Expected unquoted frame clock CSV");
  std::vector<std::string_view> result;
  for (;;) {
    const auto comma = line.find(',');
    result.push_back(line.substr(0, comma));
    if (comma == line.npos)
      return result;
    line.remove_prefix(comma + 1);
  }
}

// 实测首帧倍率可非零。保留所有原始采样，不插入估计值、不排序或跳过坏行。
void ReadFrameClock(const fs::path& path, Options& options) {
  if (!options.frame_times.empty())
    throw std::invalid_argument("Choose one frame clock");
  std::ifstream input(path);
  std::string header;
  if (!std::getline(input, header))
    throw std::invalid_argument("Cannot read frame clock header");
  if (header.starts_with("\xef\xbb\xbf"))
    header.erase(0, 3);
  const auto labels = ClockFields(header);
  const auto column = [&](std::string_view name) {
    if (std::count(labels.begin(), labels.end(), name) != 1)
      throw std::invalid_argument("Missing or ambiguous frame clock column");
    return std::find(labels.begin(), labels.end(), name) - labels.begin();
  };
  const auto time = column("ns"), ratio = column("M");
  // 原版的相机步长来自单独重启的计时器。旧记录仅有累计时间和演员倍率。
  const bool has_camera =
      std::find(labels.begin(), labels.end(), "task_dt") != labels.end();
  const auto camera = has_camera ? column("task_dt") : 0;
  std::int64_t last_ns = -1;
  for (std::string line; std::getline(input, line);) {
    const auto fields = ClockFields(line);
    if (fields.size() != labels.size() || options.frame_times.size() >= 36000)
      throw std::invalid_argument("Invalid frame clock size");
    const auto ns = Number<std::int64_t>(fields[time], 0, 36000000000000LL);
    const float step = Number<float>(fields[ratio], 0, 60);
    if (ns <= last_ns || step <= 0.f)
      throw std::invalid_argument(
          "Frame clock requires increasing ns and positive M");
    options.frame_times.push_back(static_cast<double>(ns) / 1.e9);
    options.measured_ratios.push_back(step);
    if (has_camera)
      options.camera_steps.push_back(Number<float>(fields[camera], 0, 60));
    last_ns = ns;
  }
  if (input.bad() || options.frame_times.empty())
    throw std::invalid_argument("Invalid or empty frame clock");
}

// 保留本地的难度显示名称，同时接受 EX、ex-extreme 与 ex_extreme 等命令行拼写。
std::string Difficulty(std::string name) {
  for (char& c : name) {
    if (c == '-' || c == '_')
      c = ' ';
    else if (c >= 'a' && c <= 'z')
      c -= 32;
  }
  return name == "EX" || name == "EXEXTREME" ? "EX EXTREME" : name;
}

// 多个命令共享相同的值读取、选项编号和错误提示。参数引用只在 parse 期间有效。
class Argument {
  std::span<const std::string> argv_;
  size_t& i_;
  std::string_view key_;

 public:
  // 调用者循环拥有下标。仅消费带值参数时向后多走一个位置。
  Argument(std::span<const std::string> argv, size_t& i)
      : argv_(argv), i_(i), key_(argv[i]) {}

  // 负数是合法取值。遇到下一条长选项则报告上一项缺少参数。
  const std::string& Value() const {
    if (i_ + 1 == argv_.size() || argv_[i_ + 1].starts_with("--"))
      throw std::invalid_argument("Missing value for " + std::string(key_));
    return argv_[++i_];
  }

  // 路径保留非 ASCII 字符，空路径不能解释为当前目录。
  fs::path Path() const {
    const auto& v = Value();
    if (v.empty())
      throw std::invalid_argument("Empty path for " + std::string(key_));
    return fs::path(std::u8string(v.begin(), v.end()));
  }

  // 与 ImGui 对应枚举使用相同的零起始下标。
  int Index(std::initializer_list<std::string_view> choices) const {
    const auto& v = Value();
    const auto it = std::find(choices.begin(), choices.end(), v);
    if (it == choices.end())
      throw std::invalid_argument("Invalid " + std::string(key_) +
                                  " value: " + v);
    return static_cast<int>(it - choices.begin());
  }
};

// 只处理不带值的显示开关，返回 false 交由其它参数组处理。
bool DisplayFlag(Options& o, std::string_view key) {
  if (key == "--mute")
    o.muted = true;
  else if (key == "--fullscreen")
    o.fullscreen = true;
  else if (key == "--debug")
    o.debug = true;
  else if (key == "--debug-rig")
    o.rig = true;
  else if (key == "--magnifier")
    o.magnifier = true;
  else if (key == "--clean")
    o.clean = true;
  else if (key == "--mod-lyrics")
    o.mod_lyrics = true;
  else if (key == "--standard-cast")
    o.standard_cast = true;
  else if (key == "--no-lyrics")
    o.lyrics = false;
  else if (key == "--cpu-aet")
    o.cpu_aet = true;
  else if (key == "--pipeline")
    o.pipeline = true;
  else if (key == "--buffers")
    o.buffers = o.pipeline = true;
  else if (key == "--mm-sss")
    o.mm_sss = true;
  else if (key == "--inspect-fx")
    o.inspect_fx = o.pipeline = true;
  else if (key == "--no-actors")
    o.actors = false;
  else if (key == "--no-stage")
    o.stage = false;
  else if (key == "--no-video")
    o.video = false;
  else if (key == "--no-aet")
    o.aet = false;
  else
    return false;
  return true;
}

// 解析播放器模式、抽帧和审计。--samples 与节奏模式可组合以检查 HUD。
bool PlaybackOption(Options& o, std::string_view key, const Argument& arg) {
  if (key == "--play") {
    if (o.mode == Mode::kLibrary)
      o.mode = Mode::kMovie;
  } else if (key == "--rhythm" || key == "--practice") {
    o.mode = key == "--rhythm" ? Mode::kRhythm : Mode::kPractice;
  } else if (key == "--capture-each") {
    o.capture_each = true;
  } else if (key == "--test-scale") {
    o.test_scale = Number<int>(arg.Value(), 1, 2);
  } else if (key == "--trace-playback" || key == "--trace-sync") {
    if (key == "--trace-sync")
      o.trace_sync = true;
    else
      o.trace_frames = Number<int>(arg.Value(), 1, 36000);
    if (o.mode == Mode::kLibrary)
      o.mode = Mode::kMovie;
  } else if (key == "--frame-times" || key == "--frame-clock") {
    if (key == "--frame-clock")
      ReadFrameClock(arg.Path(), o);
    else {
      if (!o.measured_ratios.empty())
        throw std::invalid_argument("Choose one frame clock");
      AppendSamples(o.frame_times, arg.Value());
    }
    if (o.mode == Mode::kLibrary)
      o.mode = Mode::kMovie;
    o.check = true;
  } else if (key == "--sample-steps") {
    AppendSamples(o.sample_steps, arg.Value());
  } else if (key == "--check-misses") {
    o.mode = Mode::kRhythm;
    o.check = o.replay_misses = true;
  } else if (DesktopCheck(key)) {
    o.action = key;
    o.check = true;
  } else if (key == "--frames" || key == "--check" ||
             key == "--check-library" || key == "--check-rhythm" ||
             key == "--samples") {
    o.check = true;
    if (key == "--check-rhythm") {
      o.mode = Mode::kPractice;
      if (!o.pv)
        o.pv = 832;
    } else if (key != "--check-library" && o.mode == Mode::kLibrary)
      o.mode = Mode::kMovie;
    if (key == "--frames")
      o.frames = Number<int>(arg.Value(), 1, 36000);
    if (key == "--samples")
      AppendSamples(o.samples, arg.Value());
  } else if (key == "--probe" || key == "--audit" || key == "--audit-dsc" ||
             key == "--audit-loading" || key == "--camera-track" ||
             key == "--audit-rhythm")
    o.action = key;
  else
    return false;
  return true;
}
}  // namespace

bool DesktopCheck(std::string_view action) {
  return action == "--check-controls" || action == "--check-menu" ||
         action == "--check-fullscreen-menu" ||
         action == "--check-branch" || action == "--check-flow" ||
         action == "--check-live" || action == "--check-reload";
}

Launch Launch::Parse(std::span<const std::string> argv, const fs::path& home,
                     const fs::path& data_dir) {
  Launch launch;
  auto& o = launch.options;
  bool explicit_capture_fps = false;
  bool explicit_start = false;
  o.home = home;
  o.data_dir = data_dir;
  for (size_t i = 1; i < argv.size(); ++i) {
    const auto& key = argv[i];
    const Argument arg(argv, i);
    if (key == "--help" || key == "-h") {
      launch.help = true;
      return launch;
    }
    if (key == "--version") {
      launch.version = true;
      return launch;
    }
    if (DisplayFlag(o, key) || PlaybackOption(o, key, arg))
      continue;
    if (key == "--rom" || key == "--cpk") {
      o.rom = arg.Path();
      launch.explicit_rom = true;
    } else if (key == "--where") {
      launch.asset_query = arg.Value();
      if (launch.asset_query.empty())
        throw std::invalid_argument("--where requires a ROM path");
    } else if (key == "--mods") {
      launch.has_mods_ = true;
      o.assets.mods = true;
      o.assets.mods_dir = fs::absolute(arg.Path());
    } else if (key == "--no-mods") {
      launch.has_mods_ = true;
      o.assets.mods = false;
      o.assets.mods_dir.clear();
    } else if (key == "--no-dlc" || key == "--dlc") {
      launch.has_dlc_ = true;
      o.assets.dlc = key == "--dlc";
    } else if (key == "--lang" || key == "--menu-language") {
      // 资源根使用 base，菜单使用 ja，字符串表在 lang2/jp 下。两个入口共用归一化。
      o.menu_language = MenuLanguageCode(arg.Value());
      if (o.menu_language.empty())
        throw std::invalid_argument(
            "Expected language ja|base|cn|tw|en|fr|ge|it|kr|sp");
      o.assets.language = o.menu_language == "ja" ? "base" : o.menu_language;
    } else if (key == "--choose-rom")
      launch.choose_rom = true;
    else if (key == "--data-dir")
      o.data_dir = fs::absolute(arg.Path());
    else if (key == "--output")
      o.output = fs::absolute(arg.Path());
    else if (key == "--font")
      o.font = arg.Path();
    else if (key == "--resolution") {
      o.explicit_resolution = true;
      const std::string_view size = arg.Value();
      const auto x = size.find_first_of("xX");
      if (x == size.npos)
        throw std::invalid_argument("--resolution WIDTHxHEIGHT");
      o.width = Number<int>(size.substr(0, x), 920, 7680);
      o.height = Number<int>(size.substr(x + 1), 560, 4320);
    } else if (key == "--pv")
      o.pv = Number<int>(arg.Value(), 0, 999999);
    else if (key == "--offset") {
      // 旧命令行接受到 ±200，兼容其语法，应用时统一使用原版的单项边界。
      o.offset = ClampTimingMs(Number<int>(arg.Value(), -200, 200));
      launch.has_offset_ = true;
    } else if (key == "--msaa") {
      o.msaa = Number<int>(arg.Value(), 0, 4);
      if (o.msaa % 2)
        throw std::invalid_argument("--msaa 0|2|4");
      launch.has_msaa_ = true;
    } else if (key == "--backend" || key == "--renderer")
      o.backend = arg.Value();
    else if (key == "--alternate-pv")
      o.alternate_pv = true;
    else if (key == "--branch") {
      const auto& v = arg.Value();
      o.auto_branch = v == "auto";
      if (o.auto_branch || v == "normal" || v == "1")
        o.branch = 1;
      else if (v == "success" || v == "2")
        o.branch = 2;
      else
        throw std::invalid_argument("--branch normal|success|auto");
      launch.has_branch_ = true;
    } else if (key == "--difficulty")
      o.difficulty = Difficulty(arg.Value());
    else if (key == "--style") {
      o.toon = arg.Index({"mm", "ft"}) == 0;
      launch.has_style_ = true;
    } else if (key == "--cast")
      o.cast = arg.Value();
    else if (key == "--menu")
      o.menu = arg.Index({"rom", "imgui"}) ? "imgui" : "rom";
    else if (key == "--aa")
      o.aa = arg.Index({"mlaa", "fxaa", "off"});
    else if (key == "--scale")
      o.scale = arg.Index({"1", "1.5", "2"});
    else if (key == "--debug-tab") {
      o.debug = true;
      o.debug_tab =
          arg.Index({"playback", "skeleton", "camera", "light", "layers",
                     "events", "assets", "dsc", "overlay", "performance",
                     "physics", "judgement", "seek", "render"});
    } else if (key == "--meter-hz") {
      o.meter_hz = Number<int>(arg.Value(), 0, 60);
      if (o.meter_hz != 0 && o.meter_hz != 30 && o.meter_hz != 60)
        throw std::invalid_argument("--meter-hz requires 0, 30 or 60");
    } else if (key == "--capture-fps") {
      explicit_capture_fps = true;
      o.capture_fps = Number<double>(arg.Value(), 5, 360);
    } else if (key == "--start") {
      explicit_start = true;
      o.start = Number<double>(arg.Value(), 0, 36000);
    } else if (key == "--omit")
      o.omit = arg.Value();
    else
      throw std::invalid_argument("Unknown argument: " + key + " (see --help)");
  }
  if (o.replay_misses && (o.mode != Mode::kRhythm || !o.action.empty()))
    throw std::invalid_argument("--check-misses requires rhythm capture");
  if (!o.sample_steps.empty() &&
      (!o.action.empty() ||
       (o.mode != Mode::kRhythm && o.mode != Mode::kPractice) ||
       o.sample_steps.size() != o.samples.size() ||
       std::any_of(o.sample_steps.begin(), o.sample_steps.end(),
                   [](double step) { return step > 1.; })))
    throw std::invalid_argument(
        "--sample-steps needs one 0..1 second step per rhythm sample");
  if (!o.frame_times.empty()) {
    if (o.frames || explicit_capture_fps || explicit_start ||
        !o.samples.empty() || !o.action.empty() || o.mode != Mode::kMovie)
      throw std::invalid_argument(
          "Frame clock requires standalone MV playback");
    const auto& times = o.frame_times;
    if (times.size() > 36000 ||
        std::adjacent_find(times.begin(), times.end(), [](double a, double b) {
          return a >= b;
        }) != times.end())
      throw std::invalid_argument(
          "--frame-times needs up to 36000 strictly increasing times");
    o.start = times.front();
    o.frames = static_cast<int>(times.size());
  }
  if (o.Tracing() &&
      (o.check || !o.action.empty() || !launch.asset_query.empty() ||
       o.mode != Mode::kMovie || !o.pv))
    throw std::invalid_argument("Live traces require standalone --pv ID");
  if (o.trace_sync) {
    if (o.trace_frames || explicit_start || o.backend == "noop")
      throw std::invalid_argument(
          "--trace-sync requires a full MV on a graphics device");
    if (o.muted)
      o.trace_volume = 0.f;
    o.clean = true;
  }
  if (o.test_scale && !o.Tracing() && o.action != "--check-live" &&
      o.action != "--check-fullscreen-menu")
    throw std::invalid_argument(
        "--test-scale requires a trace, --check-live or --check-fullscreen-menu");
  if (o.action == "--check-fullscreen-menu" && o.cpu_aet)
    throw std::invalid_argument(
        "--check-fullscreen-menu needs GPU menu tiles, omit --cpu-aet");
  if (o.fullscreen &&
      (o.check || !o.action.empty() || !launch.asset_query.empty()))
    throw std::invalid_argument(
        "--fullscreen requires a visible player or live trace");
  if (o.capture_each && !o.frames)
    throw std::invalid_argument("--capture-each requires sequential playback");
  if (explicit_capture_fps && !o.frames)
    throw std::invalid_argument("--capture-fps requires --frames");
  if (o.frames &&
      (!o.action.empty() || !o.samples.empty() || o.mode != Mode::kMovie))
    throw std::invalid_argument(
        "--frames requires MV playback, without --samples");
  if (o.standard_cast && !o.cast.empty())
    throw std::invalid_argument("Use --cast or --standard-cast, not both");
  if (launch.choose_rom && (!launch.Interactive() || launch.explicit_rom))
    throw std::invalid_argument("Use --choose-rom alone in interactive mode");
  if (DesktopCheck(o.action))
    o.mode = Mode::kLibrary;
  o.data_dir = platform::DataDirectory(home, o.data_dir);
  if (o.output.empty())
    o.output = o.data_dir / "checks";
  return launch;
}

void Launch::ApplyPreferences(std::shared_ptr<Preferences> prefs) {
  if (!prefs)
    return;
  auto& o = options;
  const auto& p = *prefs;
  // 命令行路径沿用调用方的工作目录，偏好中的资源路径始终相对于安装目录。
  const auto configured = [&](const fs::path& path) {
    if (path.empty() || path.is_absolute())
      return path;
    if (path.has_root_name() || path.has_root_directory())
      throw std::invalid_argument(
          "Expected a relative or absolute path in preferences.json");
    return (o.home / path).lexically_normal();
  };
  if (!explicit_rom && !choose_rom)
    o.rom = configured(p.rom_path);
  if (!has_mods_) {
    o.assets.mods = p.mods_enabled;
    if (p.mods_enabled)
      o.assets.mods_dir = configured(p.mods_path);
  }
  if (!has_dlc_)
    o.assets.dlc = p.dlc_enabled;
  if (o.menu_language.empty() && (Interactive() || p.HasFile())) {
    o.menu_language = p.menu_language;
    o.assets.language = o.menu_language == "ja" ? "base" : o.menu_language;
  }
  if (o.trace_sync && !o.muted)
    o.trace_volume = p.stage_volume;
  // 离线抽帧使用独立画质、时间和按键设置，不能触发玩家配置保存。
  if (!Interactive())
    return;
  o.prefs = std::move(prefs);
  if (o.aa < 0)
    o.aa = p.aa;
  if (o.scale < 0)
    o.scale = p.scale;
  if (!has_msaa_)
    o.msaa = p.msaa;
  if (!has_offset_)
    o.offset = p.offset;
  if (!has_branch_) {
    o.branch = p.branch;
    o.auto_branch = p.auto_branch;
  }
  if (!has_style_)
    o.toon = p.style == "mm";
}

void ValidateOutput(const fs::path& output, const fs::path& rom,
                    const fs::path& home) {
  const auto root = fs::weakly_canonical(rom);
  auto folder = fs::weakly_canonical(fs::absolute(output));
  // 默认检查目录不得通过符号链接重定向到其他资源子目录。
  if (!home.empty() && root == fs::weakly_canonical(home) &&
      folder == root / "checks")
    return;
  while (!folder.empty()) {
    if (folder == root || (fs::exists(folder) && fs::equivalent(folder, root)))
      throw std::invalid_argument(
          "Choose a directory outside the ROM (--data-dir or --output)");
    const auto parent = folder.parent_path();
    if (parent == folder)
      break;
    folder = parent;
  }
}

void PrintUsage(std::ostream& output, bool version_only) {
  output << "AnyDIVA " ANYDIVA_VERSION " | C++20 / bgfx / Dear ImGui\n";
  if (version_only)
    return;
  output << R"(  --help | --version
  --rom PATH                 Loose ROM, game directory or diva_main.cpk
  --cpk PATH                 Alias of --rom for the installed game
  Default source             preferences.json romPath, then the installation directory
                             (diva_main.cpk or rom/pv_db.txt)
  --data-dir PATH            Preferences, scores, shirts, logs and default checks
  --where rom/FILE           Print winning file, size and append sources
  --mods DIR | --no-mods     Override data mod directory or disable mods
  --lang CODE                ja (base), cn, tw, en, kr, fr, it, ge, sp
  --menu-language CODE       Same as --lang. Also accepts zh-CN, zh-TW, ko, de, es
  --dlc | --no-dlc           Include installed DLC archives (default) or skip them
  --choose-rom               Pick and remember a CPK or loose ROM directory
  --pv ID                    Select song
  --alternate-pv             Select the ROM alternative stage and effects for MV viewing
  --play | --rhythm | --practice
  --difficulty easy|normal|hard|extreme|ex|encore
  --branch normal|success|auto    --offset -150..150    --cast MIK:001,LUK:001
  --backend auto|d3d11|d3d12|vulkan|opengl|gles|metal|noop
  --style mm|ft              --font PATH           --mute     --msaa 0|2|4
  --menu rom|imgui           --aa mlaa|fxaa|off    --scale 1|1.5|2
  --debug-rig                --magnifier
  --debug-tab playback|skeleton|camera|light|layers|events|assets|dsc|overlay|performance|physics|judgement|seek|render
  --no-actors                --no-stage            --no-video    --debug    --clean    --cpu-aet    --no-aet
  --pipeline                 --buffers             Show bgfx inspector or texture grid
  --mm-sss                                         Use the MM skin diffusion variant and 2048 shadows
  --inspect-fx                                     Open the stage effects tab of Ctrl+F4
  --omit Shadows,Reflection,Skin,Contour,Dof,Bloom,Exposure,MLAA,Fog,Detail,Ibl,Lens,Particles,Weather,Water,VertexHDR,MovieTextures
  --probe | --audit | --audit-loading | --audit-dsc | --audit-rhythm | --camera-track
  --check | --check-library | --check-menu | --check-flow | --check-live | --check-controls | --check-reload
  --check-fullscreen-menu      Test ROM menu clicks in desktop fullscreen and windowed mode
  --check-branch | --check-rhythm | --check-misses | --samples 0,10,30
  --sample-steps 0.016,0.032,0.024  Final rhythm update per sample (seconds)
  --frames N --start SECONDS   Offscreen sequential playback check
  --trace-playback N         Record N live MV frames to playback.csv and exit
  --trace-sync               Trace a full MV at stage volume (--mute for silence)
  --test-scale 1|2           Override scale for traces, --check-live or --check-fullscreen-menu
  --frame-clock schedule.csv    Replay DSC ns and measured actor M, capture last frame
  --frame-times 1,1.016,1.04   Replay MV at these script times, capture last frame
  --capture-each               Save every step of a sequential playback check
  --capture-fps HZ             Rate for --frames (5 to 360, default 60)
  --meter-hz 0|30|60           Exposure sampling cap (default 0 follows rendering)
  --resolution WIDTHxHEIGHT    Initial client size, e.g. 2560x1440 for original GPU comparisons
  --fullscreen                 Start in desktop fullscreen without changing display mode
  --mod-lyrics                 Use matching external lyrics for silent mod charts
  --standard-cast              Use each original performer's standard outfit
  --no-lyrics                  Hide lyrics initially, L toggles them in playback
  --output PATH              Diagnostics directory
)";
}

}  // namespace anydiva
