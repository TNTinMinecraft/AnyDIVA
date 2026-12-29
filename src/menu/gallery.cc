#include "menu/gallery.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <map>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>

#include "gameplay/scores.h"
#include "media/media.h"
#include "menu/menu_locale.h"
#include "menu/rom_menu_art.h"
#include "pipeline/render.h"
#include "player/player.h"
#include "resources/archive.h"
#include "sprites/sprites_aet.h"

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace anydiva {
namespace {

using Page = Gallery::Page;
constexpr const char* kPages[]{"宣传剧场", "游玩记录", "本地排名",
                               "键盘教程", "制作人员", "版权信息"};

struct Film {
  const char* name;
  const char* movie;
  const char* audio;
  const char* poster;
};

constexpr Film kFilms[]{
    {"MEGA39s+", "MEGA39sOP", "MEGA39sOP", "05"},
    {"Arcade", "diva_adv_FHD", "diva_ac_adv", "01"},
    {"Arcade Version B", "diva_adv_B_FHD", "adv_2mix_master", "02"},
    {"Arcade Future Tone", "diva_adv_ft_FHD", "divaft_advertise", "03"},
    {"Arcade Future Tone with Photo Studio", "diva_adv_photostudio_FHD",
     "diva_adv_C_MIX_T3", "04"}};

// 从节目秒数得到分钟和秒，时钟回退的一帧不显示负值。
std::string ClockText(double seconds) {
  char text[32];
  auto n = static_cast<int>(std::max(0., seconds));
  std::snprintf(text, sizeof text, "%d:%02d", n / 60, n % 60);
  return text;
}

// 只读取原始授权图片，在解码前限制源长度与图像尺寸。坏图不应阻止阅读字幕。
SceneImage CopyrightNotice(const Rom& rom) {
  auto png = ArchiveRead(rom.Local("copyright.farc"), "copyright.png");
  int w{}, h{}, channels{};
  if (png.size() > 1024 * 1024 ||
      !stbi_info_from_memory(png.data(), int(png.size()), &w, &h, &channels) ||
      w <= 0 || w > 4096 || h <= 0 || h > 512)
    return {};
  std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
      stbi_load_from_memory(png.data(), int(png.size()), &w, &h, &channels, 4),
      stbi_image_free);
  if (!pixels)
    return {};
  return {w, h, {pixels.get(), pixels.get() + size_t(w) * h * 4}};
}

// 两套原始字幕均由透明动画页组成，只提交可见页，保留源纹理的文字分辨率。
struct Roll {
  std::string stem;
  sprites::Bank bank;
  sprites::Atlas atlas;
  const sprites::Layer* root{};

  // 根层指针借用本对象持有的 AET 数据，字幕页与图集必须选择相同的资源组。
  explicit Roll(const Rom& rom, Page page)
      : stem(page == Page::kStaff ? "nswgam_staff" : "nswgam_gallery"),
        bank(sprites::Read(sprites::AnimationPath(rom.root, stem), 64u << 20)),
        atlas(sprites::Load(rom.root, stem)) {
    auto key = page == Page::kStaff ? "staff__f" : "license__f";
    auto it = bank.roots.find(key);
    if (it == bank.roots.end() || !(it->second->end > it->second->start) ||
        atlas.empty())
      throw std::runtime_error("缺少滚动字幕资源  " + stem);
    root = it->second;
  }

  // AET 起止帧定义播放区间，帧率来自当前资源。
  double Duration() const { return (root->end - root->start) / bank.fps; }

  // seconds 是从根层起点算起的播放秒数。限制递归深度与访问总数，避免异常嵌套阻塞界面。
  template <class F>
  void Visit(double seconds, const sprites::Affine& viewport, F submit) const {
    int visits = 0;
    auto draw = [&](auto& self, const sprites::Layer& layer,
                    const sprites::Affine& parent, float frame, float opacity,
                    int depth) -> void {
      if (depth >= 32 || ++visits > 65536 || !layer.active ||
          frame < layer.start || frame >= layer.end)
        return;
      opacity *= layer.Opacity(frame);
      if (!(opacity > .001f))
        return;
      auto m = parent * layer.Project(frame);
      float local = layer.Time(frame);
      if (layer.children) {
        for (auto i = layer.children->rbegin(); i != layer.children->rend();
             ++i)
          self(self, *i, m, local, opacity, depth + 1);
      } else if (auto v = layer.video; v && !v->names.empty()) {
        auto f = std::floor(local * v->rate);
        if (!std::isfinite(f))
          return;
        auto& key =
            v->names[size_t(std::clamp(f, 0.f, float(v->names.size() - 1)))];
        if (!key.starts_with(stem + "_"))
          return;
        auto tile = atlas.find(key.substr(stem.size() + 1));
        if (tile != atlas.end())
          submit(tile->second, m, v->width, v->height, opacity);
      }
    };
    draw(draw, *root, viewport * bank.viewport,
         root->start + float(seconds * bank.fps), 1, 0);
  }
};

// 后台线程准备播放数据，纹理创建与上传留在界面线程。
struct Playback {
  const Page source;
  const int source_movie;
  std::unique_ptr<Movie> movie;
  std::unique_ptr<Audio> audio;
  std::unique_ptr<Roll> roll;
  double duration{}, offset{};
  Clock::time_point clock;
  bool running{};

  // 只有完整的 CPU 播放数据才交给主线程。中途取消时由工作线程回收部分解码结果。
  Playback(const Rom& rom, Page page, int index, bool silent, float volume,
           const std::atomic_bool& cancelled)
      : source(page), source_movie(page == Page::kTheater ? index : -1) {
    auto checkpoint = [&] {
      if (cancelled.load(std::memory_order_relaxed))
        throw std::runtime_error("Gallery loading cancelled");
    };
    checkpoint();
    if (page == Page::kTheater) {
      auto& film = kFilms[index];
      movie = std::make_unique<Movie>(
          rom.Local(std::string("movie/") + film.movie + ".usm"));
      checkpoint();
      if (!movie->Sample(0, true))
        throw std::runtime_error("无法读取影片首帧");
      checkpoint();
      audio = std::make_unique<Audio>(
          rom.Local(std::string("sound/bgm/") + film.audio + ".ogg"), silent,
          &cancelled);
      checkpoint();
      audio->SetVolume(volume);
      // Arcade 母带的音轨在画面结束后还有一段静音。
      duration = std::min(movie->Duration(), audio->Duration());
    } else {
      roll = std::make_unique<Roll>(rom, page);
      duration = roll->Duration();
    }
    if (!(duration > 0 && std::isfinite(duration)))
      throw std::runtime_error("无效的播放时长");
  }

  // 节目身份取自实际解码任务，不能用当前页面或时长推断。工作人员和版权页的时长相同。
  Gallery::PlaybackInfo Info() const {
    return {source, source_movie, duration};
  }

  // 优先使用音频时钟。无音轨的滚动字幕用单调时钟和上次定位的秒数。
  double Time() const {
    if (audio)
      return audio->Time();
    return offset +
           (running
                ? std::chrono::duration<double>(Clock::now() - clock).count()
                : 0.);
  }

  // 只在播放状态变化时调整时钟，多次收到焦点丢失不会重复累加暂停时长。
  void SetRunning(bool play) {
    if (play == running)
      return;
    if (audio)
      audio->Pause(!play);
    else {
      offset = Time();
      clock = Clock::now();
    }
    running = play;
  }

  // 目标为秒，保留末尾 10 毫秒，避免拖至最右端时立即退出播放。
  void Seek(double t) {
    t = std::clamp(t, 0., std::max(0., duration - .01));
    if (audio)
      audio->Seek(t);
    else {
      offset = t;
      clock = Clock::now();
    }
  }
};

// 每个画廊只保留一个后台线程、一项待载入请求和一份待回收播放数据。
// 切换节目只撤销请求，耗时的 USM 索引、音轨解码和旧播放器析构均不持有互斥锁。
class PlaybackLoader {
  struct Request {
    Page page;
    int film;
    bool silent;
    float volume;
    std::atomic_bool cancelled{};

    Request(Page p, int index, bool mute, float gain)
        : page(p), film(index), silent(mute), volume(gain) {}
  };

  struct Delivery {
    std::unique_ptr<Playback> player;
    std::exception_ptr failure;
  };

  const Rom& rom_;
  std::mutex mutex_;
  std::condition_variable_any changed_;
  std::shared_ptr<Request> current_, queued_;
  std::optional<Delivery> ready_;
  std::unique_ptr<Playback> retired_;
  // 必须最后声明。析构时先停止线程并等待其退出，再销毁队列、条件变量和互斥锁。
  std::jthread worker_;

  // current 的对象身份是提交凭据。过期的成功和异常都只在后台销毁，不得影响下一节目。
  void Run(std::stop_token stop) {
    while (!stop.stop_requested()) {
      std::shared_ptr<Request> job;
      std::unique_ptr<Playback> old;
      {
        std::unique_lock lock(mutex_);
        if (!changed_.wait(lock, stop, [&] { return queued_ || retired_; }))
          return;
        old = std::move(retired_);
        job = std::move(queued_);
      }
      old.reset();
      if (!job || job->cancelled.load(std::memory_order_relaxed))
        continue;
      Delivery delivery;
      try {
        delivery.player =
            std::make_unique<Playback>(rom_, job->page, job->film, job->silent,
                                       job->volume, job->cancelled);
      } catch (...) {
        delivery.failure = std::current_exception();
      }
      {
        std::lock_guard lock(mutex_);
        if (current_ == job)
          ready_.emplace(std::move(delivery));
      }
      changed_.notify_all();
    }
  }

 public:
  // 工作线程只借用挂载目录，所有菜单参数在提交时复制。
  explicit PlaybackLoader(const Rom& source) : rom_(source) {}

  ~PlaybackLoader() { Cancel(); }

  // 仅主线程读写当前请求的所有权。后台只在持锁时核对同一指针。
  bool Pending() const { return bool(current_); }

  // 线程首次播放才创建。线程创建失败时不留下永远无法完成的请求。
  void Start(Page page, int film, bool silent, float volume) {
    auto request = std::make_shared<Request>(page, film, silent, volume);
    if (!worker_.joinable())
      worker_ = std::jthread([this](std::stop_token token) { Run(token); });
    {
      std::lock_guard lock(mutex_);
      queued_ = current_ = std::move(request);
    }
    changed_.notify_one();
  }

  // 主线程先暂停旧声音，再将播放器移交后台。下次交付之前，工作线程必先清空旧播放器。
  void Cancel(std::unique_ptr<Playback> player = {}) {
    if (player && player->audio)
      player->audio->Pause(true);
    {
      std::lock_guard lock(mutex_);
      if (current_)
        current_->cancelled.store(true, std::memory_order_relaxed);
      queued_.reset();
      current_.reset();
      if (ready_) {
        player = std::move(ready_->player);
        ready_.reset();
      }
      if (player)
        retired_ = std::move(player);
    }
    changed_.notify_all();
  }

  // 实时播放只轮询，离线抽帧才等待。异常在主线程重抛一次，随即允许重新载入。
  std::unique_ptr<Playback> Take(bool wait) {
    Delivery item;
    {
      std::unique_lock lock(mutex_);
      if (wait)
        changed_.wait(lock, [&] { return !current_ || ready_.has_value(); });
      if (!ready_)
        return {};
      item = std::move(*ready_);
      ready_.reset();
      current_.reset();
    }
    if (item.failure)
      std::rethrow_exception(item.failure);
    return std::move(item.player);
  }
};

struct PageTexture {
  Texture texture;
  unsigned generation{};
};

// 6B6B1E 把等级条挂在 statistics_table 的 p_prayer_rank_c 上。记录页由 ImGui
// 排版，仅取这个槽的 500×50 原始内容，按 1:1 合成一次，随后只保留裁好的贴图。
SceneImage GalleryRankImage(const Rom& source, const PlayerRank& rank) {
  using namespace rom_menu_internal;
  MenuCanvas canvas;
  canvas.BeginFrame();
  AnimationBook book(canvas, "nswgam_gallery", source);
  const auto slot = book.Anchor("statistics_table", "p_prayer_rank_c",
                                book.Loop("statistics_table", 0, false));
  if (slot.w <= 0 || slot.w > sprites::kScreenW || slot.h <= 0 ||
      slot.h > sprites::kScreenH)
    throw std::runtime_error("Missing gallery rank slot");
  constexpr float scale = 1.f / kCanvasScale;
  const LayoutAnchor center{.x = slot.w * scale / 2,
                            .y = slot.h * scale / 2,
                            .sx = scale,
                            .sy = scale,
                            .alpha = slot.alpha};
  if (!DrawPlayerRank(book, rank, center))
    throw std::runtime_error("Missing gallery rank artwork");
  SceneImage sheet;
  sprites::Canvas batch(sheet);
  batch.pending = canvas.Commands();
  if (!batch.Finish())
    throw std::runtime_error("Empty gallery rank artwork");
  SceneImage result;
  result.width = int(slot.w);
  result.height = int(slot.h);
  const int pitch = result.width * 4;
  result.rgba.resize(pitch * result.height);
  for (int y = 0; y < result.height; ++y)
    std::copy_n(sheet.rgba.data() + y * sheet.width * 4, pitch,
                result.rgba.data() + y * pitch);
  return result;
}
}  // namespace

