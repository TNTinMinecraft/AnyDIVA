#include "media/media.h"

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>

#include <SDL3/SDL_events.h>

#include "effects/effects.h"
#include "media/audio_clock.h"
#include "media/audio_output.h"
#define STB_VORBIS_HEADER_ONLY
#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <stb_vorbis.c>

#include "resources/asset_io.h"

namespace anydiva {

namespace {
// 回调已持有流锁。主线程只在访问共享混音数据时加锁，不能持锁暂停或销毁设备。
struct StreamLock {
  SDL_AudioStream* stream;

  explicit StreamLock(SDL_AudioStream* value) : stream(value) {
    if (stream)
      SDL_LockAudioStream(stream);
  }

  ~StreamLock() {
    if (stream)
      SDL_UnlockAudioStream(stream);
  }
};

// ROM 的四声道 Vorbis 通常为前一对伴奏、后一对人声，但有的版本只含完整母带。
// 按秒比较两组声道能量，要求伴奏单独响的时段多于反向，并确实有第二组信号。
// 此判断只做保守回退，不能用声道数或曲名断言任意文件都分离了人声。
struct PairActivity {
  int frames{}, front_only{}, rear_only{}, rear_active{};
  double front{}, rear{};

  // 输入一帧四声道浮点样本。按采样率划分完整秒，末尾不满一秒不计入判据。
  void Add(const float* pair, int rate) {
    front += pair[0] * pair[0] + pair[1] * pair[1];
    rear += pair[2] * pair[2] + pair[3] * pair[3];
    if (++frames < rate)
      return;
    const double audible = 2. * rate * 3.16228e-5;  // −45 dBFS
    const double quiet = 2. * rate * 1.58489e-7;    // −68 dBFS
    front_only += front > audible && rear < quiet;
    rear_only += rear > audible && front < quiet;
    rear_active += rear > audible;
    frames = 0;
    front = rear = 0;
  }

  // 过滤片刻的静音与启动抖动。伴奏占优的片段至少应有两秒。
  bool Separate() const {
    return rear_active >= 2 && front_only >= 2 && front_only > rear_only;
  }
};

// 与 stb_vorbis 的 L+L、R+R 浮点混音相同。合并后才做一次取整和饱和，
// 避免逐声道先量化造成音量变化或额外截幅。
int16_t Pcm(float value) {
  return static_cast<int16_t>(
      std::clamp(std::nearbyint(value * 32768.f), -32768.f, 32767.f));
}

// 分段读盘并解码双声道交错 PCM。取消时直接抛出，解码器先于它借用的压缩数据释放。
std::vector<int16_t> DecodeOgg(const fs::path& path, int& rate,
                               const std::atomic_bool* cancel,
                               std::vector<int16_t>* backing) {
  auto checkpoint = [&] {
    if (cancel && cancel->load(std::memory_order_relaxed))
      throw std::runtime_error("Audio loading cancelled");
  };
  checkpoint();
  AssetInput f(path, std::ios::binary | std::ios::ate);
  auto length = f.tellg();
  if (length <= 0 || length > 256LL * 1024 * 1024)
    throw std::runtime_error("Invalid or missing OGG");
  std::vector<uint8_t> source(static_cast<size_t>(length));
  f.seekg(0);
  for (size_t offset = 0; offset < source.size();) {
    checkpoint();
    auto bytes = std::min<size_t>(1024 * 1024, source.size() - offset);
    if (!f.read(reinterpret_cast<char*>(source.data() + offset), bytes))
      throw std::runtime_error("Short OGG file");
    offset += bytes;
  }
  checkpoint();
  int error{};
  std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)> decoder(
      stb_vorbis_open_memory(source.data(), int(length), &error, nullptr),
      stb_vorbis_close);
  if (!decoder)
    throw std::runtime_error("Vorbis decode error " + std::to_string(error));
  const auto info = stb_vorbis_get_info(decoder.get());
  rate = int(info.sample_rate);
  if (rate < 8000 || rate > 192000)
    throw std::runtime_error("Invalid OGG sample rate");
  std::vector<int16_t> pcm;
  // 分轨模式限制单路额外 PCM 在 64 MiB 内，过长或无法确定长度时保留原来的播放方式。
  constexpr size_t kMaxSplitFrames = 16 * 1024 * 1024;
  const size_t total = backing && info.channels == 4
                           ? stb_vorbis_stream_length_in_samples(decoder.get())
                           : 0;
  if (total && total <= kMaxSplitFrames) {
    pcm.reserve(total * 2);
    backing->reserve(total * 2);
    PairActivity activity;
    std::array<float, 16384> samples;
    for (;;) {
      checkpoint();
      int frames = stb_vorbis_get_samples_float_interleaved(
          decoder.get(), 4, samples.data(), int(samples.size()));
      if (!frames)
        break;
      if (pcm.size() + size_t(frames) * 2 > kMaxSplitFrames * 2)
        throw std::runtime_error("Invalid split OGG length");
      for (int i = 0; i < frames; ++i) {
        const auto* frame = samples.data() + i * 4;
        activity.Add(frame, rate);
        for (int side : {0, 1}) {
          pcm.push_back(Pcm(frame[side] + frame[side + 2]));
          backing->push_back(Pcm(frame[side]));
        }
      }
    }
    if (pcm.empty())
      throw std::runtime_error("No audio in OGG");
    if (!activity.Separate())
      std::vector<int16_t>().swap(*backing);
    return pcm;
  }
  std::array<int16_t, 32768> block;
  for (;;) {
    checkpoint();
    int frames = stb_vorbis_get_samples_short_interleaved(
        decoder.get(), 2, block.data(), int(block.size()));
    if (!frames)
      break;
    if (pcm.size() > 256ull * 1024 * 1024)
      throw std::runtime_error("OGG exceeds PCM budget");
    pcm.insert(pcm.end(), block.begin(), block.begin() + frames * 2);
  }
  checkpoint();
  if (pcm.empty())
    throw std::runtime_error("No audio in OGG");
  return pcm;
}
}  // namespace

