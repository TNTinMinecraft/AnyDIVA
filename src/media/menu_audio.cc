#include "media/menu_audio.h"

#include <SDL.h>

#include "media/audio_output.h"
#include "media/hitsound.h"
#define STB_VORBIS_HEADER_ONLY
#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <stb_vorbis.c>

#include "resources/asset_io.h"

namespace anydiva {
namespace {
using Pcm = std::vector<std::int16_t>;
constexpr int kOutputRate = hit_internal::kSampleRate;
constexpr size_t kMaxVoices = 32;

// 静音和挂起时不得调用。各输出共享 SDL 音频子系统，避免重复递增初始化计数。
bool EnsureAudio() {
  return (SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) ||
         SDL_InitSubSystem(SDL_INIT_AUDIO) == 0;
}

// SDL 的单输出驱动要求先关旧流再开新流。只为仍可用的目标重试，防止拔出设备打断旧流。
bool CanRetryExclusive(const std::string& name) {
  if (name.empty())
    return true;
  const int count = SDL_GetNumAudioDevices(0);
  for (int i = 0; i < count; ++i)
    if (const auto* device = SDL_GetAudioDeviceName(i, 0);
        device && name == device)
      return true;
  return false;
}

// 解码后统一为 44.1 kHz 交错立体声，缓存与混音器共享只读样本。循环点以秒计，负数表示缺失。
struct Decoded {
  std::shared_ptr<const Pcm> pcm;
  double loop_begin = -1, loop_end = -1;
  bool signal{};
};

// FArc 目录的偏移和长度采用大端序。
std::uint32_t Be32(const std::uint8_t* p) {
  return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
         (std::uint32_t(p[2]) << 8) | p[3];
}

// 只去除文本字段两端的空白，返回值借用原始缓冲区。
std::string_view Trim(std::string_view s) {
  const auto a = s.find_first_not_of(" \r\n\t");
  if (a == s.npos)
    return {};
  const auto b = s.find_last_not_of(" \r\n\t");
  return s.substr(a, b - a + 1);
}

// 按 256 KiB 分块读取。缺失、超预算、短读和取消均丢弃未完成的数据。
std::vector<std::uint8_t> ReadFile(const std::filesystem::path& path,
                                   std::stop_token cancel = {}) {
  if (cancel.stop_requested())
    return {};
  AssetInput f(path, std::ios::binary | std::ios::ate);
  auto n = f.tellg();
  if (cancel.stop_requested() || !f || n <= 0 || n > 512ll * 1024 * 1024)
    return {};
  std::vector<std::uint8_t> b(static_cast<size_t>(n));
  f.seekg(0);
  for (size_t i = 0; i < b.size();) {
    const auto count = std::min<size_t>(256 * 1024, b.size() - i);
    if (cancel.stop_requested() ||
        !f.read(reinterpret_cast<char*>(b.data() + i), count))
      return {};
    i += count;
  }
  return b;
}

// 按名称读取未压缩的 FArc 成员。返回的视图借用音效包，越界时返回空视图。
std::span<const std::uint8_t> Member(std::span<const std::uint8_t> bank,
                                     std::string_view name) {
  if (bank.size() < 12 || std::memcmp(bank.data(), "FArc", 4))
    return {};
  const auto bytes = Be32(bank.data() + 4);
  if (bytes < 4 || bytes > bank.size() - 8)
    return {};
  const size_t end = 8 + bytes;
  for (size_t pos = 12; pos < end;) {
    const char* key = reinterpret_cast<const char*>(bank.data() + pos);
    const char* nul = static_cast<const char*>(std::memchr(key, 0, end - pos));
    if (!nul || key == nul)
      return {};
    pos += size_t(nul - key) + 1;
    if (end - pos < 8)
      return {};
    const size_t off = Be32(bank.data() + pos),
                 size = Be32(bank.data() + pos + 4);
    if (std::string_view(key, nul) == name) {
      if (off < end || off > bank.size() || size > bank.size() - off ||
          size > 128 * 1024 * 1024)
        return {};
      return bank.subspan(off, size);
    }
    pos += 8;
  }
  return {};
}

// LOOP_BEGIN / LOOP_END 使用源文件的采样帧编号。先换算为秒，交给混音器统一定位。
std::pair<double, double> LoopTags(stb_vorbis* decoder, unsigned sample_rate) {
  double loop_begin = -1, loop_end = -1;
  auto comments = stb_vorbis_get_comment(decoder);
  for (int i = 0; i < comments.comment_list_length; ++i) {
    std::string_view c =
        comments.comment_list[i] ? comments.comment_list[i] : "";
    auto eq = c.find('=');
    if (eq == c.npos)
      continue;
    std::string key(c.substr(0, eq));
    for (char& ch : key)
      if (ch >= 'A' && ch <= 'Z')
        ch += 'a' - 'A';
    if (key != "loop_begin" && key != "loop_end")
      continue;
    try {
      double v = std::stod(std::string(Trim(c.substr(eq + 1))));
      if (v >= 0 && std::isfinite(v)) {
        v /= double(sample_rate);
        if (key == "loop_begin")
          loop_begin = v;
        else
          loop_end = v;
      }
    } catch (...) {
    }
  }
  return {loop_begin, loop_end};
}

// 试听按源采样率定位，四声道原唱由 Vorbis 混为立体声。错误或取消均返回空 PCM。
Decoded Decode(std::span<const std::uint8_t> bytes, double start = 0,
               double length = 0, std::stop_token cancel = {}) {
  if (cancel.stop_requested() || bytes.empty() ||
      bytes.size() > 256ull * 1024 * 1024)
    return {};
  int error{};
  auto* src =
      stb_vorbis_open_memory(bytes.data(), int(bytes.size()), &error, nullptr);
  if (!src)
    return {};
  std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)> d(src,
                                                             stb_vorbis_close);
  const auto info = stb_vorbis_get_info(d.get());
  if (info.sample_rate < 8000 || info.sample_rate > 192000 ||
      info.channels < 1 || info.channels > 8)
    return {};
  const auto [loop_begin, loop_end] = LoopTags(d.get(), info.sample_rate);
  const auto first = unsigned(std::llround(start * info.sample_rate));
  if (first && !stb_vorbis_seek(d.get(), first))
    return {};
  const size_t limit =
      length > 0
          ? size_t(std::llround(std::min(length, 600.) * info.sample_rate))
          : 600ull * info.sample_rate;
  std::vector<std::int16_t> native;
  std::array<std::int16_t, 32768> block{};
  for (;;) {
    if (cancel.stop_requested())
      return {};
    const auto n = std::min(block.size(), limit * 2 - native.size());
    if (!n)
      break;
    const int frames = stb_vorbis_get_samples_short_interleaved(
        d.get(), 2, block.data(), int(n));
    if (frames <= 0)
      break;
    if (native.size() > 512ull * 1024 * 1024 - size_t(frames) * 2)
      return {};
    native.insert(native.end(), block.begin(),
                  block.begin() + size_t(frames) * 2);
  }
  if (native.empty())
    return {};
  bool signal = false;
  for (size_t i = 0; i < native.size(); ++i) {
    if (!(i % 65536) && cancel.stop_requested())
      return {};
    if (std::abs(int(native[i])) > 8) {
      signal = true;
      break;
    }
  }
  if (info.sample_rate == kOutputRate)
    return {std::make_shared<Pcm>(std::move(native)), loop_begin, loop_end,
            signal};
  const size_t in_frames = native.size() / 2;
  const size_t out_frames =
      (std::uint64_t(in_frames) * kOutputRate + info.sample_rate - 1) /
      info.sample_rate;
  auto out = std::make_shared<Pcm>(out_frames * 2);
  for (size_t i = 0; i < out_frames; ++i) {
    if (!(i % 4096) && cancel.stop_requested())
      return {};
    const std::uint64_t pos = std::uint64_t(i) * info.sample_rate;
    const size_t j = std::min<size_t>(pos / kOutputRate, in_frames - 1);
    const float f = float(pos % kOutputRate) / kOutputRate;
    for (int c = 0; c < 2; ++c) {
      const float a = native[j * 2 + c],
                  b = native[std::min(j + 1, in_frames - 1) * 2 + c];
      (*out)[i * 2 + c] = static_cast<std::int16_t>(
          std::clamp(std::nearbyint(a + f * (b - a)), -32768.f, 32767.f));
    }
  }
  return {std::move(out), loop_begin, loop_end, signal};
}

// 根据成员头区分 DIVA 音效和 Vorbis，不依赖包内扩展名。
Decoded DecodeAny(std::span<const std::uint8_t> data) {
  if (data.size() >= 4 && std::memcmp(data.data(), "DIVA", 4) == 0) {
    auto d = hit_internal::DecodeDiva(data);
    return {std::move(d.pcm), -1, -1, d.signal};
  }
  return Decode(data);
}

// 源文件缓冲区只在解码期间存活，缓存和混音器共享解码后的样本。
Decoded DecodePath(const std::filesystem::path& path, double start = 0,
                   double length = 0, std::stop_token cancel = {}) {
  auto b = ReadFile(path, cancel);
  return Decode(b, start, length, cancel);
}

struct FEntry {
  std::string file;
  int bank{};
  float volume = 1;
  Decoded cached;
};

// 把 property.txt 名称映射到包成员，合并包级和条目音量后延迟解码。
void IndexSe(std::unordered_map<std::string, FEntry>& se, int index,
             std::span<const uint8_t> bank) {
  for (auto& entry : hit_internal::Properties(Member(bank, "property.txt"))) {
    if (Member(bank, entry.file).empty())
      continue;
    se.try_emplace(entry.name,
                   FEntry{std::move(entry.file), index, entry.gain, {}});
  }
}

// 防止非有限增益进入实时混音。
float Level(float gain) {
  return std::isfinite(gain) ? std::clamp(gain, 0.f, 1.f) : 0.f;
}

// 秒数按混音采样率四舍五入，边界最多指向尾后帧。
size_t FrameAt(double seconds, size_t maximum) {
  return size_t(
      std::llround(std::clamp(seconds * kOutputRate, 0., double(maximum))));
}

// 单个队列只保留最后一项。主题和试听各用一个实例，避免短试听排在整段主题解码之后。
// 解码线程只接收文件及时间范围，不访问 SDL 设备、混音器或页面状态。
class DecodeQueue {
  struct Job {
    std::filesystem::path path;
    double start, length;
    std::stop_source cancel;