struct Gallery::State {
  const Rom& rom;
  const Options& opts;
  const Scores& scores;
  Page page = Page::kTheater;
  bool active{}, alternate{}, follow{}, paused{}, stop_next{}, direct{};
  float stage_volume = 1.f;
  int film{}, index{}, uploaded = -1;
  std::vector<ScoreRow> records;
  std::optional<Selection> result;
  std::string message;
  PlaybackLoader loading;
  std::unique_ptr<Playback> player;
  Clock::time_point controls_until{};
  float scrub = -1;
  bool seeking{};
  Texture frame, notice, tutorial;
  std::string menu_language;
  PlayerRank rank;
  Texture rank_texture;
  float rank_aspect = 1;
  bool rank_loaded{};
  std::array<Texture, std::size(kFilms)> posters;
  std::array<double, std::size(kFilms)> lengths{};
  bool posters_loaded{}, notice_loaded{}, tutorial_loaded{};
  float notice_aspect = 1;
  std::map<const sprites::Tile*, PageTexture> textures;
  unsigned generation{};

  State(const Rom& r, const Options& o, const Scores& s)
      : rom(r), opts(o), scores(s), loading(r) {}

  bool Playing() const { return player || loading.Pending(); }

  bool List() const { return page == Page::kRecords || page == Page::kRanking; }