// 加载期间也可能插拔设备。事件线程只置标志，音频接口留给播放线程调用。
// 监听存续期间 device_ 固定，销毁前先注销。默认路由迁移保留逻辑 ID。
struct Audio::OutputWatch {
  static bool SDLCALL Notify(void* data, SDL_Event* event) noexcept {
    if (event->type != SDL_EVENT_AUDIO_DEVICE_REMOVED &&
        event->type != SDL_EVENT_AUDIO_DEVICE_ADDED &&
        event->type != SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED)
      return true;
    if (event->adevice.recording)
      return true;
    auto& audio = *static_cast<Audio*>(data);
    if (event->type == SDL_EVENT_AUDIO_DEVICE_REMOVED &&
        event->adevice.which == audio.device_)
      audio.disconnected_.store(true, std::memory_order_relaxed);
    // 两个物理设备的格式可以相同而缓冲长度不同，默认输出迁移时重查一次。
    audio.format_changed_.store(true, std::memory_order_relaxed);
    return true;
  }
};

// 所有可能取消的解码工作先于设备初始化，构造失败时也不会遗留下已打开的设备。
Audio::Audio(const fs::path& path, bool silent, const std::atomic_bool* cancel,
             double minimum_seconds, bool split_vocals) {
  pcm_ = DecodeOgg(path, rate_, cancel, split_vocals ? &backing_ : nullptr);
  // 末场动画可能晚于 OGG 结束。本机原始脚本最长相差 5.8 秒。超出可信范围的
  // 脚本仍以音轨为准，避免错误时间戳造成大额分配。只补完整立体声帧，不裁原样本。
  constexpr double kMaxSilentTail = 10.;
  if (minimum_seconds > Duration() &&
      minimum_seconds <= Duration() + kMaxSilentTail) {
    const auto frames = static_cast<size_t>(std::ceil(minimum_seconds * rate_));
    if (frames <= 128ull * 1024 * 1024)
      pcm_.resize(2 * frames, 0);
    if (HasBacking())
      backing_.resize(pcm_.size(), 0);
  }
  if (!silent && EnsureAudioOutput()) {
    SDL_AudioStreamCallback render = nullptr;
    if (HasBacking())
      render = FeedStereo<Audio, &Audio::RenderSong>;
    stream_ = OpenAudioOutput(rate_, render, this);
    if (stream_) {
      device_ = SDL_GetAudioStreamDevice(stream_);
      SDL_AddEventWatch(OutputWatch::Notify, this);
      OutputTiming();
    }
  }
  try {
    Seek(0);
  } catch (...) {
    CloseOutput();
    throw;
  }
}

Audio::~Audio() {
  CloseOutput();
}

bool Audio::DeviceAvailable() const noexcept {
  return device_ && !disconnected_.load(std::memory_order_relaxed) &&
         SDL_GetAudioStreamDevice(stream_) == device_;
}

AudioOutputTiming Audio::OutputTiming() const noexcept {
  if (!device_)
    return ResolveAudioTiming(rate_);
  if (format_changed_.load(std::memory_order_relaxed)) {
    format_changed_.store(false, std::memory_order_relaxed);
    SDL_AudioSpec spec{};
    int frames{};
    AudioOutputTiming measured;
    if (SDL_GetAudioDeviceFormat(device_, &spec, &frames))
      measured = {spec.freq, frames};
    output_timing_ = ResolveAudioTiming(rate_, measured);
  }
  return output_timing_;
}

void Audio::CloseOutput() noexcept {
  if (!stream_)
    return;
  SDL_RemoveEventWatch(OutputWatch::Notify, this);
  SDL_DestroyAudioStream(stream_);
  stream_ = nullptr;
  device_ = 0;
}