    // 复制路径和秒数区间，解码不依赖选曲页上一次选择对象的生命周期。
    Job(const std::filesystem::path& p, double t, double n)
        : path(p), start(t), length(n) {}
  };

  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::shared_ptr<Job> requested_, queued_;
  std::optional<Decoded> completed_;
  // 按声明逆序析构，先停线程再销毁条件变量和互斥锁。
  std::jthread worker_;

  // 锁只保护单个待执行请求和返回值。解码期间允许新请求覆盖旧请求。
  void Run(std::stop_token shutdown) {
    std::unique_lock lock(mutex_);
    while (wake_.wait(lock, shutdown, [&] { return bool(queued_); })) {
      auto job = std::move(queued_);
      lock.unlock();
      Decoded result;
      try {
        result = DecodePath(job->path, job->start, job->length,
                            job->cancel.get_token());
      } catch (...) {
        // 空结果交给主线程报告失败。取消或被替换的结果在下面按请求身份丢弃。
      }
      lock.lock();
      if (requested_ == job)
        completed_.emplace(std::move(result));
    }
  }

 public:
  struct Result {
    Decoded audio;
    double start;
  };

  // jthread 的停止标记负责唤醒等待线程，单独的请求标记用于中断读盘和解码。
  ~DecodeQueue() { Cancel(); }