  void ShowControls() {
    controls_until = Clock::now() + std::chrono::milliseconds(2500);
  }

  // 主线程释放 bgfx 资源，后台撤销尚未交付的请求或收回已暂停的播放器。
  void Stop() {
    textures.clear();
    frame.Clear();
    loading.Cancel(std::move(player));
    paused = stop_next = seeking = false;
    uploaded = -1;
    scrub = -1;
  }

  // 即使后台尚未返回播放器也记录暂停意图，首帧要沿用它。
  void Pause(bool value) {
    paused = value;
    if (player)
      player->SetRunning(!paused);
    ShowControls();
  }

  // 上一次失败可能发生在已取走结果、尚未绘制下一帧之间。立即重试不得继承旧的停止标记。
  void Start() {
    if (Playing())
      return;
    if (stop_next)
      Stop();
    message.clear();
    ShowControls();
    try {
      loading.Start(page, film, opts.check || opts.muted, stage_volume);
    } catch (const std::exception& error) {
      // 线程或请求分配失败时仍可通过当前页重新发起播放。
      message = error.what();
    }
  }

  // F 在记录页切换未游玩条目的可见性，在排名页切换主排序字段。刷新后选中首行。
  void ListScores() {
    index = 0;
    follow = true;
    auto view = page == Page::kRanking
                    ? (alternate ? ScoreView::kByAccuracy : ScoreView::kByScore)
                    : (alternate ? ScoreView::kPlayed : ScoreView::kAll);
    records = scores.List(rom.songs, view);
  }