// 回调拥有 vocal_gain_，Seek 先暂停设备再重置。交叉淡化只作用于两份混音的差值，
// 倒计时、曲终静音和共同的舞台音效均不受判定影响。
void Audio::RenderSong(std::span<int16_t> output) noexcept {
  const bool enabled = singing_.load(std::memory_order_relaxed);
  const float step = 1.f / (.005f * rate_);
  int64_t cursor = rendered_frame_.load(std::memory_order_relaxed);
  const auto submitted = cursor + static_cast<int64_t>(output.size() / 2);
  const auto end = static_cast<int64_t>(pcm_.size() / 2);
  std::fill(output.begin(), output.end(), int16_t{0});
  for (size_t i = 0; i + 1 < output.size() && cursor < end; i += 2, ++cursor) {
    if (cursor < 0)
      continue;
    vocal_gain_ = enabled ? std::min(1.f, vocal_gain_ + step)
                          : std::max(0.f, vocal_gain_ - step);
    for (size_t side : {0u, 1u}) {
      const size_t source = size_t(cursor) * 2 + side;
      const float mixed =
          backing_[source] + (pcm_[source] - backing_[source]) * vocal_gain_;
      output[i + side] = static_cast<int16_t>(std::nearbyint(mixed * volume_));
    }
  }
  // 计入曲尾补零，DeviceCursor 再扣除整条流的待播量并截到最后一个真实样本。
  rendered_frame_.store(submitted, std::memory_order_relaxed);
}

bool Audio::DeviceRemoved(uint32_t id) noexcept {
  if (!device_ || id != device_)
    return false;
  // 关闭后 SDL 报告零字节，容易误判为曲终。先保存时刻，再交给单调时钟接续。
  origin_ = paused_time_ = Time();
  start_ = Clock::now();
  CloseOutput();
  return true;
}

int Audio::MixEffects(const Song& song, const ChartTimeline& timeline,
                      const ShowEffects& effects) {
  if (mixed_)
    return 0;

  // 普通轨道队列借用 PCM，分轨回调也读取同一缓冲区。两条路径均受流锁保护。
  int count;
  {
    StreamLock lock(stream_);
    count = effects.MixSounds(song, timeline, pcm_, rate_);
    if (count && HasBacking())
      effects.MixSounds(song, timeline, backing_, rate_);
  }
  if (count) {
    mixed_ = true;
    // 运行中预混时重置已转换的重采样边界，初始暂停时原队列直接读到新样本。
    if (playing_ && device_ && !HasBacking())
      Seek(Time());
  }
  return count;
}

// 交换缓冲区后旧数据仍由备用音轨持有。返回前刷新引用，不能让 SDL 借用已释放的内存。
bool Audio::SwitchMix(Audio& standby) noexcept {
  if (&standby == this || standby.device_ || standby.playing_ ||
      rate_ != standby.rate_ || pcm_.size() != standby.pcm_.size() ||
      backing_.size() != standby.backing_.size())
    return false;
  {
    StreamLock lock(stream_);
    pcm_.swap(standby.pcm_);
    backing_.swap(standby.backing_);
    std::swap(mixed_, standby.mixed_);
  }
  if (!HasBacking())
    RefreshQueue();
  else if (stream_ && !DeviceAvailable())
    DeviceRemoved(device_);
  return true;
}

// 以剩余字节数反推音轨进度。每个立体声帧占四字节，队列可包含曲首前的静音。
double Audio::DeviceCursor() const {
  // SDL_GetAudioStreamQueued 按转换前的输入字节计数。分轨回调可能已预填
  // 少量重采样数据，需在同一把锁下读取生成帧数和未消费字节数。
  StreamLock lock(HasBacking() ? stream_ : nullptr);
  const int queued = SDL_GetAudioStreamQueued(stream_);
  if (queued < 0)
    return last_cursor_;
  const auto end = static_cast<int64_t>(pcm_.size() / 2);
  const auto frames =
      HasBacking() ? rendered_frame_.load(std::memory_order_relaxed) : end;
  return ConsumedAudioTime(frames, queued, end, rate_);
}

double Audio::OutputPosition() const {
  if (!DeviceAvailable())
    throw std::runtime_error("Sync trace lost its audio output device");
  return DeviceCursor();
}

double Audio::Cursor() const {
  if (device_) {
    auto now = Clock::now();
    // 设备已停止但主线程尚未处理移除事件时，从最近一次有效采样点推算。
    if (!DeviceAvailable())
      return std::min(
          Duration(),
          last_cursor_ +
              std::chrono::duration<double>(now - last_tick_).count());
    const double elapsed =
        std::chrono::duration<double>(now - last_tick_).count();
    last_tick_ = now;
    // Seek() 保留精确秒数，队列却只能从整采样帧开始。第一帧尚未消耗时，不能退回前一视频帧。
    // 显式回跳会重新设置 last_cursor_，只在同一次连续播放中限制时钟单调递增。
    last_cursor_ = EstimateAudioCursor(last_cursor_, DeviceCursor(), elapsed,
                                       Duration(), rate_, OutputTiming());
    return last_cursor_;
  }
  return std::min(
      Duration(),
      origin_ + std::chrono::duration<double>(Clock::now() - start_).count());
}