  // 成功的请求保留路径和区间，避免同曲切难度时重新定位。
  bool Matches(const std::filesystem::path& path, double start, double length) {
    std::lock_guard lock(mutex_);
    return requested_ && requested_->path == path &&
           requested_->start == start && requested_->length == length;
  }

  // 主线程在停止旧请求后提交。首次收到请求才创建工作线程。
  void Enqueue(const std::filesystem::path& path, double start, double length) {
    auto job = std::make_shared<Job>(path, start, length);
    if (!worker_.joinable())
      worker_ = std::jthread([this](std::stop_token stop) { Run(stop); });
    {
      std::lock_guard lock(mutex_);
      queued_ = requested_ = std::move(job);
    }
    wake_.notify_one();
  }

  // 无需等待工作线程退出。即使旧结果已经就绪也一起丢弃。
  void Cancel() {
    std::lock_guard lock(mutex_);
    if (requested_)
      requested_->cancel.request_stop();
    queued_.reset();
    requested_.reset();
    completed_.reset();
  }

  // 空 optional 表示仍在解码，有结果但无 PCM 表示失败，可在同一路径重试。
  std::optional<Result> Take() {
    std::lock_guard lock(mutex_);
    if (!completed_)
      return {};
    Result result{std::move(*completed_), requested_->start};
    completed_.reset();
    if (!result.audio.pcm)
      requested_.reset();
    return result;
  }
};
}  // namespace

struct MenuAudio::State {
  struct Voice {
    std::shared_ptr<const Pcm> pcm;
    size_t pos{};
    float gain = 1;
    bool active{};
  };

  struct Track {
    std::shared_ptr<const Pcm> pcm;
    size_t pos{}, loop_begin{}, loop_end{}, origin{};
    float gain{}, target{};
    int fade{};
    bool active{};
  };