  // 页面切换清除旧选择。记录页重建本地排名，字幕页自动开始载入。
  void Open(Page target) {
    if (Playing() || stop_next)
      Stop();
    result.reset();
    page = target;
    active = true;
    alternate = false;
    follow = true;
    direct = false;
    message.clear();
    if (List())
      ListScores();
    if (page == Page::kStaff || page == Page::kLicense)
      Start();
  }

  // 隐藏画廊时立即释放 UI 纹理和未取走的选择，防止新页面误用上一条动作。
  void Close() {
    Stop();
    active = false;
    result.reset();
    for (auto& poster : posters)
      poster.Clear();
    tutorial.Clear();
    notice.Clear();
    rank_texture.Clear();
    rank_loaded = false;
    posters_loaded = notice_loaded = tutorial_loaded = false;
  }

  // 按 ROM 的排序选择第一份可启动的教学谱。键盘确认与页面展示使用同一筛选条件。
  const Song* TutorialSong() const {
    for (const auto& song : rom.songs) {
      if (!song.tutorial)
        continue;
      for (const auto& chart : song.charts)
        if (chart.exists && chart.label == "EASY")
          return &song;
    }
    return nullptr;
  }

  // 教程及记录只提交一次选曲请求，影片和字幕使用画廊自己的播放器。
  void Accept() {
    if (page == Page::kTutorial) {
      if (const auto* song = TutorialSong())
        result = Selection{song->id, 0, true};
    } else if (List()) {
      if (!records.empty())
        result = Selection{records[index].pv, records[index].level, false};
    } else
      Start();
  }

  // 直接播放按 Esc 返回调用方，从画廊内开始的节目先返回该节目的选择页。
  void Key(SDL_Keycode key) {
    if (!active)
      return;
    if (key == SDLK_ESCAPE || key == SDLK_F5) {
      if (Playing() && !direct)
        Stop();
      else
        Close();
      return;
    }
    bool enter =
        key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE;
    int direction =
        key == SDLK_LEFT || key == SDLK_UP || key == SDLK_PAGEUP        ? -1
        : key == SDLK_RIGHT || key == SDLK_DOWN || key == SDLK_PAGEDOWN ? 1
                                                                        : 0;
    bool paging = key == SDLK_PAGEUP || key == SDLK_PAGEDOWN;
    if (Playing()) {
      if (enter)
        Pause(!paused);
      else if (player && (direction || key == SDLK_HOME)) {
        player->Seek(key == SDLK_HOME
                         ? 0.
                         : player->Time() + direction * (paging ? 20. : 5.));
        ShowControls();
      }
      return;
    }
    if (key >= SDLK_1 && key <= SDLK_6) {
      Open(Page(key - SDLK_1));
      return;
    }
    if (enter) {
      Accept();
      return;
    }
    if (List() && key == SDLK_f) {
      alternate = !alternate;
      ListScores();
      return;
    }
    if (!List() && page != Page::kTheater)
      return;
    int& current = List() ? index : film;
    int count = List() ? int(records.size()) : int(std::size(kFilms));
    if (!count)
      return;
    if (key == SDLK_HOME)
      current = 0;
    else if (key == SDLK_END)
      current = count - 1;
    else if (direction) {
      if (List())
        current = std::clamp(
            current +
                direction *
                    ((paging || key == SDLK_LEFT || key == SDLK_RIGHT) ? 8 : 1),
            0, count - 1);
      else
        current = (current + direction + count) % count;
    } else
      return;
    follow = true;
  }