double Audio::Time() const {
  return playing_ ? Cursor() : paused_time_;
}

// 输入是持续有效的整曲 PCM 或静态静音块。定位和分支切换只更换引用，免去整轨复制。
void Audio::Queue(std::span<const int16_t> samples) const {
  if (!samples.empty() &&
      !SDL_PutAudioStreamDataNoCopy(
          stream_, samples.data(), int(samples.size_bytes()), nullptr, nullptr))
    throw std::runtime_error(SDL_GetError());
}

// 先暂停并清空旧队列。按整帧取最近位置，负秒数补静音，使倒计时和歌曲共用同一时钟。
void Audio::Seek(double t) {
  if (!std::isfinite(t))
    throw std::invalid_argument("Invalid seek position");
  origin_ = paused_time_ = std::clamp(t, -30., Duration());
  last_cursor_ = origin_;
  last_tick_ = Clock::now();
  if (stream_ && (!DeviceAvailable() || !SDL_PauseAudioStreamDevice(stream_)))
    CloseOutput();
  // 清除旧的输入、重采样历史和分轨回调预填的数据。
  if (stream_ && !SDL_ClearAudioStream(stream_))
    throw std::runtime_error(SDL_GetError());
  if (HasBacking()) {
    rendered_frame_.store(std::llround(origin_ * rate_),
                          std::memory_order_relaxed);
    SetSinging(true);
    vocal_gain_ = 1.f;
  } else if (stream_) {
    if (origin_ < 0) {
      // 重试可能在倒计时中切回普通分支，用固定零块补齐静音，避免为负时间单独分配缓冲区。
      static constexpr std::array<int16_t, 16384> kSilence{};
      for (size_t left = size_t(std::round(-origin_ * rate_)) * 2; left;) {
        const size_t count = std::min(left, kSilence.size());
        Queue(std::span(kSilence).first(count));
        left -= count;
      }
    }
    size_t offset = size_t(std::round(std::max(0., origin_) * rate_)) * 2;
    Queue(std::span(pcm_).subspan(offset));
    // 固定长度的整曲只在最后一块后冲刷，保证重采样器消费到最后一个输入帧。
    if (!SDL_FlushAudioStream(stream_))
      throw std::runtime_error(SDL_GetError());
  }
  if (playing_ && stream_ && !SDL_ResumeAudioStreamDevice(stream_))
    CloseOutput();
  start_ = last_tick_ = Clock::now();
}

void Audio::SetVolume(float value) noexcept {
  if (!std::isfinite(value))
    return;
  value = std::clamp(value, 0.f, 1.f);
  if (volume_ == value)
    return;
  if (HasBacking()) {
    StreamLock lock(stream_);
    volume_ = value;
    return;
  }
  volume_ = value;
  if (stream_ &&
      (!DeviceAvailable() || !SDL_SetAudioStreamGain(stream_, value)))
    DeviceRemoved(device_);
}

// 分支替换时静音模式没有 SDL 队列，保持原单调时钟原点即可。
void Audio::RefreshQueue() noexcept {
  if (!device_)
    return;
  if (!DeviceAvailable() || !SDL_PauseAudioStreamDevice(stream_)) {
    DeviceRemoved(device_);
    return;
  }
  const auto position = Time();
  try {
    Seek(position);
  } catch (...) {
    // SDL 可能只接收了部分数据。此时用排队前的游标接续，不能从剩余字节反推曲终。
    CloseOutput();
    origin_ = paused_time_ = position;
    start_ = Clock::now();
  }
}

void Audio::Pause(bool value) {
  if (playing_ == !value)
    return;
  if (value) {
    if (device_ && (!DeviceAvailable() || !SDL_PauseAudioStreamDevice(stream_)))
      DeviceRemoved(device_);
    paused_time_ = Cursor();
  } else {
    last_cursor_ = origin_ = paused_time_;
    last_tick_ = start_ = Clock::now();
    if (device_ &&
        (!DeviceAvailable() || !SDL_ResumeAudioStreamDevice(stream_)))
      DeviceRemoved(device_);
  }
  playing_ = !value;
}

// IVF 帧长度、帧率分子分母和时间戳分量均按小端序读取。
static uint32_t Le32(const uint8_t* p) {
  return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
}

// USM 外层块头的偏移和填充长度采用大端序。
static unsigned Be16(const uint8_t* p) {
  return p[0] * 256u + p[1];
}

