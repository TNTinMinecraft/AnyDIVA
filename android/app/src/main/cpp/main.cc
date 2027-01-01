#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>
#include <stdexcept>
#include <string_view>

#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_internal.h>

// 复用 ImGui 自带的字体解析器，先验证系统字体，避免把不支持的 CFF2 交给图集。
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>

#include "actors/shirt.h"
#include "app/arguments.h"
#include "app/preferences.h"
#include "catalog.h"
#include "menu/menu_language.h"
#include "pipeline/render.h"
#include "platform/window_input.h"

extern "C" void AnyDivaSetSurfaceIdle(SDL_bool idle);

namespace anydiva::android {
namespace {
constexpr auto kMounting = "正在读取 CPK 并建立曲库…";

class Fonts {
 public:
  // 仅构建当前界面和挂载实际用到的字形。无需在 APK 内分发 CJK 字体。
  bool Update(const Rom& rom, float scale, const char* notice = "") {
    auto& atlas = *ImGui::GetIO().Fonts;
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(atlas.GetGlyphRangesDefault());
    builder.AddRanges(atlas.GetGlyphRangesChineseSimplifiedCommon());
    builder.AddRanges(atlas.GetGlyphRangesJapanese());
    for (const auto& item : kMenuLanguages)
      builder.AddText(item.label.data());
    // 菜单中超出 ImGui 常用中日文字表的字形。
    builder.AddText("兩圖屏帧廓恤扳橱渲溯滾畫變踝躯轴辑钮顏频骼體·…★←→↑↓↔");
    builder.AddText("虚拟手柄振动△○×□");
    builder.AddText(kMounting);
    builder.AddText(notice);
    for (const auto& song : rom.songs) {
      builder.AddText(song.title.c_str());
      builder.AddText(song.artist.c_str());
      builder.AddText(song.reading.c_str());
    }
    ImVector<ImWchar> next;
    builder.BuildRanges(&next);
    if (next.Size == ranges_.Size &&
        std::equal(next.begin(), next.end(), ranges_.begin()))
      return false;
    atlas.Clear();
    ranges_.swap(next);
    ImFontConfig cfg;
    cfg.OversampleH = cfg.OversampleV = 1;
    atlas.Flags |= ImFontAtlasFlags_NoPowerOfTwoHeight;
    atlas.TexDesiredWidth = 4096;
    for (const char* file :
         {"/system/fonts/MiSansVF.ttf", "/system/fonts/NotoSansCJK-Regular.ttc",
          "/system/fonts/NotoSerifCJK-Regular.ttc",
          "/system/fonts/DroidSansFallback.ttf",
          "/system/fonts/Roboto-Regular.ttf"}) {
      size_t bytes = 0;
      auto* data =
          static_cast<unsigned char*>(ImFileLoadToMemory(file, "rb", &bytes));
      if (!data)
        continue;
      const int offset = stbtt_GetFontOffsetForIndex(data, 0);
      stbtt_fontinfo info{};
      if (offset < 0 || !stbtt_InitFont(&info, data, offset)) {
        ImGui::MemFree(data);
        continue;
      }
      // 部分厂商的默认字体没有韩文。ImGui 合并时仅补齐缺失的字形。
      cfg.MergeMode = !atlas.Fonts.empty();
      atlas.AddFontFromMemoryTTF(data, int(bytes), 17 * scale, &cfg,
                                 ranges_.Data);
      if (stbtt_FindGlyphIndex(&info, U'한'))
        break;
    }
    if (atlas.Fonts.empty())
      atlas.AddFontDefault();
    return true;
  }