  // 逐帧剔除视口外的字幕页，上传可见纹理并回收超过两帧未使用的页。
  void DrawRoll(ImDrawList& draw, ImVec2 lo, ImVec2 hi, double seconds) {
    ++generation;
    draw.PushClipRect(lo, hi, true);
    auto submit = [&](const sprites::Tile& tile, const sprites::Affine& m,
                      int w, int h, float alpha) {
      auto point = [&](float x, float y) {
        return ImVec2{m.a * x + m.c * y + m.x, m.b * x + m.d * y + m.y};
      };
      ImVec2 a = point(0, 0), b = point(float(w), 0),
             c = point(float(w), float(h)), d = point(0, float(h));
      if (std::max({a.x, b.x, c.x, d.x}) <= lo.x ||
          std::min({a.x, b.x, c.x, d.x}) >= hi.x ||
          std::max({a.y, b.y, c.y, d.y}) <= lo.y ||
          std::min({a.y, b.y, c.y, d.y}) >= hi.y)
        return;
      auto& cached = textures[&tile];
      cached.generation = generation;
      if (!cached.texture)
        cached.texture.Update(tile.Decode());
      draw.AddImageQuad(cached.texture.Id(), a, b, c, d, {0, 0}, {1, 0}, {1, 1},
                        {0, 1},
                        IM_COL32(255, 255, 255, int(alpha * 255 + .5f)));
    };
    sprites::Affine viewport{(hi.x - lo.x) / 1280, 0,    0,
                             (hi.y - lo.y) / 720,  lo.x, lo.y};
    try {
      player->roll->Visit(seconds, viewport, submit);
    } catch (...) {
      draw.PopClipRect();
      throw;
    }
    draw.PopClipRect();
    std::erase_if(textures, [&](auto& t) {
      return generation - t.second.generation > 2;
    });
  }

  // 在主线程核实已交付的设备，不过早启动声音或上传纹理。就绪后重复读取不改变当前位置。
  std::optional<PlaybackInfo> PreparePlayback() {
    if (player)
      return player->Info();
    if (!loading.Pending())
      return {};
    player = loading.Take(opts.check);
    if (!player)
      return {};
    // 加载期间主线程可能已收到设备拔出事件，接管音频后再确认一次设备状态。
    if (player->audio && player->audio->Audible()) {
      const auto id = player->audio->DeviceId();
      if (SDL_GetAudioDeviceStatus(id) == SDL_AUDIO_STOPPED)
        player->audio->DeviceRemoved(id);
    }
    ShowControls();
    return player->Info();
  }

  // 画面等比居中。首帧就绪后才启动播放时钟，加载中收到的暂停请求继续有效。
  void Playback() {
    auto size = ImGui::GetIO().DisplaySize;
    auto& draw = *ImGui::GetBackgroundDrawList();
    draw.AddRectFilled({0, 0}, size, IM_COL32_BLACK);
    if (!PreparePlayback()) {
      const char* text = "正在载入    Esc 返回";
      auto bounds = ImGui::CalcTextSize(text);
      draw.AddText({(size.x - bounds.x) * .5f, (size.y - bounds.y) * .5f},
                   IM_COL32_WHITE, text);
      return;
    }
    double time = player->Time();
    if (time >= player->duration) {
      Stop();
      return;
    }
    float width = std::min(size.x, size.y * 16 / 9), height = width * 9 / 16;
    ImVec2 lo{(size.x - width) / 2, (size.y - height) / 2},
        hi{lo.x + width, lo.y + height};
    if (auto& movie = player->movie) {
      if (movie->Sample(time, opts.check) && uploaded != movie->frame) {
        frame.Update(movie->width, movie->height, movie->pixels.data());
        uploaded = movie->frame;
      }
      if (frame)
        draw.AddImage(frame.Id(), lo, hi);
    } else
      DrawRoll(draw, lo, hi, time);
    if (!paused && !player->running)
      player->SetRunning(true);
    PlaybackControls(time);
  }