  std::array<std::vector<uint8_t>, 2> banks;
  std::unordered_map<std::string, FEntry> se;
  std::array<std::filesystem::path, 3> themes;
  std::array<Decoded, 3> cached;
  Track bgm, outgoing;
  std::array<Voice, kMaxVoices> voices{};
  std::filesystem::path root;
  Voice hit_preview;  // 第 3 组独立于普通菜单操作音，只有这条使用打击音量。

  struct HitCache {
    int category = -1;
    int id{}, pv{};
    std::string difficulty;
    hit_internal::Sample sample;
  };

  std::array<HitCache, 4> recent_hits;
  size_t next_hit{};
  SDL_AudioDeviceID device{};
  using Clock = std::chrono::steady_clock;
  Clock::time_point retry_open{};
  std::mutex mutex;
  bool silent{}, suspended{}, known{}, signal{};
  int theme = 1;
  float bgm_volume = .7f, se_volume = .7f, button_volume = .7f;

  DecodeQueue previews, theme_jobs;
  PreviewStatus status = PreviewStatus::kIdle;
  ThemeStatus theme_state = ThemeStatus::kIdle;
  int pending_theme = -1;
  bool pending_fade = true;

  // 移动焦点时会立即发声，因此在主线程保留最近四个试听片段供反复切换。
  // 只把乐曲标准项与 PV、难度绑定，切换难度不会误用上一谱面的按键音。
  hit_internal::Sample HitSample(int category, int id, int pv,
                                 std::string_view difficulty) {
    if (category != 0 || id != 0) {
      pv = 0;
      difficulty = {};
    }
    for (const auto& cached_hit : recent_hits) {
      if (cached_hit.category == category && cached_hit.id == id &&
          cached_hit.pv == pv && cached_hit.difficulty == difficulty)
        return cached_hit.sample;
    }
    auto sample = hit_internal::Preview(root, category, id, pv, difficulty);
    if (sample.pcm) {
      recent_hits[next_hit] = {category, id, pv, std::string(difficulty),
                               sample};
      next_hit = (next_hit + 1) % recent_hits.size();
    }
    return sample;
  }

  // 无需等待正在读盘的旧页面。未提交的结果同请求一起作废，缓存只由主线程更新。
  void CancelTheme() {
    theme_jobs.Cancel();
    pending_theme = -1;
    theme_state = ThemeStatus::kIdle;
  }

  // 只有主线程改变试听状态，后台线程仅向队列提交结果。
  void CancelPreview() {
    previews.Cancel();
    status = PreviewStatus::kIdle;
  }

  // 跨页可能先停止试听再换主题。保留仍在淡出的声音，避免被静音轨道提前截断。
  void Retire(int fade) {
    if (!fade)
      outgoing = {};
    else if (bgm.active && (!outgoing.active || bgm.gain >= outgoing.gain)) {
      outgoing = std::move(bgm);
      outgoing.target = 0;
      outgoing.fade = fade;
      outgoing.active = outgoing.gain > 0;
    }
    bgm = {};
  }

  // 主线程持有混音锁后切换声轨。由此处释放旧 PCM，避免在实时回调中回收大块内存。
  void Start(const Decoded& d, size_t pos, size_t begin, size_t end,
             size_t origin, int fade) {
    Retire(fade);
    bgm = {d.pcm,      pos,  begin, end, origin, fade ? 0.f : bgm_volume,
           bgm_volume, fade, true};
    signal = d.signal;
  }

  // 试听缓存从片段首帧开始，单独记录原文件偏移供界面查询。
  void PlayPreview(const Decoded& d, double start_time) {
    std::lock_guard lock(mutex);
    Start(d, 0, 0, d.pcm->size() / 2,
          FrameAt(start_time, 3600ull * kOutputRate), kOutputRate / 3);
    status = PreviewStatus::kPlaying;
  }

  // 主题选择与是否当场切换分离。较慢的主题解码可能晚于试听完成，此时仅供停止试听后恢复。
  void SelectTheme(int selected, bool fade, bool end_preview = false) {
    theme_state = ThemeStatus::kReady;
    const bool keep_playing =
        theme == selected && bgm.active && status != PreviewStatus::kPlaying;
    theme = selected;
    if (end_preview)
      CancelPreview();
    if (status == PreviewStatus::kPlaying || keep_playing)
      return;
    const auto& d = cached[selected];
    const auto frames = d.pcm->size() / 2;
    auto begin = FrameAt(d.loop_begin, frames),
         end = FrameAt(d.loop_end, frames);
    if (end <= begin) {
      begin = 0;
      end = frames;
    }
    {
      std::lock_guard lock(mutex);
      Start(d, 0, begin, end, 0, fade ? kOutputRate / 3 : 0);
    }
    Open();
  }

