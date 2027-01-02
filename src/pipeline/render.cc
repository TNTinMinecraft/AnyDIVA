#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

#include <SDL3/SDL_main.h>
#include <bx/math.h>
#include <imgui_impl_sdl3.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif

#include "pipeline/pipeline.h"
#include "pipeline/screenshot.h"
#include "platform/native_window.h"
#include "platform/window_input.h"
#include "resources/rom.h"
#include "scene/view_camera.h"
#include "sprites/sprites_canvas.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace anydiva {
namespace {
constexpr uint16_t kBackground = 0, kBackSprites = 1, kBackComposite = 2;
constexpr uint16_t kFrontSprites = 97, kForeground = 98, kFrontComposite = 99,
                   kHudSprites = 100, kHudComposite = 101,
                   kLoadingSprites = 102, kLoadingComposite = 103,
                   kOverlay = 104;
// 预乘图层按覆盖率遮挡下层。加色只增加 RGB，保留目标覆盖率，不能让它在最终叠加时压暗场景。
constexpr auto kSpriteOver =
    BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);
constexpr auto kSceneAdd =
    BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_ONE,
                                   BGFX_STATE_BLEND_ZERO, BGFX_STATE_BLEND_ONE);
// sprite_pcttm 的乘色为 D × (1 − a + a × RGB)。fs_aet 输出预乘颜色，图块 RGB 与 A
// 同减的中性色在这个等式中相抵。只修改画面颜色，保留原目标的覆盖率。
constexpr auto kSceneMultiply = BGFX_STATE_BLEND_FUNC_SEPARATE(
    BGFX_STATE_BLEND_DST_COLOR, BGFX_STATE_BLEND_INV_SRC_ALPHA,
    BGFX_STATE_BLEND_ZERO, BGFX_STATE_BLEND_ONE);
constexpr uint64_t kColor = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A;
constexpr uint32_t kResetFlags = BGFX_RESET_VSYNC | BGFX_RESET_MAXANISOTROPY;
constexpr uint32_t kClamp = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;

// 优先加载用户指定的字体，再为系统字体补常用日文字形。未指定且无可用字体才用 ImGui 默认字体。
void LoadFonts(const std::filesystem::path& requested) {
  auto& io = ImGui::GetIO();
  auto fonts = io.Fonts;
  std::filesystem::path path = requested;
  if (path.empty()) {
    for (auto file :
         {"C:/Windows/Fonts/msyh.ttc", "/System/Library/Fonts/PingFang.ttc",
          "/System/Library/Fonts/STHeiti Light.ttc",
          "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"}) {
      if (std::filesystem::is_regular_file(file)) {
        path = file;
        break;
      }
    }
  }
  if (path.empty()) {
    fonts->AddFontDefault();
    return;
  }
  static const ImWchar kRange[]{0x20,   0xff,   0x370,  0x3ff,  0x2000, 0x206f,
                                0x2100, 0x26ff, 0x3000, 0x30ff, 0x31f0, 0x31ff,
                                0x4e00, 0x9fff, 0xff00, 0xffef, 0};
  ImFontConfig cfg;
  cfg.OversampleH = cfg.OversampleV = 1;
  fonts->TexDesiredWidth = 4096;
  if (!std::filesystem::is_regular_file(path))
    throw std::runtime_error("Cannot find font");
  auto s = path.u8string();
  if (!fonts->AddFontFromFileTTF(reinterpret_cast<const char*>(s.c_str()), 20.f,
                                 &cfg, kRange))
    throw std::runtime_error("Failed to load font");
  if (std::filesystem::is_regular_file("C:/Windows/Fonts/YuGothM.ttc")) {
    cfg.MergeMode = true;
    fonts->AddFontFromFileTTF("C:/Windows/Fonts/YuGothM.ttc", 20.f, &cfg,
                              kRange);
  }
  // 语言选择器始终显示每种语言的自称，韩文也应在初次切换前可用。
  for (auto file : {"C:/Windows/Fonts/malgun.ttf",
                    "/System/Library/Fonts/AppleSDGothicNeo.ttc"}) {
    if (!std::filesystem::is_regular_file(file))
      continue;
    static const ImWchar kHangul[]{0x3131, 0x3163, 0xac00, 0xd7a3, 0};
    cfg.MergeMode = true;
    fonts->AddFontFromFileTTF(file, 20.f, &cfg, kHangul);
    break;
  }
}

}  // namespace