  // 拖动时仅更新预览秒数，松手或点击重播时才让解码器跳转。
  void PlaybackControls(double time) {
    auto& io = ImGui::GetIO();
    auto size = io.DisplaySize;
    if (io.MouseDelta.x || io.MouseDelta.y)
      ShowControls();
    float bar = ImGui::GetFrameHeightWithSpacing() * 2 +
                ImGui::GetStyle().WindowPadding.y * 2;
    bool visible = paused || seeking || Clock::now() < controls_until;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        (!visible || io.MousePos.y < size.y - bar))
      Pause(!paused);
    if (!visible)
      return;
    ImGui::SetNextWindowPos({0, size.y - bar});
    ImGui::SetNextWindowSize({size.x, bar});
    ImGui::SetNextWindowBgAlpha(.9f);
    ImGui::Begin("##galleryTransport", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetNextItemWidth(-1);
    if (!seeking)
      scrub = float(time);
    bool changed =
        ImGui::SliderFloat("##galleryTime", &scrub, 0, float(player->duration),
                           "", ImGuiSliderFlags_NoInput);
    seeking = ImGui::IsItemActive();
    bool commit = ImGui::IsItemDeactivatedAfterEdit() || (changed && !seeking);
    if (ImGui::Button(paused ? "继续  Space" : "暂停  Space"))
      Pause(!paused);
    ImGui::SameLine();
    if (ImGui::Button("从头播放")) {
      scrub = 0;
      commit = true;
    }
    ImGui::SameLine();
    ImGui::Text("%s / %s     %s", ClockText(scrub).c_str(),
                ClockText(player->duration).c_str(),
                page == Page::kTheater ? kFilms[film].name : kPages[int(page)]);
    if (!message.empty()) {
      ImGui::SameLine();
      ImGui::TextColored({1, .7f, .4f, 1}, "%s", message.c_str());
    } else if (player->audio && !opts.muted && !opts.check &&
               !player->audio->Audible()) {
      ImGui::SameLine();
      ImGui::TextColored({1, .7f, .4f, 1}, "音频设备不可用，正在静音播放");
    } else if (ImGui::GetContentRegionAvail().x > 455) {
      ImGui::SameLine();
      ImGui::TextDisabled("← →  5 秒    PageUp / PageDown  20 秒");
    }
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), size.x - 122));
    if (ImGui::Button("返回  Esc", {-1, 0}))
      stop_next = true;
    ImGui::End();
    if (commit) {
      player->Seek(scrub);
      ShowControls();
    }
  }

  // 初次进入剧场时读取五部影片的封面和音频时长，缺图时保留文字入口。
  void LoadPosters() {
    if (posters_loaded)
      return;
    posters_loaded = true;
    for (size_t i = 0; i < posters.size(); ++i) {
      try {
        lengths[i] = OggDuration(
            rom.Local(std::string("sound/bgm/") + kFilms[i].audio + ".ogg"));
      } catch (const std::exception&) {
      }
    }
    try {
      auto atlas = sprites::Load(rom.root, "nswgam_gallery");
      for (size_t i = 0; i < posters.size(); ++i) {
        auto it = atlas.find(std::string("theater_pic_") + kFilms[i].poster);
        if (it != atlas.end())
          posters[i].UploadMaterial(it->second.Decode());
      }
    } catch (const std::runtime_error&) {
    }  // 缺少海报时仍保留影片入口。
  }

  // 封面列表和详情区共用 film 下标，开始播放时才加载完整媒体。
  void Theater() {
    LoadPosters();
    float width = std::min(425.f, ImGui::GetContentRegionAvail().x * .42f);
    if (ImGui::BeginChild("##films", {width, 0}, ImGuiChildFlags_Borders)) {
      ImGui::SeparatorText("宣传影片");
      for (int i = 0; i < int(std::size(kFilms)); ++i) {
        ImGui::PushID(i);
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2{0, .5f});
        if (ImGui::Selectable(kFilms[i].name, film == i,
                              ImGuiSelectableFlags_AllowDoubleClick,
                              {0, ImGui::GetFrameHeight() * 1.5f})) {
          film = i;
          if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            Start();
        }
        ImGui::PopStyleVar();
        if (i == film && follow)
          ImGui::SetScrollHereY();
        ImGui::PopID();
      }
      follow = false;
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##theaterDetail")) {
      auto& selected = kFilms[film];
      auto space = ImGui::GetContentRegionAvail();
      if (posters[film]) {
        float height = std::max(
            60.f, std::min(space.x * 682 / 1028,
                           space.y - 4 * ImGui::GetFrameHeightWithSpacing()));
        float w = height * 1028 / 682;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (space.x - w) / 2);
        ImGui::Image(posters[film].Id(), {w, height});
      }
      ImGui::SeparatorText(selected.name);
      ImGui::TextDisabled("%s.usm", selected.movie);
      ImGui::TextDisabled("%s.ogg    音轨 %s", selected.audio,
                          ClockText(lengths[film]).c_str());
      if (ImGui::Button("播放影片    Enter", {-1, 0}))
        Start();
    }
    ImGui::EndChild();
  }

  // 本次访问画廊期间等级不变，切换排序与筛选不重新读盘。无图形设备的测试
  // 和缺少画廊资源的安装均可查看同一份进度，加载失败不阻塞谱面表。
  void DrawRecordRank() {
    if (!rank.available)
      return;
    if (!rank_loaded && ImGui::GetIO().BackendRendererName) {
      rank_loaded = true;
      try {
        MenuLocale locale(rom, menu_language);
        const auto image = locale.OpenPair("nswgam_gallery", [&](const Rom& r) {
          return GalleryRankImage(r, rank);
        });
        rank_aspect = float(image.width) / image.height;
        rank_texture.Update(image);
      } catch (const std::runtime_error&) {
        rank_texture.Clear();
      }
    }
    if (!rank_texture) {
      rom_menu_internal::DrawRankProgress(rank);
      return;
    }
    const float available = ImGui::GetContentRegionAvail().x;
    const float width =
        std::min(available, ImGui::GetFrameHeight() * 1.3f * rank_aspect);
    if (width <= 0)
      return;
    ImGui::Image(rank_texture.Id(), {width, width / rank_aspect});
    const auto detail =
        "累计经验 " + std::to_string(rank.total) +
        (rank.maxed ? "    已满级"
                    : "    升级还需 " + std::to_string(rank.Remaining()));
    if (width + ImGui::GetStyle().ItemSpacing.x +
            ImGui::CalcTextSize(detail.c_str()).x <=
        available) {
      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(detail.c_str());
    } else {
      ImGui::SetItemTooltip("%s", detail.c_str());
    }
  }

  // 成绩表读取本地快照，双击或确认提交原 PV 和难度，不在此处启动演出。
  void ScoresPage() {
    bool ranking = page == Page::kRanking;
    if (!ranking)
      DrawRecordRank();
    if (ImGui::Checkbox(ranking ? "按达成率排名  F" : "仅看已有成绩  F",
                        &alternate))
      ListScores();
    ImGui::SameLine();
    ImGui::TextDisabled("%d 张谱面    双击或 Enter 返回曲库并选中谱面",
                        int(records.size()));
    if (!scores.error.empty())
      ImGui::TextColored({1, .6f, .4f, 1}, "%s", scores.error.c_str());
    if (records.empty()) {
      ImGui::TextDisabled("暂无本地成绩");
      return;
    }
    constexpr auto flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                           ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("##records", 7, flags))
      return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(ranking ? "名次" : "序号",
                            ImGuiTableColumnFlags_WidthFixed, 52);
    ImGui::TableSetupColumn("编号", ImGuiTableColumnFlags_WidthFixed, 72);
    ImGui::TableSetupColumn("曲名", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("难度", ImGuiTableColumnFlags_WidthFixed, 115);
    ImGui::TableSetupColumn("最佳分数", ImGuiTableColumnFlags_WidthFixed, 105);
    ImGui::TableSetupColumn("达成率", ImGuiTableColumnFlags_WidthFixed, 95);
    ImGui::TableSetupColumn("评级", ImGuiTableColumnFlags_WidthFixed, 125);
    ImGui::TableHeadersRow();
    ImGuiListClipper clip;
    clip.Begin(int(records.size()));
    if (follow)
      clip.IncludeItemByIndex(index);
    while (clip.Step())
      for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
        auto& row = records[i];
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushID(i);
        if (ImGui::Selectable(std::to_string(i + 1).c_str(), i == index,
                              ImGuiSelectableFlags_SpanAllColumns |
                                  ImGuiSelectableFlags_AllowDoubleClick)) {
          index = i;
          if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            Accept();
        }
        if (follow && i == index)
          ImGui::SetScrollHereY();
        ImGui::PopID();
        ImGui::TableNextColumn();
        ImGui::Text("PV%03d", row.pv);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(row.title.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(row.difficulty);
        if (!row.best.grade.empty()) {
          ImGui::TableNextColumn();
          ImGui::Text("%d", row.best.score);
          ImGui::TableNextColumn();
          ImGui::Text("%.2f%%", row.best.PackedAccuracy() / 100.);
          ImGui::TableNextColumn();
          ImGui::TextUnformatted(row.best.grade.c_str());
        } else {
          ImGui::TableNextColumn();
          ImGui::TextDisabled("未游玩");
        }
      }
    follow = false;
    ImGui::EndTable();
  }

  // 只有原始教学谱面可用时才允许启动练习，封面缺失不影响教学。
  void TutorialPage() {
    const auto* song = TutorialSong();
    if (!song) {
      ImGui::TextDisabled("未找到可用的 EASY 教程谱面");
      return;
    }
    if (!tutorial_loaded) {
      tutorial_loaded = true;
      try {
        tutorial.UploadMaterial(
            LoadCover(rom.root, song->id, song->audio_path));
      } catch (const std::runtime_error&) {
      }
    }
    if (tutorial) {
      float side = std::clamp(ImGui::GetContentRegionAvail().y, 100.f, 300.f);
      ImGui::Image(tutorial.Id(), {side, side});
      ImGui::SameLine(0, 25);
    }
    ImGui::BeginGroup();
    ImGui::SeparatorText("键盘教程");
    ImGui::Text("PV%03d    %s    EASY", song->id, song->title.c_str());
    ImGui::Spacing();
    ImGui::TextUnformatted(
        "音符    △  W / I       ○  D / L       ×  S / K       □  A / J");
    ImGui::TextUnformatted("滑动    左  Q / R / U / ←       右  E / Y / O / →");
    ImGui::TextUnformatted("同时出现多个音符时，同时按下对应按键。");
    ImGui::Spacing();
    ImGui::TextDisabled("使用练习模式，不会中途失败或写入成绩。");
    if (ImGui::Button("开始教程    Enter", {230, 0}))
      Accept();
    ImGui::EndGroup();
  }

  // 字幕停止后保留重新播放入口，版权页面额外显示 ROM 里的授权图片。
  void RollPage() {
    ImGui::SeparatorText(kPages[int(page)]);
    if (page == Page::kLicense) {
      if (!notice_loaded) {
        notice_loaded = true;
        try {
          auto image = CopyrightNotice(rom);
          if (image.height) {
            notice.Update(image);
            notice_aspect = float(image.width) / image.height;
          }
        } catch (const std::runtime_error&) {
        }
      }
      if (notice) {
        float w = std::min(713.f, ImGui::GetContentRegionAvail().x);
        ImGui::Image(notice.Id(), {w, w / notice_aspect});
      }
    }
    ImGui::TextUnformatted(
        "空格 暂停或继续    ← → 跳转 5 秒    PageUp / PageDown 跳转 20 秒    Home 回到开头");
    if (ImGui::Button("重新播放    Enter", {230, 0}))
      Start();
  }

  // 已提交给 ImGui 的纹理要存活至帧末。停止、播放异常和直接播放返回都在下一帧收尾。
  void Draw(std::string& error) {
    if (stop_next)
      Stop();
    if (direct && !Playing()) {
      if (!message.empty())
        error = message;
      Close();
      return;
    }
    if (Playing()) {
      try {
        Playback();
      } catch (const std::exception& e) {
        stop_next = true;
        message = e.what();
      } catch (...) {
        stop_next = true;
        message = "画廊播放失败";
      }
      return;
    }
    auto size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({8, 8});
    ImGui::SetNextWindowSize(
        {std::max(1.f, size.x - 16), std::max(1.f, size.y - 16)});
    ImGui::Begin("AnyDIVA - 画廊", nullptr,
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoScrollbar);
    bool leave = ImGui::Button("返回曲库  Esc");
    ImGui::SameLine();
    float width = std::floor((ImGui::GetContentRegionAvail().x -
                              5 * ImGui::GetStyle().ItemSpacing.x) /
                             6);
    for (int n = 0; n < int(std::size(kPages)); ++n) {
      if (n)
        ImGui::SameLine();
      bool current = n == int(page);
      if (current)
        ImGui::PushStyleColor(ImGuiCol_Button,
                              ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
      auto title = std::to_string(n + 1) + "  " + kPages[n];
      if (ImGui::Button(title.c_str(), {width, 0}))
        Open(Page(n));
      if (current)
        ImGui::PopStyleColor();
    }
    ImGui::Separator();
    auto& warning = message.empty() ? error : message;
    if (!warning.empty()) {
      if (ImGui::SmallButton("关闭错误"))
        warning.clear();
      ImGui::SameLine();
      ImGui::TextColored({1, .62f, .5f, 1}, "%s", warning.c_str());
    }
    if (leave)
      Close();
    else if (page == Page::kTheater)
      Theater();
    else if (List())
      ScoresPage();
    else if (page == Page::kTutorial)
      TutorialPage();
    else if (!Playing())
      RollPage();
    ImGui::End();
  }
};