 private:
  ImVector<ImWchar> ranges_;
};

// 固定版本 SDL2 的 Android 后端将手机马达和外接手柄一起枚举，不能默认选第一个。
SDL_Haptic* PhoneMotor() {
  if (SDL_InitSubSystem(SDL_INIT_HAPTIC) != 0)
    return nullptr;
  for (int i = 0; i < SDL_NumHaptics(); ++i) {
    const auto* name = SDL_HapticName(i);
    if (!name || std::string_view(name) != "VIBRATOR_SERVICE")
      continue;
    if (auto* motor = SDL_HapticOpen(i)) {
      if (SDL_HapticRumbleInit(motor) == 0)
        return motor;
      SDL_HapticClose(motor);
    }
  }
  return nullptr;
}

void Run(SDL_Window* window, int argc, char** argv) {
  std::unique_ptr<SDL_Haptic, decltype(&SDL_HapticClose)> motor(
      PhoneMotor(), SDL_HapticClose);
  const char* data = SDL_AndroidGetInternalStoragePath();
  if (!data)
    throw std::runtime_error(SDL_GetError());
  const std::filesystem::path home(data);
  SetShirtDirectory(home / "shirts");
  float scale =
      argc >= 5 ? std::clamp(float(std::atof(argv[4])), 1.f, 4.f) : 2.f;
  // 高密度手机也为共用的双栏曲库保留至少 540 个逻辑单位的高度。
  // 取屏幕短边，避免启动时系统栏或软键盘导致字号变化。
  SDL_DisplayMode display{};
  if (SDL_GetCurrentDisplayMode(SDL_GetWindowDisplayIndex(window), &display) ==
      0)
    scale = std::clamp(std::min(display.w, display.h) / 540.f, 1.f, scale);
  ImGui::StyleColorsDark();
  ImGui::GetStyle().ScaleAllSizes(scale);
  ImGui::GetIO().MouseDoubleClickMaxDist *= scale;
  Fonts fonts;
  std::unique_ptr<Renderer> renderer;
  bool foreground = true;
  auto suspend = [&] {
    foreground = false;
    renderer.reset();
    AnyDivaSetSurfaceIdle(SDL_TRUE);
    __android_log_print(ANDROID_LOG_INFO, "AnyDIVA", "Surface suspended");
  };

  // 已授权的目录直接交给共用播放器。只有首次授权和挂载失败需要宿主介入。
  bool saved = argc >= 4 && argv[3][0] == '1';
  bool load = saved;
  Catalog catalog;
  std::future<Catalog> mount;
  Launch launch;
  launch.options.backend = "gles";
  bool dirty = true;
  for (;;) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      if (event.type == SDL_QUIT || event.type == SDL_APP_TERMINATING)
        return;
      if (event.type == SDL_APP_WILLENTERBACKGROUND) {
        suspend();
      } else if (event.type == SDL_APP_DIDENTERFOREGROUND) {
        foreground = true;
      } else if (event.type == SDL_USEREVENT) {
        if (event.user.code)
          load = true;
        else {
          catalog.notice = "系统文件选择器不可用或没有获得目录读取权限。";
          dirty = true;
        }
      } else if (event.type == SDL_KEYDOWN &&
                 (event.key.keysym.sym == SDLK_AC_BACK ||
                  event.key.keysym.sym == SDLK_ESCAPE)) {
        if (!mount.valid())
          return;
      } else {
        platform::ProcessUiEvent(event);
      }
    }
    if (!foreground)
      continue;
    if (load && !mount.valid()) {
      load = false;
      launch = Launch{};
      auto& o = launch.options;
      o.home = o.data_dir = home;
      o.output = home / "checks";
      auto prefs = std::make_shared<Preferences>(
          Preferences::Load(home / "preferences.json"));
      if (!prefs->HasFile()) {
        prefs->menu_language =
            argc > 1 && std::string_view(argv[1]) != "base" ? argv[1] : "ja";
        prefs->dlc_enabled = argc < 3 || argv[2][0] == '1';
        prefs->view = "list";
        prefs->play_mode = 1;
        prefs->system.quality.shadow = 2;
        prefs->system.quality.reflection = 2;
      }
      launch.ApplyPreferences(std::move(prefs));
      o.assets.mods = false;
      o.backend = "gles";
      o.clean = true;
      o.touch_scale = scale;
      if (motor) {
        // 斜推时两轴可能跨帧先后越过死区。仅合并马达反馈，保留全部判定事件。
        constexpr Uint32 kPulseGapMs = 40;
        o.touch_feedback = [device = motor.get(),
                            last = SDL_GetTicks() - kPulseGapMs]() mutable {
          const Uint32 now = SDL_GetTicks();
          if (now - last >= kPulseGapMs &&
              SDL_HapticRumblePlay(device, .55f, 18) == 0)
            last = now;
        };
      }
      o.pick_directory = PickDirectory;
      mount = std::async(std::launch::async, LoadCatalog, o.assets.language,
                         o.assets.dlc);
    }
    const auto size = platform::MeasureWindow(window);
    if (std::min({size.width, size.height, size.pixel_width,
                  size.pixel_height}) <= 0) {
      SDL_Delay(16);
      continue;
    }
    if (mount.valid() &&
        mount.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      try {
        catalog = mount.get();
        saved = true;
        __android_log_print(ANDROID_LOG_INFO, "AnyDIVA",
                            "Mounted %d CPK, %zu songs (%s, DLC %d)",
                            catalog.packages, catalog.rom.songs.size(),
                            catalog.language.c_str(), catalog.dlc);
      } catch (const std::exception& error) {
        catalog.notice = error.what();
      }
      dirty = true;
    }
    if (dirty) {
      if (fonts.Update(catalog.rom, scale, catalog.notice.c_str()) && renderer)
        renderer->UploadFonts();
      dirty = false;
    }
    if (!renderer) {
      AnyDivaSetSurfaceIdle(SDL_FALSE);
      renderer = std::make_unique<Renderer>(window, launch.options.backend,
                                            launch.options.msaa);
    }
    if (!catalog.rom.songs.empty()) {
      // LibraryHost 串行重挂，在退出 RunPlayer 前回收所有后台任务。
      // 当前挂载由 Rom 保活，语言变更可以直接共享 CPK 读取器。
      launch.options.open_assets = [&catalog](const AssetOptions& assets) {
        if (catalog.dlc == assets.dlc)
          return Rom::Open(catalog.files, assets);
        catalog = LoadCatalog(assets.language, assets.dlc);
        return std::move(catalog.rom);
      };
      launch.options.assets_loaded = [&](const Rom& next) {
        if (fonts.Update(next, scale))
          renderer->UploadFonts();
      };
      if (!catalog.notice.empty())
        __android_log_print(ANDROID_LOG_WARN, "AnyDIVA", "%s",
                            catalog.notice.c_str());
      auto reason =
          RunPlayer(std::move(catalog.rom), launch.options, *renderer);
      catalog = {};
      if (reason == PlayerExit::kQuit)
        return;
      if (SDL_IsTextInputActive())
        SDL_StopTextInput();
      ImGui::ClearActiveID();
      if (reason == PlayerExit::kBackground)
        suspend();
      load = true;
      continue;
    }
    if (!renderer->begin()) {
      SDL_Delay(16);
      continue;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Always, {.5f, .5f});
    bool pick = false;
    if (ImGui::Begin("AnyDIVA", nullptr,
                     ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoCollapse)) {
      if (mount.valid()) {
        ImGui::TextUnformatted(kMounting);
      } else {
        if (!catalog.notice.empty())
          ImGui::TextUnformatted(catalog.notice.c_str());
        pick = ImGui::Button("选择游戏目录");
        if (saved) {
          ImGui::SameLine();
          load = ImGui::Button("重试");
        }
      }
    }
    ImGui::End();
    renderer->end();
    if (pick)
      PickDirectory();
    SDL_Delay(16);
  }
}
}  // namespace
}  // namespace anydiva::android

extern "C" __attribute__((visibility("default"))) int SDL_main(int argc,
                                                               char** argv) {
  SDL_SetHint(SDL_HINT_VIDEO_EXTERNAL_CONTEXT, "1");
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
  SDL_SetHint(SDL_HINT_ACCELEROMETER_AS_JOYSTICK, "0");
  SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
  SDL_SetHint(SDL_HINT_RETURN_KEY_HIDES_IME, "1");
  SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
  SDL_Window* window = nullptr;
  int result = 0;
  try {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) < 0)
      throw std::runtime_error(SDL_GetError());
    window = anydiva::platform::CreateNativeWindow(
        "AnyDIVA", 1920, 1080, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    if (!ImGui_ImplSDL2_InitForOther(window))
      throw std::runtime_error("Cannot initialize ImGui SDL2 backend");
    anydiva::android::Run(window, argc, argv);
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, "AnyDIVA", "%s", error.what());
    result = 1;
  }
  AnyDivaSetSurfaceIdle(SDL_TRUE);
  if (ImGui::GetCurrentContext()) {
    if (ImGui::GetIO().BackendPlatformUserData)
      ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
  }
  if (window)
    SDL_DestroyWindow(window);
  SDL_Quit();
  return result;
}