// IVF 内层头长和图像尺寸采用小端序。
static unsigned Le16(const uint8_t* p) {
  return p[0] + p[1] * 256u;
}

// 顺序扫描 USM，只索引 0 号视频数据包。IVF 比值是每秒计时刻度数，
// 只有连续帧号才等同于帧率。首个时间戳归零，DSC 控制相对于视频开头的时间。
Movie::Movie(const fs::path& path, bool i420)
    : source_(
          std::make_unique<AssetInput>(path, std::ios::binary | std::ios::ate)),
      planar_(i420) {
  std::array<uint8_t, 32> ivf;
  double ticks_per_second = 0.;
  uint64_t origin = 0, previous = 0, last_step = 0;
  auto& f = *source_;
  if (!f)
    throw std::runtime_error("Cannot open USM");
  uint64_t size = f.tellg();
  auto read = [&](auto& block, uint64_t pos) {
    if (!f.seekg(pos).read(reinterpret_cast<char*>(block.data()), block.size()))
      throw std::runtime_error("Truncated USM");
  };
  for (uint64_t pos = 0; pos + 32 <= size;) {
    std::array<uint8_t, 32> h;
    read(h, pos);
    uint64_t end = pos + 8 + Be16(&h[4]) * 65536ull + Be16(&h[6]);
    if (end < pos + 32 || end > size)
      throw std::runtime_error("Invalid USM chunk");
    if (!std::memcmp(h.data(), "@SFV", 4) && !h[15] && !h[12]) {
      uint64_t start = pos + 8 + Be16(&h[8]), limit = end - Be16(&h[10]);
      if (start < pos + 32 || limit > end || start + 16 > limit ||
          limit - start > 32ull * 1024 * 1024)
        throw std::runtime_error("Invalid video packet");
      if (packets_.empty()) {
        read(ivf, start);
        start += 32;
        width = Le16(&ivf[12]);
        height = Le16(&ivf[14]);
        const uint32_t numerator = Le32(&ivf[16]), denominator = Le32(&ivf[20]);
        if (std::memcmp(ivf.data(), "DKIF", 4) ||
            std::memcmp(&ivf[8], "VP90", 4) || Le16(&ivf[6]) != 32 ||
            width < 4 || height < 4 || width > 4096 || height > 2160 ||
            !numerator || !denominator || start + 16 > limit)
          throw std::runtime_error("Invalid VP9 IVF");
        ticks_per_second = numerator / double(denominator);
      }
      std::array<uint8_t, 16> b;
      read(b, start);
      const uint64_t timestamp = Le32(&b[4]) | (uint64_t(Le32(&b[8])) << 32);
      if (Le32(b.data()) + 12ull != limit - start ||
          (!packets_.empty() && timestamp <= previous) ||
          packets_.size() >= 250000)
        throw std::runtime_error("Invalid IVF frame");
      if (packets_.empty())
        origin = timestamp;
      last_step = timestamp - previous;
      previous = timestamp;
      const uint64_t elapsed = timestamp - origin;
      indexed_clock_ &= elapsed == packets_.size();
      // 略过 IVF 的十二字节帧头，工作线程只向解码器提交压缩图像。
      packets_.push_back(
          {start + 12, uint32_t(limit - start - 12),
           !(b[12] & 12) && b[13] == 0x49 && b[14] == 0x83 && b[15] == 0x42,
           elapsed / ticks_per_second});
    }
    pos = end;
  }
  if (packets_.empty() || !packets_.front().key)
    throw std::runtime_error("No video keyframe");
  fps_ = ticks_per_second;
  if (!indexed_clock_) {
    // 有些封装器把 IVF 长度写成帧数，有些写成时间基中的展示时长。
    // 只有能覆盖末帧且尾长合理时才采信，缺失或异常时沿用最后一帧的间隔。
    const uint64_t length = Le32(&ivf[24]);
    const uint64_t last = previous - origin;
    const double end_ticks = length > last && length - last <= 2. * last_step
                                 ? double(length)
                                 : double(last) + last_step;
    fps_ = packets_.size() * ticks_per_second / end_ticks;
  }
  if (!(fps_ >= 1 && fps_ <= 240))
    throw std::runtime_error("Invalid IVF frame rate");
}

namespace {
// 每个解码线程独占一个 VP9 上下文。跳转时从前一个关键帧重新构建参考图像。
class Vp9Decoder {
  vpx_codec_ctx_t ctx_{};

 public:
  // 线程数限制在 1 到 6 之间，libvpx 初始化失败由工作线程转交采样方。
  Vp9Decoder(int width, int height) {
    vpx_codec_dec_cfg_t cfg{};
    cfg.threads = std::clamp(std::thread::hardware_concurrency(), 1u, 6u);
    cfg.w = unsigned(width);
    cfg.h = unsigned(height);
    if (vpx_codec_dec_init(&ctx_, vpx_codec_vp9_dx(), &cfg, 0) != VPX_CODEC_OK)
      throw std::runtime_error("Cannot initialize VP9 decoder");
#ifdef VPX_CTRL_VP9_DECODE_SET_ROW_MT
    vpx_codec_control(&ctx_, VP9D_SET_ROW_MT, 1);
#endif
  }