Gallery::Gallery(const Rom& rom, const Options& options, const Scores& scores)
    : state_(std::make_unique<State>(rom, options, scores)) {
}

// 先在 UI 线程停止播放，State 随后等待唯一的解码线程退出，再由上层销毁 SDL。
Gallery::~Gallery() {
  state_->Stop();
}

void Gallery::Open(Page page, float stage_volume) {
  Open(page, stage_volume, state_->opts.menu_language);
}

// 从其他画廊标签切到游玩记录也要显示同一次打开时的进度及语言。
void Gallery::Open(Page page, float stage_volume,
                   std::string_view menu_language) {
  state_->menu_language = menu_language;
  state_->rank = state_->scores.Rank();
  state_->rank_loaded = false;
  state_->rank_texture.Clear();
  state_->stage_volume = stage_volume;
  state_->Open(page);
}

void Gallery::Play(Page page, int movie) {
  state_->film = std::clamp(movie, 0, int(std::size(kFilms)) - 1);
  state_->Open(page);
  state_->direct = true;
  if (page == Page::kTheater)
    state_->Start();
}

void Gallery::Close() {
  state_->Close();
}

std::optional<Gallery::PlaybackInfo> Gallery::PreparePlayback() {
  return state_->PreparePlayback();
}

bool Gallery::Active() const {
  return state_->active;
}

bool Gallery::Playing() const {
  return state_->Playing();
}

bool Gallery::Paused() const {
  return state_->paused;
}

void Gallery::Pause() {
  if (Playing())
    state_->Pause(true);
}

bool Gallery::DeviceRemoved(std::uint32_t id) noexcept {
  if (!state_->player || !state_->player->audio ||
      !state_->player->audio->DeviceRemoved(id))
    return false;
  state_->ShowControls();
  return true;
}

void Gallery::Key(SDL_Keycode key) {
  try {
    state_->Key(key);
  } catch (const std::exception& e) {
    state_->Stop();
    state_->message = e.what();
  }
}

void Gallery::Draw(std::string& error) {
  state_->Draw(error);
}

std::optional<Gallery::Selection> Gallery::Take() {
  return std::exchange(state_->result, {});
}
}  // namespace anydiva