// bgfx 可能在内部渲染线程触发回调。State 必须存活到 shutdown 返回，不能从回调访问 ImGui。
struct Renderer::State final : bgfx::CallbackI {
  std::atomic<size_t> saved{};
  SDL_Window* owned_window{};
  bgfx::SwapChain chain;
  int test_scale{};
  bool dense_fonts{};
  bool owns_host{}, bgfx_ready{}, imgui_ready{};

  // bgfx 致命错误不允许恢复。先刷出文件和行号，避免崩溃时丢失最后的诊断。
  void fatal(const char* file, uint16_t line, bgfx::Fatal::Enum,
             const char* message) override {
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_FATAL, "AnyDIVA", "%s(%u) %s", file,
                        unsigned(line), message);
#else
    std::cerr << file << '(' << line << ") " << message << std::endl;
#endif
    std::abort();
  }

  // 保留后端的格式字符串和原始可变参数，写到独立诊断流。
  void traceVargs(const char*, uint16_t, const char* format,
                  va_list args) override {
#ifdef __ANDROID__
    // 驱动可能在每帧重复输出相同的性能提示，只在启用 SDL 渲染调试时记录。
    if (SDL_GetLogPriority(SDL_LOG_CATEGORY_RENDER) <= SDL_LOG_PRIORITY_DEBUG)
      __android_log_vprint(ANDROID_LOG_DEBUG, "bgfx", format, args);
#else
    std::vfprintf(stderr, format, args);
#endif
  }

  // 回调内完成 BGRA/RGBA 转换，按真实行距与翻转标志写 PNG。写入失败不增加成功计数。
  void screenShot(const char* name, uint32_t width, uint32_t height,
                  uint32_t pitch, bgfx::TextureFormat::Enum format,
                  const void* data, uint32_t size, bool flip) override {
    const pipeline_detail::ScreenshotLayout layout{width, height, pitch};
    auto invalid = [&](const char* reason) {
      std::cerr << "Invalid screenshot " << reason << ' ' << width << 'x'
                << height << " pitch=" << pitch << " format=" << int(format)
                << " bytes=" << size << " required=" << layout.RequiredBytes()
                << '\n';
    };
    const bool bgra = format == bgfx::TextureFormat::BGRA8;
    if (!name || (!bgra && format != bgfx::TextureFormat::RGBA8)) {
      invalid(!name ? "name" : "format");
      return;
    }
    try {
      auto rgb = layout.Rgb(data, size, bgra, flip);
      if (rgb.empty()) {
        invalid("buffer");
        return;
      }
      std::ofstream out(std::filesystem::path(
                            reinterpret_cast<const char8_t*>(name)) += ".png",
                        std::ios::binary);
      auto write = [](void* ctx, void* bytes, int n) {
        static_cast<std::ofstream*>(ctx)->write(static_cast<char*>(bytes), n);
      };
      if (!stbi_write_png_to_func(write, &out, width, height, 3, rgb.data(),
                                  int(width * 3)) ||
          !out.flush())
        std::cerr << "Failed to save " << name << "\n";
      else
        ++saved;
    } catch (const std::exception& e) {
      std::cerr << "Screenshot: " << e.what() << '\n';
    }
  }

  // 初始化中途失败也按依赖倒序释放。先结束 UI 和后端回调，再销毁原生窗口。
  ~State() {
    if (imgui_ready)
      ImGui_ImplSDL3_Shutdown();
    if (owns_host && ImGui::GetCurrentContext())
      ImGui::DestroyContext();
    if (bgfx_ready)
      bgfx::shutdown();
    if (owned_window)
      SDL_DestroyWindow(owned_window);
    if (owns_host)
      SDL_Quit();
  }
};