  // 试听可能已在换页时淡出。此时仅用上次成功的缓存恢复菜单，保留失败状态供界面提示和重试。
  // SelectTheme 会保留正在播放的主题游标，也不会打断尚未结束的试听。
  void FailTheme() {
    if (cached[theme].pcm)
      SelectTheme(theme, true);
    theme_state = ThemeStatus::kFailed;
  }

  // 只在前台轮询，不等待读盘。失败的主题可重试，成功后缓存至菜单销毁。
  void PollTheme() {
    if (pending_theme < 0)
      return;
    auto result = theme_jobs.Take();
    if (!result)
      return;
    int selected = std::exchange(pending_theme, -1);
    if (!result->audio.pcm) {
      FailTheme();
      return;
    }
    cached[selected] = std::move(result->audio);
    SelectTheme(selected, pending_fade);
  }

  // 累加一帧的两个声道，每次相加后饱和到有符号 16 位，混音顺序会影响削波结果。
  static void Add(std::int16_t* dst, const Pcm& pcm, size_t pos, float gain) {
    for (int c = 0; c < 2; ++c) {
      int n = dst[c] + int(std::nearbyint(float(pcm[pos * 2 + c]) * gain));
      dst[c] = static_cast<std::int16_t>(std::clamp(n, -32768, 32767));
    }
  }

  // 游标和淡变计数均以立体声帧计。循环终点不取样，淡出结束只停用声轨。
  static void MixTrack(Track& track, bool retiring, std::int16_t* out,
                       size_t frames) {
    if (!track.active)
      return;
    for (size_t f = 0; f < frames; ++f) {
      if (track.fade) {
        track.gain += (track.target - track.gain) / float(track.fade);
        if (!--track.fade)
          track.gain = track.target;
      }
      Add(out + f * 2, *track.pcm, track.pos, track.gain);
      if (++track.pos == track.loop_end)
        track.pos = track.loop_begin;
      if (retiring && !track.fade) {
        track.active = false;
        break;
      }
    }
  }

  // 操作音和独立试听均只读到自身结尾，Mix 循环片段在菜单里也只播一次。
  static void MixVoice(Voice& voice, std::int16_t* out, size_t frames,
                       float volume) {
    if (!voice.active)
      return;
    const auto count = std::min(frames, voice.pcm->size() / 2 - voice.pos);
    for (size_t f = 0; f < count; ++f)
      Add(out + f * 2, *voice.pcm, voice.pos++, voice.gain * volume);
    if (voice.pos == voice.pcm->size() / 2)
      voice.active = false;
  }

  // SDL 和离线验证共用此入口。回调不读文件、不分配 PCM，也不等待试听队列。
  static void SDLCALL Callback(void* ptr, Uint8* bytes, int size) noexcept {
    auto& s = *static_cast<State*>(ptr);
    std::lock_guard lock(s.mutex);
    std::memset(bytes, 0, size_t(size));
    if (s.suspended)
      return;
    const size_t frames = size_t(size) / (2 * sizeof(std::int16_t));
    auto* out = reinterpret_cast<std::int16_t*>(bytes);
    MixTrack(s.outgoing, true, out, frames);
    MixTrack(s.bgm, false, out, frames);
    for (auto& voice : s.voices)
      MixVoice(voice, out, frames, s.se_volume);
    MixVoice(s.hit_preview, out, frames, s.button_volume);
  }

  // 菜单和试听共用固定格式。SDL 回调借用当前 State，直到设备关闭。
  SDL_AudioSpec Wanted() noexcept {
    SDL_AudioSpec wanted{};
    wanted.freq = kOutputRate;
    wanted.format = AUDIO_S16SYS;
    wanted.channels = 2;
    wanted.samples = 1024;
    wanted.callback = Callback;
    wanted.userdata = this;
    return wanted;
  }

  // 剧场可能还在后台关闭旧设备，失败时只延迟重试一次。
  void Open(bool allow_retry = true) noexcept {
    if (device || silent || suspended)
      return;
    retry_open = {};
    if (EnsureAudio())
      device = OpenAudioOutput(Wanted());
    if (device)
      SDL_PauseAudioDevice(device, 0);
    else if (allow_retry)
      retry_open = Clock::now() + std::chrono::milliseconds(400);
  }

  // 关闭会等待 SDL 回调完成，调用方必须先释放混音锁。
  void Close() noexcept {
    retry_open = {};
    if (device) {
      SDL_CloseAudioDevice(device);
      device = 0;
    }
  }