  // 释放上下文及其最后一帧的内部缓冲。
  ~Vp9Decoder() { vpx_codec_destroy(&ctx_); }

  Vp9Decoder(const Vp9Decoder&) = delete;
  Vp9Decoder& operator=(const Vp9Decoder&) = delete;

  // ROM 每个时间戳应恰有一张展示帧。返回的图像属于解码器，下一次解码前必须用完。
  const vpx_image_t& Decode(const std::vector<uint8_t>& packet) {
    if (vpx_codec_decode(&ctx_, packet.data(), unsigned(packet.size()), nullptr,
                         0) != VPX_CODEC_OK) {
      auto detail = vpx_codec_error_detail(&ctx_);
      throw std::runtime_error(std::string("Cannot decode VP9 frame: ") +
                               (detail ? detail : vpx_codec_error(&ctx_)));
    }
    vpx_codec_iter_t it = nullptr;
    auto* image = vpx_codec_get_frame(&ctx_, &it);
    if (!image || vpx_codec_get_frame(&ctx_, &it))
      throw std::runtime_error(
          "Expected one displayed VP9 frame per IVF timestamp");
    return *image;
  }
};

// 8 位 4:2:0 转换使用 14 位定点小数。有限范围内 Y 为 16..235、Cb/Cr 为 16..240。
struct ColorMatrix {
  static constexpr int kPrecision = 14;
  static constexpr int kOne = 1 << kPrecision;
  int y_offset, y_scale, r_v, g_u, g_v, b_u;

  // 按码流的色彩空间与量化范围建立定点系数，供 CPU 转换和 GPU 采样共用。
  explicit ColorMatrix(const vpx_image_t& image) {
    double kr = .299, kb = .114;  // 默认按 BT.601 或 SMPTE 170M 处理。
    if (image.cs == VPX_CS_BT_709) {
      kr = .2126;
      kb = .0722;
    } else if (image.cs == VPX_CS_BT_2020) {
      kr = .2627;
      kb = .0593;
    } else if (image.cs == VPX_CS_SMPTE_240) {
      kr = .212;
      kb = .087;
    }
    bool full = image.range == VPX_CR_FULL_RANGE;
    y_offset = full ? 0 : 16;
    y_scale = full ? kOne : int(std::round(kOne * 255. / 219));
    double c = full ? kOne : kOne * 255. / 224;
    r_v = int(std::round(c * 2 * (1 - kr)));
    g_u = int(std::round(c * 2 * kb * (1 - kb) / (1 - kr - kb)));
    g_v = int(std::round(c * 2 * kr * (1 - kr) / (1 - kr - kb)));
    b_u = int(std::round(c * 2 * (1 - kb)));
  }

  // 去掉小数位后钳制至 8 位，防止负值或高亮溢出回绕。
  static uint8_t Clip(int n) {
    return uint8_t(std::clamp(n >> kPrecision, 0, 255));
  }