Renderer::Renderer(const std::string& backend, bool hidden,
                   const std::filesystem::path& font_path, int msaa, int width,
                   int height, int test_scale)
    : state_(std::make_unique<State>()) {
  state_->owns_host = true;
  state_->test_scale = test_scale;
  SDL_SetMainReady();
  if (!SDL_Init(SDL_INIT_VIDEO))
    throw std::runtime_error(SDL_GetError());
  window_ = state_->owned_window = platform::CreateNativeWindow(
      "AnyDIVA", width, height,
      SDL_WINDOW_RESIZABLE | (hidden ? SDL_WINDOW_HIDDEN : 0), !hidden);
  SDL_SetWindowMinimumSize(window_, 920, 560);
  Initialize(backend, msaa, font_path);
}

Renderer::Renderer(SDL_Window* window, const std::string& backend, int msaa)
    : state_(std::make_unique<State>()), window_(window) {
  if (!window_ || !ImGui::GetCurrentContext() ||
      !ImGui::GetIO().BackendPlatformUserData)
    throw std::invalid_argument(
        "Renderer requires an SDL window and ImGui backend");
  Initialize(backend, msaa, {});
}

void Renderer::Initialize(const std::string& backend, int msaa,
                          const std::filesystem::path& font_path) {
  const int test_scale = state_->test_scale;
  bgfx::Init init;
  platform::ConfigureNativeWindow(window_, backend, init, test_scale);
  init.callback = state_.get();
  w_ = int(init.swapChain.width);
  h_ = int(init.swapChain.height);
  init.reset = kResetFlags;
  init.swapChain.flags |= msaa == 4   ? BGFX_SWAP_CHAIN_MSAA_X4
                          : msaa == 2 ? BGFX_SWAP_CHAIN_MSAA_X2
                                      : 0;
  state_->chain = init.swapChain;
  if (!bgfx::init(init))
    throw std::runtime_error("Cannot initialize bgfx " + backend);
  state_->bgfx_ready = true;
  auto actual = bgfx::getRendererType();
  int logical_w, logical_h;
  if (!SDL_GetWindowSize(window_, &logical_w, &logical_h))
    throw std::runtime_error(SDL_GetError());
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "AnyDIVA",
                      "SDL3 / bgfx %s / ImGui %s (%dx%d)", Backend(),
                      ImGui::GetVersion(), w_, h_);
#else
  std::cout << "AnyDIVA / " << this->Backend() << " / " << w_ << "x" << h_
            << " / window=" << logical_w << "x" << logical_h;
  if (test_scale)
    std::cout << " / simulated=" << test_scale << "x";
  std::cout << std::endl;
#endif
  if (init.type != bgfx::RendererType::Count && init.type != actual)
    throw std::runtime_error("Requested backend unavailable: " + backend);
  sprite_program_ = MakeProgram("vs_material", "fs_aet");
  sprite_mask_ =
      bgfx::createUniform("s_spriteMask", bgfx::UniformType::Sampler);
  sprite_rows_ =
      bgfx::createUniform("u_spriteRows", bgfx::UniformType::Vec4, 4);
  pipeline_ = std::make_unique<Pipeline>();
  if (state_->owns_host) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    if (!ImGui_ImplSDL3_InitForOther(window_))
      throw std::runtime_error("ImGui SDL3 init failed");
    state_->imgui_ready = true;
    LoadFonts(font_path);
  }
  gui_.Init();
  state_->dense_fonts = w_ > logical_w || h_ > logical_h;
  UploadFonts();
  uint8_t pixel[] = {255, 255, 255, 255};
  white_.Update(1, 1, pixel);
  bgfx::setViewClear(kBackground, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH,
                     0x101826ff, 1.f, 0);
  bgfx::setViewName(kBackground, "Video / AET");
  bgfx::setViewName(kBackSprites, "AET background sprites");
  bgfx::setViewName(kBackComposite, "AET background composite");
  bgfx::setViewName(kFrontSprites, "AET foreground sprites");
  bgfx::setViewName(kFrontComposite, "AET foreground composite");
  bgfx::setViewName(kForeground, "Additive video");
  bgfx::setViewName(kHudSprites, "Rhythm HUD sprites");
  bgfx::setViewName(kHudComposite, "Rhythm HUD composite");
  bgfx::setViewName(kLoadingSprites, "Loading sprites");
  bgfx::setViewName(kLoadingComposite, "Loading composite");
  bgfx::setViewName(kOverlay, "Dear ImGui / HUD");
}