  // 退出淡变后仅由主线程释放大块 PCM。取不到锁时留给下一帧，避免阻塞混音回调。
  void ReleaseTail() {
    std::shared_ptr<const Pcm> expired;
    {
      std::unique_lock lock(mutex, std::try_to_lock);
      if (lock && !outgoing.active)
        expired = std::move(outgoing.pcm);
    }
  }
};

// 启动只加载两个短音效包并记录原始主题路径，首次选择才解码主题。
MenuAudio::MenuAudio(const std::filesystem::path& root, bool silent)
    : state_(std::make_unique<State>()) {
  state_->silent = silent;
  state_->root = root;
  auto sound = root / "sound";
  state_->banks = {ReadFile(sound / "se_ft.farc"),
                   ReadFile(sound / "se_sel.farc")};
  for (int i = 0; i < 2; ++i)
    IndexSe(state_->se, i, state_->banks[i]);
  const auto bgm = sound / "bgm";
  state_->themes = {bgm / "selector_vox_lp.ogg", bgm / "selector_verB_a_lp.ogg",
                    bgm / "selector_ft_lp.ogg"};
  state_->known =
      std::any_of(state_->themes.begin(), state_->themes.end(), [](auto& p) {
        std::error_code ec;
        return AssetIsFile(p, ec);
      });
}

// 回调参数指向 State，先关闭设备等最后一次回调返回，再释放缓存和试听队列。
MenuAudio::~MenuAudio() {
  state_->Close();
}

bool MenuAudio::Ready() const noexcept {
  return state_->known;
}

// 循环标签无效时回退到整轨。先解码成功再替换，避免资源缺失时打断当前音乐。
bool MenuAudio::MenuBgm(int theme, bool fade) noexcept {
  try {
    if (state_->suspended || theme < 0 || theme > 2)
      return false;
    auto& d = state_->cached[theme];
    if (!d.pcm)
      d = DecodePath(state_->themes[theme]);
    if (!d.pcm)
      return false;
    state_->CancelTheme();
    state_->SelectTheme(theme, fade, true);
    return true;
  } catch (...) {
    return false;
  }
}

// 主题切换不在 UI 线程读盘。已缓存的主题可立即恢复，已排队的同一主题不重启解码。
bool MenuAudio::RequestTheme(int theme, bool fade) noexcept {
  if (state_->suspended || theme < 0 || theme > 2)
    return false;
  if (state_->pending_theme == theme)
    return true;
  state_->CancelTheme();
  if (state_->cached[theme].pcm) {
    state_->SelectTheme(theme, fade);
    return true;
  }
  try {
    state_->theme_jobs.Enqueue(state_->themes[theme], 0, 0);
    state_->pending_theme = theme;
    state_->pending_fade = fade;
    state_->theme_state = ThemeStatus::kLoading;
    return true;
  } catch (...) {
    state_->FailTheme();
    return false;
  }
}

MenuAudio::ThemeStatus MenuAudio::GetThemeStatus() const noexcept {
  return state_->theme_state;
}