  // 色度项已由同组像素共享，亮度加半个定点单位以四舍五入。
  void Pixel(uint8_t* dst, int y, int r, int g, int b) const {
    int luma = (y - y_offset) * y_scale + kOne / 2;
    dst[0] = Clip(luma + r);
    dst[1] = Clip(luma + g);
    dst[2] = Clip(luma + b);
    dst[3] = 255;
  }
};

// 每组 2×2 像素共享一个色度样本。奇数宽高时单独处理末列和末行。
void Convert(const vpx_image_t& image, int width, int height,
             const ColorMatrix& color, std::vector<uint8_t>& rgba) {
  rgba.resize(size_t(width) * height * 4);
  for (int y = 0; y < height; y += 2) {
    auto* first = image.planes[VPX_PLANE_Y] + y * image.stride[VPX_PLANE_Y];
    auto* second = y + 1 < height ? first + image.stride[VPX_PLANE_Y] : nullptr;
    auto* u = image.planes[VPX_PLANE_U] + (y / 2) * image.stride[VPX_PLANE_U];
    auto* v = image.planes[VPX_PLANE_V] + (y / 2) * image.stride[VPX_PLANE_V];
    auto* out = rgba.data() + size_t(y) * width * 4;
    for (int x = 0; x < width; x += 2) {
      int cb = u[x / 2] - 128, cr = v[x / 2] - 128;
      int r = color.r_v * cr, g = -color.g_u * cb - color.g_v * cr,
          b = color.b_u * cb;
      color.Pixel(out + 4 * x, first[x], r, g, b);
      if (x + 1 < width)
        color.Pixel(out + 4 * x + 4, first[x + 1], r, g, b);
      if (second) {
        color.Pixel(out + 4 * (width + x), second[x], r, g, b);
        if (x + 1 < width)
          color.Pixel(out + 4 * (width + x) + 4, second[x + 1], r, g, b);
      }
    }
  }
}

// libvpx 仅保证缓冲区在下一次解码前有效。逐行跳过填充，复制可见平面供 GPU 上传。
void PackI420(const vpx_image_t& image, int width, int height,
              std::vector<uint8_t>& pixels) {
  int cw = (width + 1) / 2, ch = (height + 1) / 2;
  pixels.resize(size_t(width) * height + 2 * size_t(cw) * ch);
  auto* dst = pixels.data();
  auto plane = [&](int index, int w, int h) {
    auto* src = image.planes[index];
    for (int y = 0; y < h; ++y) {
      std::memcpy(dst, src + y * image.stride[index], w);
      dst += w;
    }
  };
  plane(VPX_PLANE_Y, width, height);
  plane(VPX_PLANE_U, cw, ch);
  plane(VPX_PLANE_V, cw, ch);
}

// I420 的首个平面是 8 位亮度。仅在临近切镜时用相同位置的 64×36 个样点区分
// 硬切与快速平移。逐点变化很大、但整体亮度分布相近的连续运动应按原时钟播放。
bool HardMovieCut(const Movie& movie, const std::vector<uint8_t>& next) {
  constexpr int columns = 64, rows = 36, count = columns * rows;
  std::array<int, 256> histogram{};
  int difference = 0;
  for (int row = 0; row < rows; ++row) {
    const int y = (2 * row + 1) * movie.height / (2 * rows);
    for (int col = 0; col < columns; ++col) {
      const int x = (2 * col + 1) * movie.width / (2 * columns);
      const int pos = y * movie.width + x;
      const int a = movie.pixels[pos], b = next[pos];
      difference += std::abs(a - b);
      ++histogram[a];
      --histogram[b];
    }
  }
  // 累积分布之差的面积是亮度一维搬运距离。两项阈值均以每样点的亮度级计。
  int cumulative = 0, distance = 0;
  for (int delta : histogram) {
    cumulative += delta;
    distance += std::abs(cumulative);
  }
  return difference >= 20 * count && distance >= 8 * count;
}
}  // namespace

// 单生产者、单消费者。线程间只移交独占帧缓冲，读盘、解码和色彩转换均在锁外执行。
struct Movie::Stream {
  struct Frame {
    std::vector<uint8_t> pixels;
    std::array<float, 4> chroma{};
    bool full_range{};

    // 先核对真实图像格式与 IVF 声明，再将像素和同一帧的色彩参数一并移交。
    void Copy(const Movie& movie, const vpx_image_t& image) {
      if (image.d_w != unsigned(movie.width) ||
          image.d_h != unsigned(movie.height) ||
          image.fmt != VPX_IMG_FMT_I420 || image.bit_depth != 8 ||
          image.x_chroma_shift != 1 || image.y_chroma_shift != 1)
        throw std::runtime_error(
            "Expected an 8-bit VP9 I420 image matching the IVF dimensions");
      const ColorMatrix color(image);
      if (movie.planar_)
        PackI420(image, movie.width, movie.height, pixels);
      else
        Convert(image, movie.width, movie.height, color, pixels);
      constexpr float scale = 1.f / ColorMatrix::kOne;
      chroma = {color.r_v * scale, -color.g_u * scale, -color.g_v * scale,
                color.b_u * scale};
      full_range = image.range == VPX_CR_FULL_RANGE;
    }
  };

  static constexpr size_t kCapacity = 3;
  std::mutex mutex;
  std::condition_variable cv;
  std::deque<Frame> ready;
  std::vector<std::vector<uint8_t>> recycled;
  bool stop{}, done{};
  // 以下两项由消费线程独占。重复取样时，已确认的连续帧无需倒带，硬切帧仍留在队首。
  int accepted_ahead = -1;
  bool held = false;
  std::exception_ptr error;
  std::thread worker;

  // 仅借用 Movie 的文件路径、包索引、格式和尺寸。先向前定位关键帧，再启动单个解码线程。
  Stream(const Movie& movie, int target) {
    int key = target;
    while (key > 0 && !movie.packets_[key].key)
      --key;
    worker =
        std::thread([this, &movie, key, target] { Run(movie, key, target); });
  }

  // 生产者可能正等空位，先唤醒再释放锁并等待线程退出。
  ~Stream() {
    {
      std::lock_guard lock(mutex);
      stop = true;
      cv.notify_all();
    }
    worker.join();
  }