void Renderer::UploadFonts() {
  gui_.UploadFonts(state_->dense_fonts);
}

Renderer::~Renderer() {
  if (bgfx::isValid(sprite_mask_))
    bgfx::destroy(sprite_mask_);
  if (bgfx::isValid(sprite_rows_))
    bgfx::destroy(sprite_rows_);
  if (bgfx::isValid(sprite_program_))
    bgfx::destroy(sprite_program_);
}

const char* Renderer::Backend() const {
  return bgfx::getRendererName(bgfx::getRendererType());
}

bool Renderer::OwnsWindow() const {
  return state_->owns_host;
}

bool Renderer::IsFullscreen() const {
  return (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
}

void Renderer::ToggleFullscreen() {
  // 宿主维护自己的沉浸模式和安全区，SDL 切换全屏会重建 Surface。
  if (!OwnsWindow())
    return;
  // F11 总是切入桌面全屏。SDL3 会记住上次选择的独占模式，切入前须清除。
  const bool enter = !IsFullscreen();
  if (enter && !SDL_SetWindowFullscreenMode(window_, nullptr))
    return;
  if (SDL_SetWindowFullscreen(window_, enter))
    SDL_SyncWindow(window_);
}

void Renderer::CycleMsaa() {
  auto& chain = state_->chain;
  auto old = chain.flags & BGFX_SWAP_CHAIN_MSAA_MASK;
  chain.flags = (chain.flags & ~BGFX_SWAP_CHAIN_MSAA_MASK) |
                (old == 0                         ? BGFX_SWAP_CHAIN_MSAA_X2
                 : old == BGFX_SWAP_CHAIN_MSAA_X2 ? BGFX_SWAP_CHAIN_MSAA_X4
                                                  : 0);
  bgfx::reset(kResetFlags, &chain);
}

int Renderer::CurrentMsaa() const {
  const auto flags = state_->chain.flags & BGFX_SWAP_CHAIN_MSAA_MASK;
  return flags == BGFX_SWAP_CHAIN_MSAA_X4   ? 4
         : flags == BGFX_SWAP_CHAIN_MSAA_X2 ? 2
                                            : 0;
}

bool Renderer::begin() {
  // 将窗口移到不同缩放的屏幕时，逻辑大小可能不变。
  const auto size = platform::MeasureWindow(window_, state_->test_scale);
  if (size.width <= 0 || size.height <= 0 || size.pixel_width <= 0 ||
      size.pixel_height <= 0 ||
      (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED))
    return false;
  size.Resize(state_->chain, kResetFlags);
  w_ = size.pixel_width;
  h_ = size.pixel_height;
  if (!state_->dense_fonts && (w_ > size.width || h_ > size.height)) {
    gui_.UploadFonts(true);
    state_->dense_fonts = true;
  }
  camera.valid = false;
  pipeline_->ResetFrame();
  SetUiProjection(kBackground, w_, h_);
  bgfx::touch(kBackground);
  platform::PrepareUiFrame(size);
  ImGui::NewFrame();
  return true;
}

/// 以秒为单位采样相机。固定机位、A3DA 与 DSC 编辑镜头各自提供上向量，再统一生成右手视图。
void Renderer::Scene(const ViewCamera& shot, double t,
                     const RenderParams& params, bool toon,
                     const StageScene* stage, const Geometry* stage_gpu,
                     const StageScene* actors, const Geometry* actor_gpu,
                     bool pose, SceneFx* fx) {
  const auto vec = [](DscVector p) { return bx::Vec3{p.x, p.y, p.z}; };
  const auto eye = vec(shot.eye), target = vec(shot.target);
  auto up = vec(shot.up);
  if (!shot.edit && shot.cue >= 0) {
    auto axis = bx::normalize(bx::sub(target, eye));
    if (std::abs(axis.y) > .9999f)
      up = {0, 0, 1};
    // A3DA 绕局部 +Z 滚转，观察轴指向目标，故旋转角取反。
    up = bx::mul(up, bx::fromAxisAngle(axis, -shot.roll));
  }
  const float fov = shot.fov, near_clip = shot.near_clip;
  float view[16];
  SceneMatrix proj;
  bx::mtxLookAt(view, eye, target, up, bx::Handedness::Right);
  // 反向深度投影交换远近面，bgfx 负责各后端的裁剪深度范围。镜头轨读入的视角是弧度。
  bx::mtxProj(proj.data(), std::clamp(fov * 57.29578f, 2.f, 175.f), 16.f / 9,
              6000.f, std::max(.005f, near_clip),
              bgfx::getCaps()->homogeneousDepth, bx::Handedness::Right);
  auto flags = state_->chain.flags & BGFX_SWAP_CHAIN_MSAA_MASK;
  int samples = flags == BGFX_SWAP_CHAIN_MSAA_X4   ? 4
                : flags == BGFX_SWAP_CHAIN_MSAA_X2 ? 2
                                                   : 1;
  camera.valid = true;
  camera.eye = {eye.x, eye.y, eye.z};
  camera.target = {target.x, target.y, target.z};
  camera.near_clip = near_clip;
  camera.fov = fov;
  camera.lighting = params;
  camera.vp =
      pipeline_->Render(w_, h_, samples, t, view, proj, camera.target, params,
                        toon, stage, stage_gpu, actors, actor_gpu, pose,
                        white_.Get(), fx, shot.edit, shot.cue);
}

void Renderer::ConfigurePipeline(const std::string& omit, bool overview,
                                 bool inspect_fx) {
  pipeline_->Configure(omit, overview, inspect_fx);
}

void Renderer::PipelineUi(bool& open) {
  pipeline_->Inspect(open);
}

void Renderer::Capture(int slot, bool monitor, bool reset) {
  pipeline_->Capture(slot, monitor, reset);
}

int Renderer::SceneSubmits() const {
  return pipeline_->Submissions();
}

void Renderer::LogPipeline(const std::string& path) const {
  pipeline_->Log(path);
}

void Renderer::Backdrop(const Texture& movie) {
  if (!movie)
    return;
  VideoQuad(gui_.BindFlat(movie.Get()), kBackground, BGFX_STATE_BLEND_ALPHA);
}

void Renderer::LoadingBackground() {
  // 同时清掉宽屏黑边上的演出内容。此 view 只在加载期间提交。
  SetUiProjection(kLoadingComposite, w_, h_);
  bgfx::setViewClear(kLoadingComposite, BGFX_CLEAR_COLOR, 0x101826ff);
  bgfx::touch(kLoadingComposite);
}

void Renderer::LoadingArtwork(AetLayer& cache,
                              const std::vector<sprites::Draw>& draws,
                              const Texture* cpu) {
  LoadingBackground();
  if (!cpu) {
    SubmitAet(cache, draws, kLoadingSprites, kLoadingComposite, false);
    return;
  }
  VideoQuad(gui_.BindFlat(cpu->Get()), kLoadingComposite, BGFX_STATE_BLEND_ALPHA);
}

void Renderer::DrawVideoLayer(const VideoFrame& movie, VideoLayer layer) {
  if (layer == VideoLayer::kBack)
    pipeline_->Background(movie);
  else if (layer == VideoLayer::kFront)
    VideoQuad(pipeline_->BindVideo(movie), kForeground, BGFX_STATE_BLEND_ADD);
  else if (layer == VideoLayer::kFull)
    VideoQuad(pipeline_->BindVideo(movie), kBackground, 0);
}

void Renderer::VideoQuad(bgfx::ProgramHandle shader, uint16_t view,
                         uint64_t blend, bool flip) {
  const auto area = platform::ContentViewport(w_, h_);
  const float x = area.x, y = area.y, width = area.width, height = area.height;
  ImDrawVert v[] = {{{x, y}, {0, 0}, ~0u},
                    {{x + width, y}, {1, 0}, ~0u},
                    {{x, y + height}, {0, 1}, ~0u},
                    {{x + width, y + height}, {1, 1}, ~0u}};
  if (flip)
    for (auto& vertex : v)
      vertex.uv.y = 1.f - vertex.uv.y;
  bgfx::TransientVertexBuffer vb;
  bgfx::allocTransientVertexBuffer(&vb, 4, gui_.Layout());
  std::memcpy(vb.data, v, sizeof(v));
  bgfx::setVertexBuffer(0, &vb);
  if (view != kBackground)
    SetUiProjection(view, w_, h_);
  bgfx::setState(kColor | BGFX_STATE_PT_TRISTRIP | blend);
  bgfx::submit(view, shader);
}

AetLayer::~AetLayer() {
  if (bgfx::isValid(fb_))
    bgfx::destroy(fb_);
}

// 纹理句柄只分配一次。预取可能分多帧写入，首次绘制会补齐尚未上传的余行，不能显示半张图。
std::size_t AetLayer::RenderStage(const SceneImage& image, std::size_t budget) {
  const std::size_t stride = std::size_t(image.width) * 4;
  if (!stride || stride > budget)
    return 0;
  const bool speculative = budget != SIZE_MAX;
  if (speculative && !tiles_.contains(image.revision)) {
    const int max = bgfx::getCaps()->limits.maxTextureSize;
    if (image.width > max || image.height > max || !MakeRoom(image.rgba.size()))
      return 0;
  }
  auto& tile = tiles_[image.revision];
  tile.used = frame_;
  const int count =
      int(std::min(std::size_t(image.height - tile.rows), budget / stride));
  if (!count)
    return 0;
  try {
    tile.texture.UpdateRows(image, tile.rows, count);
  } catch (const std::runtime_error&) {
    // 预取分配失败不能导致当前 AET 整层消失，等真正可见时再沿正常路径重试。
    if (!speculative || tile.rows)
      throw;
    tiles_.erase(image.revision);
    return 0;
  }
  if (tile.rows == 0) {
    tile.bytes = image.rgba.size();
    bytes_ += tile.bytes;
  }
  tile.rows += count;
  return count * stride;
}

// 前后景各保留最多 96 MiB、256 张图。预取在本帧提交前发生，不能提前淘汰上帧仍可见的图。
// 可见集合本身超预算时保留整帧，下一帧结束后再回收。incoming 为零表示只收尾、不新增图。
bool AetLayer::MakeRoom(std::size_t incoming, bool before_draw) {
  constexpr std::size_t limit = 96u << 20;
  if (incoming > limit)
    return false;
  const auto protect = before_draw && frame_ ? frame_ - 1 : frame_;
  while (bytes_ + incoming > limit || tiles_.size() + (incoming != 0) > 256) {
    auto victim = std::min_element(tiles_.begin(), tiles_.end(),
                                   [](const auto& a, const auto& b) {
                                     return a.second.used < b.second.used;
                                   });
    if (victim == tiles_.end() || victim->second.used >= protect)
      return false;
    bytes_ -= victim->second.bytes;
    tiles_.erase(victim);
  }
  return true;
}

// HUD 仍按提交次数淘汰，只有演出图层需要跨镜头复用和按字节计费。
void AetLayer::Trim(bool scene) {
  if (scene)
    MakeRoom(0, false);
  else
    std::erase_if(tiles_, [&](const auto& entry) {
      return entry.second.used + 1 < frame_;
    });
}

void Renderer::PrimeAet(AetLayer& back, AetLayer& front,
                        std::span<const sprites::UpcomingSprite> upcoming) {
  ++back.frame_;
  ++front.frame_;
  // 预算只限制额外预取，不限制当前可见层。大量小图也要限制 bgfx 提交次数。
  std::size_t budget = 2u << 20;
  int updates = 0;
  for (const auto& next : upcoming) {
    auto& cache = next.front ? front : back;
    const auto amount = cache.RenderStage(*next.image, budget);
    budget -= amount;
    if (amount && (++updates == 8 || !budget))
      break;
  }
  back.MakeRoom(0);
  front.MakeRoom(0);
}

void Renderer::Aet(AetLayer& cache, const std::vector<sprites::Draw>& draws,
                   bool front, bool hud) {
  SubmitAet(cache, draws,
            hud     ? kHudSprites
            : front ? kFrontSprites
                    : kBackSprites,
            hud     ? kHudComposite
            : front ? kFrontComposite
                    : kBackComposite,
            false);
}

void Renderer::SceneAet(AetLayer& cache,
                        const std::vector<sprites::Draw>& draws,
                        const Texture& cpu, bool front) {
  const auto composite = front ? kFrontComposite : kBackComposite;
  if (!draws.empty()) {
    SubmitAet(cache, draws, front ? kFrontSprites : kBackSprites, composite,
              true);
  } else if (cpu) {
    if (!front)
      pipeline_->SpriteBackground(cpu.Get(), false);
    VideoQuad(gui_.BindFlat(cpu.Get()), composite, kSpriteOver);
  }
}

void Renderer::SubmitAet(AetLayer& cache,
                         const std::vector<sprites::Draw>& draws, uint16_t view,
                         uint16_t composite, bool scene) {
  using namespace sprites;
  if (draws.empty())
    return;
  if (!scene)
    ++cache.frame_;
  // 乘色依赖已显示的 RGB。透明中间目标无法表达三个独立的衰减系数，整组图层须在
  // 视频之后按原顺序直接混入屏幕。继续用 AET 设计坐标，光栅化视口则取窗口实际尺寸。
  // 演奏 HUD 也直接叠加到画面。04a–04h 的指针和生命条与最终颜色同分辨率，
  // 若先烘焙到 720p，放大至 1080p 时会再次过滤字形、细线和目标描边。
  // pass_sprite 在色调映射和抗锯齿后直接向最终画幅提交前景。先在 720p
  // 合成会多过滤一次，并在逐层加色时提前截断高亮。背景仍需传给 HDR 场景。
  const bool direct =
      view == kHudSprites || (scene && view == kFrontSprites) ||
      (scene && std::any_of(draws.begin(), draws.end(),
                            [](const Draw& d) { return d.mode == 6; }));
  if (direct) {
    view = composite;
    SetUiProjection(view, kScreenW, kScreenH);
    // 暂停和结算的命中使用居中画幅，直绘图块也必须保留相同的上下或左右留白。
    const auto area = platform::ContentViewport(w_, h_);
    bgfx::setViewRect(view, area.x, area.y, area.width, area.height);
  } else {
    if (!bgfx::isValid(cache.fb_)) {
      cache.fb_ = bgfx::createFrameBuffer(kScreenW, kScreenH,
                                          bgfx::TextureFormat::RGBA8,
                                          BGFX_TEXTURE_RT | kClamp);
      if (!bgfx::isValid(cache.fb_))
        throw std::runtime_error("AET target allocation failed");
    }
    SetUiProjection(view, kScreenW, kScreenH);
    bgfx::setViewFrameBuffer(view, cache.fb_);
    bgfx::setViewClear(view, BGFX_CLEAR_COLOR, 0);
    bgfx::touch(view);
  }
  // 原版 7011、7813、7943 帧在最终颜色目标直接使用 SRC_ALPHA / ONE，图块解码已完成预乘。
  const auto add = scene || direct ? kSceneAdd : BGFX_STATE_BLEND_ADD;
  auto bind = [&](const Quad& q, float* rows) {
    if (!q.image) {
      rows[2] = rows[6] = .5f;
      return white_.Get();
    }
    const auto& m = q.inverse;
    rows[0] = m.a / q.image->width;
    rows[1] = m.c / q.image->width;
    rows[2] = m.x / q.image->width;
    rows[4] = m.b / q.image->height;
    rows[5] = m.d / q.image->height;
    rows[6] = m.y / q.image->height;
    // 角色预览在本帧较早的视图中绘制。按 AET 层序读取，不交给静态图集缓存持有。
    if (q.render_texture) {
      if (bgfx::getCaps()->originBottomLeft) {
        rows[4] = -rows[4];
        rows[5] = -rows[5];
        rows[6] = 1.f - rows[6];
      }
      return bgfx::TextureHandle{uint16_t(q.render_texture - 1)};
    }
    if (scene)
      cache.RenderStage(*q.image, SIZE_MAX);
    auto& tile = cache.tiles_[q.image->revision];
    tile.used = cache.frame_;
    if (!scene && !tile.texture)
      tile.texture.Update(*q.image);
    return tile.texture.Get();
  };
  for (auto& cmd : draws) {
    float rows[16]{};
    auto tex = bind(cmd.sprite, rows);
    auto mask = bind(cmd.mask, rows + 8);
    auto vertex = [&](int x, int y) -> ImDrawVert {
      return {{float(x), float(y)},
              {x - .5f, y - .5f},
              IM_COL32(255, 255, 255, std::clamp(cmd.alpha, 0, 255))};
    };
    const auto& q = cmd.sprite;
    ImDrawVert verts[] = {vertex(q.left, q.top), vertex(q.right, q.top),
                          vertex(q.left, q.bottom), vertex(q.right, q.bottom)};
    bgfx::TransientVertexBuffer vb;
    bgfx::allocTransientVertexBuffer(&vb, 4, gui_.Layout());
    std::memcpy(vb.data, verts, sizeof(verts));
    bgfx::setVertexBuffer(0, &vb);
    bgfx::setTexture(0, gui_.Sampler(), tex, kClamp);
    bgfx::setTexture(1, sprite_mask_, mask, kClamp);
    bgfx::setUniform(sprite_rows_, rows, 4);
    const auto blend = cmd.mode == 5             ? add
                       : direct && cmd.mode == 6 ? kSceneMultiply
                                                 : kSpriteOver;
    bgfx::setState(kColor | BGFX_STATE_PT_TRISTRIP | blend);
    bgfx::submit(view, sprite_program_);
  }
  cache.Trim(scene);
  if (direct)
    return;
  // 透过 HDR 场景合成时借用现有离屏图。二维演出仍需要直绘到后景视图。
  if (scene && view == kBackSprites)
    pipeline_->SpriteBackground(bgfx::getTexture(cache.fb_), true);
  VideoQuad(gui_.BindFlat(bgfx::getTexture(cache.fb_)), composite, kSpriteOver,
            bgfx::getCaps()->originBottomLeft);
}

Renderer::Submission Renderer::end(const std::string& capture) {
  using Clock = std::chrono::steady_clock;
  using Millis = std::chrono::duration<float, std::milli>;
  const auto before = Clock::now();
  ImGui::Render();
  gui_.Draw(ImGui::GetDrawData(), w_, h_, kOverlay);
  const auto submitted = Clock::now();
  // 当前 bgfx 的 D3D12 默认交换链从上一个颜色缓冲读取截图。
  // 将 PNG 请求放到下一次提交，测光 blit 仍随当前画面提交，两者才属于同一时刻。
  const bool previous_buffer =
      !capture.empty() &&
      bgfx::getRendererType() == bgfx::RendererType::Direct3D12;
  if (!capture.empty()) {
    pipeline_->QueueMeterCapture(capture);
    if (!previous_buffer)
      bgfx::requestScreenShot(BGFX_INVALID_HANDLE, capture.c_str());
  }
  const auto frame_id = bgfx::frame();
  pipeline_->FrameComplete(frame_id);
  if (previous_buffer)
    bgfx::requestScreenShot(BGFX_INVALID_HANDLE, capture.c_str());
  return {Millis(submitted - before).count(),
          Millis(Clock::now() - submitted).count(), frame_id};
}

void Renderer::VerifyCaptures(size_t count) {
  bgfx::frame();
  bgfx::frame();
  if (bgfx::getRendererType() != bgfx::RendererType::Noop &&
      state_->saved != count)
    throw std::runtime_error("Expected " + std::to_string(count) +
                             " PNG files, saved " +
                             std::to_string(state_->saved.load()));
}

void Renderer::EndWarmup() {
  bgfx::frame();
  bgfx::frame();
}
}  // namespace anydiva