bool MenuAudio::PreviewHit(int category, int id, int pv,
                           std::string_view difficulty) noexcept {
  // 每次移动先停止上一项。解码在设备锁外进行，换到缺失项时旧声音也不会继续响。
  StopHitPreview();
  if (state_->suspended || category < 0 || category >= int(kHitCounts.size()) ||
      id < 0 || id >= kHitCounts[category])
    return false;
  try {
    auto sample = state_->HitSample(category, id, pv, difficulty);
    if (!sample.pcm)
      return false;
    state_->Open();
    if (!state_->silent && !state_->device)
      return false;
    std::lock_guard lock(state_->mutex);
    state_->signal = sample.signal;
    state_->hit_preview = {std::move(sample.pcm), 0, sample.gain, true};
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

void MenuAudio::StopHitPreview() noexcept {
  std::lock_guard lock(state_->mutex);
  state_->hit_preview = {};
}

// 缓存解码后的短音效，32 路都在使用时替换已经播放最久的一路。
bool MenuAudio::Operation(std::string_view name, float gain) noexcept {
  try {
    auto it = state_->se.find(std::string(name));
    if (it == state_->se.end() || !std::isfinite(gain))
      return false;
    if (state_->suspended)
      return false;
    // 无输出时不积压按键音，避免重连后补播。
    state_->Open();
    if (!state_->device && !state_->silent)
      return false;
    auto& entry = it->second;
    if (!entry.cached.pcm)
      entry.cached = DecodeAny(Member(state_->banks[entry.bank], entry.file));
    if (!entry.cached.pcm)
      return false;
    {
      std::lock_guard lock(state_->mutex);
      auto& voices = state_->voices;
      auto v = std::find_if(voices.begin(), voices.end(),
                            [](const State::Voice& v) { return !v.active; });
      if (v == voices.end())
        v = std::max_element(
            voices.begin(), voices.end(),
            [](const auto& a, const auto& b) { return a.pos < b.pos; });
      state_->signal = entry.cached.signal;
      *v = {entry.cached.pcm, 0, std::clamp(gain * entry.volume, 0.f, 2.f),
            true};
    }
    return true;
  } catch (...) {
    return false;
  }
}

// 同步路径等新片段解码成功后才取消原试听，失败时现有游标不变。
bool MenuAudio::Preview(const std::filesystem::path& path, double start,
                        double length) noexcept {
  try {
    if (state_->suspended || !std::isfinite(start) || !std::isfinite(length) ||
        start < 0 || start > 3600)
      return false;
    auto d = DecodePath(path, start, length);
    if (!d.pcm)
      return false;
    state_->CancelPreview();
    state_->PlayPreview(d, start);
    state_->Open();
    return true;
  } catch (...) {
    return false;
  }
}

// 相同录音及区间沿用当前游标，切曲时作废旧请求并转入等待。
bool MenuAudio::RequestPreview(const std::filesystem::path& path, double start,
                               double length) noexcept {
  try {
    if (state_->suspended || path.empty() || !std::isfinite(start) ||
        !std::isfinite(length) || start < 0 || start > 3600 || length <= 0 ||
        length > 600)
      return false;
    if (state_->previews.Matches(path, start, length))
      return true;
    StopPreview();
    state_->previews.Enqueue(path, start, length);
    state_->status = PreviewStatus::kLoading;
    return true;
  } catch (...) {
    return false;
  }
}

MenuAudio::PreviewStatus MenuAudio::GetPreviewStatus() const noexcept {
  return state_->status;
}

// 尚未提交的试听只需取消任务，不能重启仍在播放的主题。已提交的片段按需与主题交叉淡变。
void MenuAudio::StopPreview(bool restore_theme) noexcept {
  if (state_->status == PreviewStatus::kIdle)
    return;
  if (state_->status != PreviewStatus::kPlaying) {
    state_->CancelPreview();
    return;
  }
  // 首帧手动试听可先于主题解码完成。此时保留异步任务，绝不在停止试听时同步解码整首主题。
  if (restore_theme && state_->pending_theme < 0 &&
      state_->cached[state_->theme].pcm && MenuBgm(state_->theme, true))
    return;
  state_->CancelPreview();
  std::lock_guard lock(state_->mutex);
  state_->Retire(kOutputRate / 3);
}

// 先使异步结果失效，再清空当前声轨，防止下次 Update() 把旧片段重新送入混音器。
void MenuAudio::Stop() noexcept {
  state_->CancelTheme();
  state_->CancelPreview();
  std::lock_guard lock(state_->mutex);
  state_->bgm = {};
  state_->outgoing = {};
  state_->signal = false;
  state_->hit_preview = {};
  for (auto& v : state_->voices)
    v.active = false;
}

// 进入演出时保留主题，正在试听的片段和一次性操作音不在返回时补播。
void MenuAudio::Suspend() noexcept {
  const bool was_preview = state_->status == PreviewStatus::kPlaying;
  state_->CancelTheme();
  state_->CancelPreview();
  {
    std::lock_guard lock(state_->mutex);
    state_->suspended = true;
    if (was_preview)
      state_->bgm = {};
    state_->outgoing = {};
    state_->hit_preview = {};
    for (auto& v : state_->voices)
      v.active = false;
  }
  state_->Close();
}

// 仅主线程可恢复设备和替换混音器中的指针。没有结果时直接返回，不等待解码。
void MenuAudio::Update() noexcept {
  if (state_->suspended) {
    {
      std::lock_guard lock(state_->mutex);
      state_->suspended = false;
    }
    if (state_->bgm.active) {
      state_->theme_state = ThemeStatus::kReady;
      state_->Open();
    }
  }
  state_->ReleaseTail();
  // 只有挂起前的主题或试听仍在等待输出时才重试，避免空闲菜单占用演出设备。
  if (!state_->device && state_->retry_open != State::Clock::time_point{} &&
      state_->bgm.active && State::Clock::now() >= state_->retry_open)
    state_->Open(false);
  state_->PollTheme();
  if (state_->status != PreviewStatus::kLoading)
    return;
  auto result = state_->previews.Take();
  if (!result)
    return;
  if (!result->audio.pcm) {
    state_->status = PreviewStatus::kFailed;
    return;
  }
  state_->PlayPreview(result->audio, result->start);
  state_->Open();
}

bool MenuAudio::ChangeOutput(const std::string& name) {
  if (name.find('\0') != std::string::npos)
    return false;
  if (state_->silent || state_->suspended) {
    SetAudioOutput(name);
    return true;
  }
  if (!EnsureAudio())
    return false;
  const auto wanted = state_->Wanted();
  // 新设备保持暂停。先让旧回调退出再启动新设备，避免同一段音乐同时被推进两次。
  auto candidate = SelectAudioOutput(wanted, name);
  if (!candidate && state_->device && CanRetryExclusive(name)) {
    state_->Close();
    candidate = SelectAudioOutput(wanted, name);
    if (!candidate)
      state_->Open();
  }
  if (!candidate)
    return false;
  state_->Close();
  state_->device = candidate;
  SDL_PauseAudioDevice(candidate, 0);
  return true;
}

std::uint32_t MenuAudio::DeviceId() const noexcept {
  return state_->device;
}

bool MenuAudio::DeviceRemoved(std::uint32_t id) noexcept {
  if (!id || state_->device != id)
    return false;
  // SDL_CloseAudioDevice 会等待回调返回，关闭期间不能占用回调需要的锁。
  state_->Close();
  state_->outgoing = {};
  state_->hit_preview = {};
  for (auto& voice : state_->voices)
    voice.active = false;
  // 保留最后混到的位置，重连后从零增益淡入。
  state_->bgm.gain = 0;
  state_->bgm.fade = kOutputRate / 20;
  // 其他设备可能一直在线，不一定有 ADDED 事件。让 SDL 先更新默认路由，再尝试一次。
  if (state_->bgm.active)
    state_->retry_open = State::Clock::now() + std::chrono::milliseconds(400);
  return true;
}

bool MenuAudio::DeviceAdded() noexcept {
  if (state_->silent || state_->suspended || state_->device ||
      !state_->bgm.active)
    return false;
  state_->Open();
  return state_->device != 0;
}

// 音量改动按 20 毫秒淡变，静音时同时截短旧轨的淡出尾音。
void MenuAudio::SetVolumes(float bgm, float se, float button) noexcept {
  std::lock_guard lock(state_->mutex);
  state_->bgm_volume = Level(bgm);
  state_->se_volume = Level(se);
  state_->button_volume = Level(button);
  if (state_->bgm.target != state_->bgm_volume) {
    state_->bgm.target = state_->bgm_volume;
    state_->bgm.fade = kOutputRate / 50;
  }
  if (state_->outgoing.active && state_->bgm_volume == 0)
    state_->outgoing.fade = std::min(state_->outgoing.fade, kOutputRate / 50);
}

float MenuAudio::BgmVolume() const noexcept {
  return state_->bgm_volume;
}

float MenuAudio::SeVolume() const noexcept {
  return state_->se_volume;
}

float MenuAudio::ButtonVolume() const noexcept {
  return state_->button_volume;
}

int MenuAudio::Theme() const noexcept {
  return state_->theme;
}

bool MenuAudio::Active() const noexcept {
  std::lock_guard lock(state_->mutex);
  if (state_->suspended)
    return false;
  if (state_->bgm.active || state_->outgoing.active ||
      state_->hit_preview.active)
    return true;
  return std::any_of(state_->voices.begin(), state_->voices.end(),
                     [](const auto& v) { return v.active; });
}

bool MenuAudio::HasSignal() const noexcept {
  return state_->signal && Active();
}

std::pair<double, double> MenuAudio::LoopSeconds() const noexcept {
  std::lock_guard lock(state_->mutex);
  auto& t = state_->bgm;
  return {double(t.origin + t.loop_begin) / kOutputRate,
          double(t.origin + t.loop_end) / kOutputRate};
}

size_t MenuAudio::FramePosition() const noexcept {
  std::lock_guard lock(state_->mutex);
  return state_->bgm.origin + state_->bgm.pos;
}

bool MenuAudio::MixOffline(std::span<std::int16_t> stereo) noexcept {
  if (!state_->silent || stereo.empty() || stereo.size() % 2 ||
      stereo.size_bytes() > INT_MAX)
    return false;
  State::Callback(state_.get(), reinterpret_cast<Uint8*>(stereo.data()),
                  int(stereo.size_bytes()));
  return true;
}
}  // namespace anydiva