  // 只能由工作线程调用。终止和错误都唤醒消费者，异常由 next() 在消费完已有帧后抛出。
  void Run(const Movie& movie, size_t key, size_t target) {
    try {
      // Sample 先销毁并 join 旧线程。新线程独占已建索引的同一流，避免跳转重读整部 CPK 视频。
      auto& f = *movie.source_;
      f.clear();
      Vp9Decoder decoder(movie.width, movie.height);
      std::vector<uint8_t> packet;
      for (size_t i = key; i < movie.packets_.size(); ++i) {
        Frame frame;
        {
          std::unique_lock lock(mutex);
          cv.wait(lock, [this] { return stop || ready.size() < kCapacity; });
          if (stop)
            break;
          if (i >= target && !recycled.empty()) {
            frame.pixels = std::move(recycled.back());
            recycled.pop_back();
          }
        }
        const auto& p = movie.packets_[i];
        packet.resize(p.size);
        if (!f.seekg(p.offset).read(reinterpret_cast<char*>(packet.data()),
                                    p.size))
          throw std::runtime_error("Short VP9 packet");
        const auto& image = decoder.Decode(packet);
        // 目标前的帧只用于重建参考图像，无需拷贝或转换像素。
        if (i < target)
          continue;
        frame.Copy(movie, image);
        std::lock_guard lock(mutex);
        if (stop)
          break;
        ready.push_back(std::move(frame));
        cv.notify_one();
      }
    } catch (...) {
      std::lock_guard lock(mutex);
      error = std::current_exception();
    }
    std::lock_guard lock(mutex);
    done = true;
    cv.notify_all();
  }

  // 主线程按顺序取帧并归还旧缓冲。非阻塞轮询在队列为空时保留现有画面。
  bool Next(Movie& movie, bool wait, bool before_cut) {
    std::unique_lock lock(mutex);
    if (wait && !cv.wait_for(lock, std::chrono::seconds(10),
                             [this] { return done || !ready.empty(); }))
      throw std::runtime_error("VP9 decode timed out");
    if (ready.empty()) {
      if (error)
        std::rethrow_exception(error);
      if (done)
        throw std::runtime_error("VP9 stream ended early");
      return false;
    }
    auto& frame = ready.front();
    if (before_cut) {
      if (!held)
        held = HardMovieCut(movie, frame.pixels);
      if (held)
        return false;
      accepted_ahead = movie.frame + 1;
    }
    held = false;
    if (!movie.pixels.empty())
      recycled.push_back(std::move(movie.pixels));
    movie.pixels = std::move(frame.pixels);
    movie.chroma = frame.chroma;
    movie.full_range = frame.full_range;
    ready.pop_front();
    cv.notify_one();
    return true;
  }
};

// 工作线程借用了 Movie 的成员，必须先停止它，再由编译器依次析构这些字段。
Movie::~Movie() {
  stream_.reset();
}

// 秒数相对视频开头。边界补偿量以帧计，避免有理帧率换算中的浮点误差选到前一帧。
bool Movie::Sample(double seconds, bool wait, double cut_delay) {
  if (!(seconds >= 0 && seconds < Duration()))
    return false;
  const auto frame_at = [this](double t) {
    if (indexed_clock_)
      return int(t * fps_ + .0001);
    // 毫秒时间基常有 33/34 或 41/42 的交替间隔。只按真实展示时刻跳转，
    // 不把平均帧率用于寻帧，否则长镜头和切镜临界点会提前或落后一帧。
    const auto next = std::upper_bound(
        packets_.begin(), packets_.end(), t + .0001 / fps_,
        [](double at, const Packet& packet) { return at < packet.seconds; });
    return int(next - packets_.begin()) - 1;
  };
  const int target = std::min(frame_at(seconds), int(packets_.size()) - 1);
  // 仅检查比切镜抢先出现、且在上一拍还没有出现的视频帧。DSC 时间戳精度为 10 微秒。
  // 不将视频量化到 60 Hz，切点本身和其后的每一帧仍按 IVF 的有理帧率取样。
  const double cut = seconds + cut_delay + .00001;
  const bool guard = planar_ && target > 0 && cut_delay > 0 &&
                     cut_delay < 1. / 60. && cut < Duration() &&
                     frame_at(cut) == target &&
                     frame_at(cut - 1. / 60.) < target;
  // 直接跳入临界区时也需要前一帧作比较。顺播复用当前帧，不额外寻址或复制画面。
  const bool known =
      stream_ && frame == target && stream_->accepted_ahead == target;
  const int first = guard && !known ? target - 1 : target;
  if (!stream_ || first < frame || (first == frame && pixels.empty()) ||
      first > frame + 64) {
    stream_.reset();
    pixels.clear();
    stream_ = std::make_unique<Stream>(*this, first);
    frame = first - 1;
  }
  while (frame < target &&
         stream_->Next(*this, wait, guard && frame + 1 == target))
    ++frame;
  return !pixels.empty();
}
}  // namespace anydiva
