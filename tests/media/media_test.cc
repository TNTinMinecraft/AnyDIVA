#include "media/media.h"

#include "dummy_audio.h"
#include "effects/effects.h"
#include "media/hitsound.h"
#include "resources/dsc.h"
#include "resources/rom.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace anydiva {
// 仅供离线测试校验缓冲区身份。切换前后比较原指针，可发现整轨复制或在主线程重做混音。
struct AudioMixProbe {
  static std::span<const std::int16_t> Samples(const Audio& audio) {
    return audio.pcm_;
  }

  // 仅在无设备实例中直接推进回调，避免和音频线程同时使用同一组样本。
  static void RenderSong(Audio& audio, std::span<std::int16_t> output) {
    if (audio.Audible() || !audio.HasBacking())
      throw std::runtime_error("voice probe requires a silent split source");
    audio.RenderSong(output);
  }

  static std::span<const std::int16_t> Backing(const Audio& audio) {
    return audio.backing_;
  }

  static bool Mixed(const Audio& audio) { return audio.mixed_; }

  static float Gain(const Audio& audio) { return audio.volume_; }

  static Clock::time_point Anchor(const Audio& audio) { return audio.start_; }

  // SDL3 的 queued 以源采样格式的字节数计，available 会受设备重采样影响。
  static int QueuedBytes(const Audio& audio) {
    return SDL_GetAudioStreamQueued(audio.stream_);
  }

  // 人工模拟一次重采样预取。保持设备暂停，避免真实回调与检查竞争。
  static void PrefillSplit(Audio& audio, int frames) {
    if (!audio.Paused() || !audio.DeviceAvailable() || !audio.HasBacking() ||
        !SDL_LockAudioStream(audio.stream_))
      throw std::runtime_error("split prefill requires a paused output");
    FeedStereo<Audio, &Audio::RenderSong>(&audio, audio.stream_, 4 * frames,
                                          4 * frames);
    SDL_UnlockAudioStream(audio.stream_);
  }

  // 保持同样的样本数，只让采样率不同，独立验证两项前置条件。测试后立即恢复原值。
  static bool RejectDifferentRate(Audio& live, Audio& standby) {
    const int original = standby.rate_;
    standby.rate_ = original + 1;
    const bool accepted = live.SwitchMix(standby);
    standby.rate_ = original;
    return !accepted;
  }
};
}  // namespace anydiva

namespace {
using namespace anydiva;
using namespace std::chrono_literals;

void Check(bool ok, std::string_view message) {
  if (!ok)
    throw std::runtime_error(std::string(message));
}

void AdvanceTo(const Audio& audio, double target) {
  const auto start = SDL_GetTicksNS();
  double previous = audio.Time();
  while (previous < target) {
    Check(SDL_GetTicksNS() - start < SDL_SECONDS_TO_NS(4),
          "Playback clock stalled");
    SDL_Delay(4);
    const double current = audio.Time();
    Check(current >= previous && current <= audio.Duration(),
          "Playback clock went out of range");
    previous = current;
  }
}

void ExpectFrozen(const Audio& audio) {
  const double value = audio.Time();
  const double output = audio.Audible() ? audio.OutputPosition() : 0.;
  SDL_Delay(45);
  Check(audio.Paused() && audio.Time() == value, "Paused audio clock advanced");
  if (audio.Audible())
    Check(SDL_AudioDevicePaused(audio.DeviceId()) &&
              audio.OutputPosition() == output,
          "Paused SDL stream continued consuming samples");
}

// dummy 也走 SDL 的流回调。只在逻辑设备混音后统计有声块与连续静音块，
// 确认实际打击音能出声、停止后仍在正常供数，不保存样本。
void HitOutputTest(const fs::path& root) {
  struct Meter {
    std::atomic_uint signal{}, quiet{};

    static void SDLCALL Observe(void* data, const SDL_AudioSpec*, float* pcm,
                                int bytes) {
      auto& meter = *static_cast<Meter*>(data);
      for (int i = 0; i < bytes / int(sizeof(float)); ++i) {
        if (std::abs(pcm[i]) > 8.f / 32768) {
          meter.quiet = 0;
          ++meter.signal;
          return;
        }
      }
      ++meter.quiet;
    }
  } meter;  // 晚于 HitSound 析构，异常退出也不会让音频线程读失效的计数器。

  HitSound sound(root);
  const auto id = sound.DeviceId();
  Check(id && SDL_SetAudioPostmixCallback(id, Meter::Observe, &meter),
        "Missing SDL hit output");
  const auto wait = [](const std::atomic_uint& blocks, unsigned target) {
    const auto start = SDL_GetTicksNS();
    while (blocks < target && SDL_GetTicksNS() - start < SDL_SECONDS_TO_NS(2))
      SDL_Delay(4);
    return blocks >= target;
  };
  sound.Tap();
  Check(wait(meter.signal, 1), "No hit reached SDL postmix");
  sound.Stop();
  meter.quiet = 0;
  Check(wait(meter.quiet, 3), "Hit stream did not return to silence");
  Check(!sound.DeviceRemoved(id + 1) && sound.DeviceId() == id &&
            sound.DeviceRemoved(id) && !sound.DeviceId() &&
            !sound.DeviceRemoved(id),
        "Hit device removal did not release exactly one stream");
  std::cout << "SDL hit stream, postmix signal, stop and removal passed\n";
}

// 用静音设备之外的单调时钟校验 MV 尾段。补齐不能改变原始采样，也不能截短音源。
void MovieTailTest(const fs::path& ogg) {
  const Audio source(ogg, true);
  const auto pcm = AudioMixProbe::Samples(source);
  const double end = source.Duration() + 1.125;
  {
    Audio padded(ogg, true, nullptr, end);
    const auto samples = AudioMixProbe::Samples(padded);
    Check(padded.Duration() >= end && padded.Duration() < end + 1. / 8000 &&
              samples.size() > pcm.size() &&
              std::equal(pcm.begin(), pcm.end(), samples.begin()) &&
              std::all_of(samples.begin() + pcm.size(), samples.end(),
                          [](auto x) { return x == 0; }),
          "Movie tail changed decoded audio or missed zero padding");
    padded.Seek(end);
    Check(padded.Time() == end && padded.Paused(),
          "Cannot seek to a silent tail while paused");
  }
  for (double target : {source.Duration() - 1., end + 60.}) {
    const Audio unchanged(ogg, true, nullptr, target);
    Check(unchanged.Duration() == source.Duration(),
          "Untrusted duration modified source samples");
  }
}

double AudioTest(const fs::path& ogg, bool silent, bool split = false) {
  Audio audio(ogg, silent, nullptr, 0., split);
  Check(audio.HasBacking() == split, "unexpected PV203 voice layout");
  const double duration = audio.Duration();
  Check(audio.Audible() == !silent, "Wrong audio clock selected");
  Check(std::isfinite(duration) && duration > 30, "Invalid PV203 OGG duration");
  Check(audio.Paused() && audio.Time() == 0,
        "Incorrect initial playback state");
  if (audio.Audible()) {
    SDL_AudioSpec output{};
    int frames{};
    const auto timing = audio.OutputTiming();
    Check(SDL_GetAudioDeviceFormat(audio.DeviceId(), &output, &frames) &&
              output.freq == timing.rate && frames == timing.frames,
          "Clock differs from SDL device buffer period");
    if (audio.HasBacking()) {
      const auto before = duration - 400. / audio.SampleRate();
      audio.Seek(before);
      AudioMixProbe::PrefillSplit(audio, 480);
      Check(AudioMixProbe::QueuedBytes(audio) == 480 * 4 &&
                std::abs(audio.OutputPosition() - before) < 1.e-10,
            "Queued split tail jumped to EOF before consumption");
    }
  }

  // 第 10 帧的边界落在两个音频采样帧之间。设备刚恢复时，取整后的起点不能把画面拉回第 9 帧。
  const double boundary = 10 * 1001. / 60000.;
  audio.Seek(boundary);
  audio.Pause(false);
  audio.Pause(true);
  Check(audio.Time() >= boundary,
        "Unpausing crossed a fractional video frame boundary backwards");

  audio.Seek(-31.);
  Check(audio.Time() == -30., "Lead-in lower bound");
  audio.Seek(-.120);
  Check(audio.Time() == -.120, "Negative lead-in lost");
  ExpectFrozen(audio);
  audio.Pause(false);
  Check(!audio.Paused() && audio.Time() >= -.1201 && audio.Time() < 0,
        "Lead-in did not play");
  AdvanceTo(audio, .025);
  audio.Pause(true);
  audio.Pause(true);
  ExpectFrozen(audio);

  audio.Seek(12.25);
  Check(audio.Time() == 12.25, "Paused seek did not reposition");
  if (!silent)
    Check(std::abs(audio.OutputPosition() - 12.25) < 1. / audio.SampleRate(),
          "Paused stream retained samples from the previous position");
  audio.Pause(false);
  audio.Pause(false);
  AdvanceTo(audio, 12.29);
  audio.Seek(1.5);
  Check(!audio.Paused() && audio.Time() >= 1.4999 && audio.Time() < 2.5,
        "Running backward seek");
  AdvanceTo(audio, 1.55);
  audio.Pause(true);
  ExpectFrozen(audio);
  const double frozen = audio.Time();
  audio.Pause(false);
  AdvanceTo(audio, frozen + .04);

  audio.Seek(duration - .08);
  AdvanceTo(audio, duration);
  SDL_Delay(35);
  Check(audio.Time() == duration, "Clock advanced past EOF");
  audio.Pause(true);
  audio.Seek(duration + 10);
  Check(audio.Time() == duration, "Seek beyond EOF did not clamp");
  audio.Seek(0);
  audio.Pause(false);
  AdvanceTo(audio, .03);
  audio.Pause(true);
  Check(audio.Time() < 1., "Replay retained EOF");
  if (!silent) {
    auto id = audio.DeviceId();
    Check(id && !audio.DeviceRemoved(id + 1) && audio.Audible(),
          "Unrelated device removal");
    audio.Seek(-.2);
    audio.SetVolume(.35f);
    Check(audio.Time() == -.2 && audio.Paused(), "Gain changed lead-in");
    audio.Pause(false);
    AdvanceTo(audio, -.15);
    audio.SetVolume(0.f);
    AdvanceTo(audio, .05);
    const double before = audio.Time();
    // 设备可能在加载线程交接期间消失。主循环处理移除前，事件监听应已标记
    // 本逻辑输出，同号录音设备或其它播放设备都不能触发静音接管。
    const auto removed = [](SDL_AudioDeviceID which, bool recording) {
      SDL_Event event{};
      event.type = SDL_EVENT_AUDIO_DEVICE_REMOVED;
      event.adevice.which = which;
      event.adevice.recording = recording;
      Check(SDL_PushEvent(&event), "Cannot inject audio removal");
    };
    removed(id, true);
    removed(id + 1, false);
    Check(audio.DeviceAvailable(), "Unrelated SDL event retired playback");
    removed(id, false);
    Check(!audio.DeviceAvailable() && audio.DeviceId() == id,
          "Lost logical device remained available during handoff");
    SDL_FlushEvent(SDL_EVENT_AUDIO_DEVICE_REMOVED);
    Check(audio.DeviceRemoved(id) && !audio.Audible() && !audio.Paused(),
          "Lost device not released");
    Check(audio.Time() >= before && audio.Time() < before + 1,
          "Hot unplug changed playhead");
    Check(!audio.DeviceRemoved(id), "Duplicate unplug");
    AdvanceTo(audio, before + .08);
    audio.Pause(true);
    ExpectFrozen(audio);
    audio.Seek(3);
    audio.Pause(false);
    AdvanceTo(audio, 3.05);
  }
  return duration;
}

// PV203 supplies 12492 VP9 packets at 60000/1001 fps. Use frame midpoints
// to avoid ambiguous rounding on fractional frame boundaries.
constexpr int kFrameCount = 12492;
constexpr double kFrameDuration = 1001. / 60000.;

constexpr double At(int frame) {
  return (frame + .5) * kFrameDuration;
}

void ExpectFrame(Movie& movie, int frame) {
  Check(movie.Sample(At(frame), true), "Blocking sample returned no image");
  Check(movie.frame == frame, "Unexpected frame number");
  Check(movie.pixels.size() == std::size_t(movie.width) * movie.height * 4,
        "Invalid RGBA dimensions");
  for (std::size_t i = 3; i < movie.pixels.size(); i += 4)
    if (movie.pixels[i] != 255)
      throw std::runtime_error("Nonopaque VP9 pixel");
}

void ExpectRgb(const Movie& movie, int x, int y, int r, int g, int b) {
  auto pixel = movie.pixels.data() + (std::size_t(y) * movie.width + x) * 4;
  Check(std::abs(pixel[0] - r) <= 1 && std::abs(pixel[1] - g) <= 1 &&
            std::abs(pixel[2] - b) <= 1,
        "VP9 studio-range YUV to RGB conversion failed");
}

void CompareI420(Movie& raw, const Movie& rgba) {
  Check(raw.Sample(At(rgba.frame), true) && raw.frame == rgba.frame,
        "I420 frame mismatch");
  const int w = raw.width, h = raw.height, cw = (w + 1) / 2, ch = (h + 1) / 2;
  Check(w == rgba.width && h == rgba.height &&
            raw.pixels.size() == size_t(w) * h + 2 * size_t(cw) * ch,
        "Invalid packed I420 dimensions");
  Check(!raw.full_range, "PV203 should use limited range");
  auto* y_plane = raw.pixels.data();
  auto* u_plane = y_plane + w * h;
  auto* v_plane = u_plane + cw * ch;
  auto [rv, gu, gv, bu] = raw.chroma;
  Check(rv > 0 && gu < 0 && gv < 0 && bu > 0,
        "Incorrect chroma coefficient signs");
  // Exercise odd and even rows/columns, including the visible bottom-right edge.
  for (int y = h - 1; y >= 0; y -= 11)
    for (int x = w - 1; x >= 0; x -= 13) {
      int i = y * w + x, j = (y / 2) * cw + x / 2;
      float luma = (y_plane[i] - 16) * (255.f / 219.f);
      float u = u_plane[j] - 128, v = v_plane[j] - 128;
      auto rgb = rgba.pixels.data() + i * 4;
      auto same = [](int a, float b) {
        return std::abs(a - std::clamp(int(std::lround(b)), 0, 255)) <= 1;
      };
      Check(same(rgb[0], luma + rv * v) &&
                same(rgb[1], luma + gu * u + gv * v) &&
                same(rgb[2], luma + bu * u),
            "I420 reconstruction differs from RGBA");
    }
}

void MovieTest(const fs::path& usm) {
  Movie movie(usm);
  Movie raw(usm, true);
  Check(movie.width == 1920 && movie.height == 1080,
        "Unexpected PV203 frame size");
  Check(std::abs(movie.Duration() - kFrameCount * kFrameDuration) < 1e-7,
        "USM frame rate or packet count");
  Check(!movie.Sample(-.01, true) && !movie.Sample(movie.Duration(), true),
        "USM outside range");
  Check(movie.frame == -1 && movie.pixels.empty(),
        "Out-of-range request advanced decoder");
  ExpectFrame(movie, 0);
  constexpr int anchor = 741;
  ExpectFrame(movie, anchor);
  // SMPTE 170M limited range. The original I420 samples here are
  // (16,128,128) and (234,127,127), respectively.
  ExpectRgb(movie, 320, 0, 0, 0, 0);
  ExpectRgb(movie, 0, 540, 252, 255, 252);
  CompareI420(raw, movie);
  const auto original = movie.pixels;
  Check(movie.Sample(At(anchor), false) && movie.frame == anchor &&
            movie.pixels == original,
        "Cached nonblocking sample changed");
  ExpectFrame(movie, anchor + 1);
  CompareI420(raw, movie);
  const auto adjacent = movie.pixels;
  ExpectFrame(movie, 2046);
  ExpectRgb(movie, 0, 0, 84, 197, 225);  // I420 (159,157,76)
  CompareI420(raw, movie);
  const size_t plane = size_t(raw.width) * raw.height;
  Check(raw.pixels[0] == 159 && raw.pixels[plane] == 157 &&
            raw.pixels[plane + plane / 4] == 76,
        "Unexpected I420 plane order or values");
  Check(movie.pixels != original, "Distant frames are identical");
  ExpectFrame(movie, anchor);
  CompareI420(raw, movie);
  Check(movie.pixels == original, "Backward seek changed pixel data");
  ExpectFrame(movie, anchor + 1);
  Check(movie.pixels == adjacent, "Sequential frame changed after rewind");
  ExpectFrame(movie, kFrameCount - 1);
  Check(movie.Sample(std::nextafter(movie.Duration(), 0.), true) &&
            movie.frame == kFrameCount - 1,
        "Last fractional frame missing");
  Check(!movie.Sample(movie.Duration(), false), "EOF returned a video frame");

  // While a nonblocking seek is still warming up, frame can be a synthetic
  // predecessor. A rewind by one must return real pixels for that predecessor.
  movie.Sample(At(anchor + 1), false);
  ExpectFrame(movie, anchor);
  Check(movie.pixels == original,
        "Rewind during decoder startup changed pixels");
  ExpectFrame(movie, 0);
  const auto deadline = Clock::now() + 12s;
  while (!movie.Sample(At(anchor), false)) {
    Check(Clock::now() < deadline, "Nonblocking USM sample timed out");
    SDL_Delay(5);
  }
  Check(movie.frame == anchor && movie.pixels == original,
        "Asynchronous decode differs from blocking decode");
}

// 可选的真实毫秒时间基样本。下表直接读取独立扫描所得的 IVF 长度与相对 PTS，
// 不用均分总时长反推时间。pv_1366 首帧的绝对时间戳是 14，局部零点仍应有画面。
void TimestampMovie(const fs::path& path) {
  struct Reference {
    std::string_view file;
    int frames, duration_ms, second_ms, third_ms, middle_ms, last_ms;
  };

  constexpr Reference samples[] = {
      {"pv_1199.usm", 5352, 223222, 42, 83, 111612, 223181},
      {"pv_1311.usm", 7920, 264263, 33, 67, 132132, 264230},
      {"pv_1313.usm", 8780, 292667, 33, 67, 146333, 292634},
      {"pv_1366.usm", 6895, 230063, 33, 67, 115015, 230030},
      {"pv_1508.usm", 5000, 208333, 42, 83, 104167, 208292},
      {"pvstg_800.usm", 11520, 384384, 33, 67, 192192, 384351},
      {"pvstg_802.usm", 11700, 390390, 33, 67, 195195, 390357},
      {"pvstg_820.usm", 11520, 384384, 33, 67, 192192, 384351},
  };
  const auto name = path.filename().string();
  const auto* ref =
      std::find_if(std::begin(samples), std::end(samples),
                   [&](const auto& sample) { return name == sample.file; });
  Check(ref != std::end(samples), "Unknown millisecond IVF fixture");
  Movie movie(path, true);
  Check(std::abs(movie.Duration() * 1000. - ref->duration_ms) < 1e-7,
        "Unexpected millisecond IVF duration");
  auto expect = [&](double ms, int expected) {
    Check(movie.Sample(ms / 1000., true) && movie.frame == expected &&
              !movie.pixels.empty(),
          "Wrong frame selected at IVF timestamp");
  };
  expect(0., 0);
  auto boundary = [&](int ms, int frame) {
    expect(ms - .05, frame - 1);
    expect(ms, frame);
  };
  boundary(ref->second_ms, 1);
  boundary(ref->third_ms, 2);
  const auto third = movie.pixels;
  boundary(ref->middle_ms, ref->frames / 2);
  boundary(ref->last_ms, ref->frames - 1);
  expect(ref->duration_ms - .05, ref->frames - 1);
  Check(!movie.Sample(movie.Duration(), false), "Millisecond IVF EOF");
  movie.Sample(0., false);
  expect(ref->third_ms, 2);
  Check(movie.pixels == third, "Millisecond IVF rewind changed decoded image");
  std::cout << name << " PTS boundaries and rewind passed\n";
}

void MixedVideoTiming(const Rom& rom) {
  // PV627's cinema cuts repeat MOVIE_PLAY, but the authored fades line up
  // with a continuous clock from the first cue, including hidden intervals.
  struct Sample {
    double song_time;
    int display, frame;
    double y;
  };

  constexpr Sample cinema[]{
      {30, 1, 297, 16},          {68.7, 0, 2617, 16},
      {71.93333, 1, 2811, 16},   {97.5, 0, 4343, 16},
      {110.8, 1, 5140, 16},      {118.76666, 1, 5618, 16},
      {118.867, 1, 5624, 18.68}, {120.03333, 1, 5694, 52.14},
      {121.375, 1, 5774, 16.81}, {121.43333, 1, 5778, 16},
      {118.867, 1, 5624, 18.68}};
  constexpr Sample projection[]{{118.867, 1, 7124, 13.89},
                                {121.375, 1, 7275, 15.32}};
  auto verify = [&](int pv, int plays, int frames, int width, int height,
                    const auto& samples) {
    auto* song = rom.Find(pv);
    Check(song && song->Choose() && !song->movie_path.empty(),
          "Missing stage video chart");
    Movie movie(song->movie_path, true);
    Check(movie.width == width && movie.height == height &&
              std::abs(movie.Duration() - frames * kFrameDuration) < 1e-7,
          "Unexpected stage video dimensions or frame rate");
    for (int branch : {1, 2}) {
      auto tl = ChartTimeline::Load(song->Choose()->path, branch);
      Check(std::count_if(tl.movies.begin(), tl.movies.end(),
                          [](auto c) { return c.play; }) == plays,
            "Unexpected number of MOVIE_PLAY cues");
      for (auto sample : samples) {
        auto [time, display] = tl.MovieAt(sample.song_time);
        Check(display == sample.display &&
                  int(time / kFrameDuration + .0001) == sample.frame,
              "Movie visibility or continuous DSC clock changed");
        if (branch == 2)
          continue;
        // Read only the luma plane, including at a hidden cut. Nothing
        // is sent to a renderer, written to disk or played as audio.
        Check(movie.Sample(time, true) && movie.frame == sample.frame,
              "Stage video seek drift");
        const auto count = width * height;
        auto sum = std::accumulate(movie.pixels.begin(),
                                   movie.pixels.begin() + count, 0LL);
        Check(std::abs(double(sum) / count - sample.y) < .1,
              "Stage video fade no longer matches DSC");
      }
    }
  };
  verify(627, 9, 10298, 1920, 1080, cinema);
  verify(255, 1, 12166, 640, 360, projection);
  std::cout
      << "PV627 and PV255: continuous movie clocks, cinema fades and rewinds passed\n";
}

// 同步镜头只决定背景视频的硬切边界。持续画面、播放状态和舞台纹理仍按媒体时钟运行。
void MovieCutTiming(const Rom& rom) {
  ChartTimeline cues;
  cues.movies = {{0., false, 1}, {1., false, 1}};
  Check(cues.MovieCutDelay(.99) == 0.,
        "Display cue without a camera was treated as a cut");
  cues.cameras = {{1., 0, 0, 0}};
  Check(std::abs(cues.MovieCutDelay(.99) - .01) < 1e-8 &&
            cues.MovieCutDelay(.98) == 0. && cues.MovieCutDelay(1.) == 0.,
        "Wrong pre-cut interval");
  cues.movies.back().value = 2;
  Check(cues.MovieCutDelay(.99) == 0.,
        "Texture-only cue triggered a background hold");
  cues.movies.back() = {1., true, 1};
  Check(cues.MovieCutDelay(.99) == 0.,
        "Playback restart was treated as a display cue");

  const auto* song = rom.Find(268);
  Check(song && song->Choose(), "Missing background cut chart");
  const auto tl = ChartTimeline::Load(song->Choose()->path);
  Movie movie(song->movie_path, true);
  auto sample = [&](double t, int expected, bool wait = true) {
    auto [local, display] = tl.MovieAt(t);
    Check(display == 1 && movie.Sample(local, wait, tl.MovieCutDelay(t)) &&
              movie.frame == expected,
          "Mixed background frame is on the wrong side of a camera cut");
  };
  // 直接落在临界区、重复轮询、正常过镜和倒拖都应取得同一对原始 I420 帧。
  sample(35.642, 2135);
  const auto before = movie.pixels;
  sample(35.649, 2135, false);
  Check(movie.pixels == before, "Repeated sample replaced a held frame");
  sample(35.650, 2136, false);
  const auto after = movie.pixels;
  Check(before != after, "Expected a real background cut");
  sample(35.654, 2137);
  sample(35.633, 2135);
  sample(35.638, 2135);
  Check(movie.pixels == before, "Rewind changed the pre-cut frame");
  Check(movie.Sample(35.642, true) && movie.frame == 2136 &&
            movie.pixels == after,
        "Background hold changed ordinary USM timing");
  sample(35.649, 2135);
  sample(35.650, 2136);
  sample(36.099, 2163);
  auto* continuous = movie.pixels.data();
  sample(36.099, 2163, false);
  Check(movie.pixels.data() == continuous,
        "A continuous frame was decoded twice");
  sample(36.125, 2165);
  sample(36.099, 2163);
  sample(177.999, 10668);
  sample(178., 10669);
  // 快速平移的逐像素差异也可能很大。比较相同原帧的全部像素，防止误判产生顿挫。
  auto moving = [&](int id, double t, int expected) {
    const auto* clip = rom.Find(id);
    Check(clip && clip->Choose(), "Missing motion control chart");
    const auto timeline = ChartTimeline::Load(clip->Choose()->path);
    const double delay = timeline.MovieCutDelay(t);
    const auto [local, display] = timeline.MovieAt(t);
    Movie m(clip->movie_path, true);
    Check(display == 1 && delay > 0. && m.Sample(local, true, delay) &&
              m.frame == expected,
          "Continuous background movement was stalled");
    const auto original = m.pixels;
    Check(m.Sample(local, true) && m.frame == expected && m.pixels == original,
          "Continuous background pixels were altered");
  };
  moving(255, 9.299, 557);
  moving(604, 84.866, 1676);
  moving(739, 10.365, 621);
  std::cout
      << "Mixed video hard cuts, continuous motion, clock and rewind checks passed\n";
}

void MovieSweep(const Rom& rom) {
  std::set<fs::path> files;
  for (const auto& song : rom.songs)
    if (!song.movie_path.empty())
      files.insert(song.movie_path);
  Check(!files.empty(), "No videos resolved from song metadata");
  for (const auto& file : files) {
    try {
      Movie movie(file);
      Check(std::isfinite(movie.Duration()) && movie.Duration() > 0,
            "Invalid USM duration");
      const int frames = int(std::lround(movie.Duration() / kFrameDuration));
      Check(frames > 0 &&
                std::abs(movie.Duration() - frames * kFrameDuration) < 1e-7,
            "Unexpected IVF frame rate");
      ExpectFrame(movie, 0);
      ExpectFrame(movie, frames / 2);
      ExpectFrame(movie, frames - 1);
    } catch (const std::exception& e) {
      throw std::runtime_error(file.filename().string() + ": " + e.what());
    }
  }
  std::cout << "Decoded first, middle and final frames of " << files.size()
            << " song videos\n";
}

void SoundTest(const Song& song, const ShowEffects& effects) {
  auto success = ChartTimeline::Load(song.Choose()->path, 2);
  constexpr int rate = 44100;
  const auto first = std::size_t(std::llround(165.86666 * rate));
  // Stop in the middle of the effect. The song must not be extended.
  std::vector<std::int16_t> pcm(2 * (first + 241), 100);
  pcm[2 * (first + 128)] = 32700;
  pcm[2 * (first + 128) + 1] = -32700;
  Check(effects.MixSounds(song, success, pcm, rate) == 1,
        "Missing PV600 success effect");
  Check(std::all_of(pcm.begin(), pcm.begin() + 2 * first,
                    [](int x) { return x == 100; }),
        "Effect changed audio before the DSC cue");
  // Independently decoded PV600 using high/low nibbles as separate IMA
  // streams. Frame 72 is (4357,-2349) before the property gain of 0.35.
  Check(pcm[2 * (first + 72)] == 1625 && pcm[2 * (first + 72) + 1] == -722 &&
            pcm[2 * (first + 128)] == 32767 &&
            pcm[2 * (first + 128) + 1] == -32768 &&
            pcm[2 * (first + 240)] == -1138 && pcm.back() == 6238,
        "Wrong stereo predictor, volume, offset or saturation");
  Audio audio(song.audio_path, false);  // DummyAudio owns the SDL backend.
  double length = audio.Duration();
  audio.Seek(165.0);
  Check(audio.MixEffects(song, success, effects) == 1 &&
            audio.MixEffects(song, success, effects) == 0,
        "SE_EFFECT was omitted or added twice");
  Check(audio.Duration() == length && audio.Time() == 165.0 && audio.Paused(),
        "Mix changed the length or playhead");
  audio.Seek(166.2);
  audio.Seek(165.5);
  Check(audio.Time() == 165.5, "Mixed audio rewind changed playhead");
  audio.SetVolume(.5f);
  audio.SetVolume(1.f);
  Check(audio.MixEffects(song, success, effects) == 0 && audio.Paused() &&
            audio.Time() == 165.5,
        "Gain change replayed effects or changed playhead");
  Check(audio.DeviceRemoved(audio.DeviceId()) && !audio.Audible(),
        "Paused removal failed");
  ExpectFrozen(audio);
  audio.Pause(false);
  AdvanceTo(audio, 165.55);
}

// PV600 的成功路线在 165.86666 秒叠加一次 SE_EFFECT。只使用经 DummyAudio 验证的离线设备。
void SwitchMixTest(const Song& song, const ShowEffects& effects,
                   const fs::path& incompatible) {
  using Probe = AudioMixProbe;
  auto normal = ChartTimeline::Load(song.Choose()->path, 1);
  auto success = ChartTimeline::Load(song.Choose()->path, 2);
  Audio active(song.audio_path, false);
  Audio standby(song.audio_path, true);
  static_assert(noexcept(active.SwitchMix(standby)));
  const auto device = active.DeviceId();
  Check(device && standby.Paused() && !standby.Audible(),
        "Expected dummy output and silent standby");
  Check(active.MixEffects(song, normal, effects) == 0 &&
            standby.MixEffects(song, success, effects) == 1,
        "Branch preparation did not resolve SE_EFFECT");
  const auto dry = Probe::Samples(active);
  const auto wet = Probe::Samples(standby);
  constexpr int rate = 44100;
  const auto first = size_t(std::llround(165.86666 * rate)) * 2;
  Check(dry.size() == wet.size() && dry.size() > first + 1024 &&
            dry.data() != wet.data(),
        "Invalid standby buffers");
  Check(std::equal(dry.begin(), dry.begin() + first, wet.begin()) &&
            !std::equal(dry.begin() + first, dry.begin() + first + 1024,
                        wet.begin() + first),
        "Branch PCM differs at the wrong boundary");
  const auto verify = [&](bool switched) {
    Check(
        Probe::Samples(active).data() == (switched ? wet.data() : dry.data()) &&
            Probe::Samples(standby).data() ==
                (switched ? dry.data() : wet.data()) &&
            Probe::Mixed(active) == switched &&
            Probe::Mixed(standby) != switched,
        "PCM or mixed flag was not swapped in place");
    Check(standby.Paused() && !standby.Audible() && standby.Time() == 29.5 &&
              Probe::Gain(active) == .45f && Probe::Gain(standby) == 0.f,
          "Switch changed independent volume or standby clock");
  };
  const auto check_queue = [&](double seconds) {
    auto samples = std::int64_t(dry.size()) - 2 * std::llround(seconds * rate);
    const int queued = Probe::QueuedBytes(active);
    const auto expected = std::uint64_t(samples) * sizeof(std::int16_t);
    Check(active.Paused() && active.Time() == seconds &&
              active.DeviceId() == device && queued >= 0 &&
              std::uint64_t(queued) == expected,
          "Switch requeued the wrong range or changed paused clock");
  };
  constexpr double position = 165.245678;
  active.Seek(position);
  active.SetVolume(.45f);
  standby.Seek(29.5);
  standby.SetVolume(0);
  // 错误输入不得交换缓冲、改变时钟或碰触设备队列。
  Check(!active.SwitchMix(active) && !standby.SwitchMix(standby) &&
            !standby.SwitchMix(active),
        "Aliased or audible standby accepted");
  Check(Probe::RejectDifferentRate(active, standby),
        "Standby of another sampling rate accepted");
  {
    Audio other(incompatible, true);
    const auto before = Probe::Samples(other);
    Check(before.size() != dry.size() && !active.SwitchMix(other) &&
              Probe::Samples(other).data() == before.data(),
          "Incompatible song replaced active audio");
  }
  standby.Pause(false);
  Check(!active.SwitchMix(standby), "Running standby was accepted");
  standby.Pause(true);
  standby.Seek(29.5);
  verify(false);
  check_queue(position);

  Check(active.SwitchMix(standby), "Paused switch failed");
  verify(true);
  check_queue(position);
  Check(active.MixEffects(song, success, effects) == 0,
        "Switched effect was mixed twice");
  active.Pause(false);
  AdvanceTo(active, position + .025);
  for (bool target : {false, true}) {
    const auto before = active.Time();
    Check(active.SwitchMix(standby) && !active.Paused() &&
              active.DeviceId() == device,
          "Running switch changed the device or paused playback");
    verify(target);
    Check(active.Time() >= before && active.Time() < before + 1.,
          "Running switch jumped in time");
    AdvanceTo(active, before + .025);
  }
  // 重试允许在倒计时切回普通分支，曲终切换也不能重新排入整首音轨。
  active.Pause(true);
  active.Seek(-.123456);
  Check(active.SwitchMix(standby), "Retry switch failed");
  verify(false);
  check_queue(-.123456);
  active.Seek(active.Duration());
  Check(active.SwitchMix(standby), "EOF switch failed");
  verify(true);
  check_queue(active.Duration());

  // 模拟 SDL 设备先消失、主线程尚未收到移除消息。交换仍成功并从最近有效时钟静音接续。
  active.Seek(165.5);
  active.Pause(false);
  AdvanceTo(active, 165.535);
  const auto before = active.Time();
  SDL_CloseAudioDevice(device);
  Check(!active.DeviceAvailable(), "Detached stream reported a valid device");
  Check(active.SwitchMix(standby) && !active.Audible() && !active.Paused(),
        "Lost device prevented branch swap or stopped playback");
  verify(false);
  Check(active.Time() >= before && active.Time() < before + 1.,
        "Lost device moved playhead to EOF");
  const auto anchor = Probe::Anchor(active);
  Check(active.SwitchMix(standby) && Probe::Anchor(active) == anchor,
        "Silent swap reset clock origin");
  verify(true);
  AdvanceTo(active, active.Time() + .025);
  active.Pause(true);
  const auto paused = active.Time();
  Check(active.SwitchMix(standby) && active.Time() == paused,
        "Silent paused retry moved playhead");
  verify(false);
  std::cout
      << "PV600 branch mix: normal/success, queue range, retry, incompatible inputs and lost output passed\n";
}

void SoundSweep(const Rom& rom) {
  // The ROM also retains PV603 and PV621 EASY scripts outside pv_db.txt.
  std::map<std::string, std::vector<fs::path>> scripts;
  for (const auto& item : fs::directory_iterator(rom.Local("script"))) {
    auto name = item.path().filename().string();
    if (name.starts_with("pv_") && item.path().extension() == ".dsc")
      scripts[name.substr(0, name.find('_', 3))].push_back(item.path());
  }
  int songs = 0, charts = 0, cues = 0, selectable = 0;
  constexpr int rate = 8000;
  std::vector<std::int16_t> pcm(2 * rate * 300);
  for (const auto& song : rom.songs) {
    if (song.effect_sound.empty())
      continue;
    auto effects = ShowEffects::Load(rom, song);
    if (song.id == 600) {
      SoundTest(song, effects);
      auto other = rom.Find(203);
      Check(other, "PV203 not found for incompatible audio test");
      SwitchMixTest(song, effects, other->audio_path);
    }
    int count = 0;
    for (const auto& path : scripts["pv_" + std::to_string(song.id)]) {
      auto tl = ChartTimeline::Load(path, 2);
      std::fill(pcm.begin(), pcm.end(), 0);
      int n = effects.MixSounds(song, tl, pcm, rate);
      if (n) {
        Check(std::any_of(pcm.begin(), pcm.end(), [](int v) { return v != 0; }),
              "Silent SE_EFFECT");
        ++charts;
        count += n;
        if (std::any_of(
                song.charts.begin(), song.charts.end(), [&](const auto& c) {
                  return c.exists && c.path.filename() == path.filename();
                }))
          selectable += n;
      }
      tl.branch = 1;
      Check(effects.MixSounds(song, tl, pcm, rate) == 0,
            "Success cue leaked into normal branch");
    }
    if (count)
      ++songs;
    cues += count;
  }
  std::cout << "Mixed " << cues << " SE_EFFECT commands across " << charts
            << " charts, " << songs << " songs (" << selectable
            << " cues listed in pv_db)\n";
  Check(songs == 55 && charts == 224 && cues == 244 && selectable == 242,
        "Missing routed DSC sound events");
}

// 验证四声道判定使用原曲内容，不能在静音声道或普通 BGM 上压低整曲音量。
void VoiceTest(const fs::path& root) {
  using Probe = AudioMixProbe;
  for (const char* name :
       {"song/pv_255.ogg", "song/pv_263_kai.ogg", "bgm/selector_ft_lp.ogg"}) {
    Audio fallback(root / "sound" / name, true, nullptr, 0., true);
    Check(!fallback.HasBacking(), "full mix misdetected as split vocals");
  }
  // 长曲与替代歌手均按各自的 OGG 判断，不能引用默认音轨长度或依赖 PV 编号。
  for (const char* name : {"pv_238_rin.ogg", "pv_269.ogg"}) {
    const auto file = root / "sound/song" / name;
    const double length = Audio(file, true).Duration();
    Audio alternate(file, true, nullptr, 0., true);
    Check(alternate.HasBacking() && alternate.Duration() == length,
          "alternate or long split track changed its original duration");
  }
  const auto path = root / "sound/song/pv_203.ogg";
  Audio song(path, true, nullptr, 0., true);
  const auto pcm = Probe::Samples(song), backing = Probe::Backing(song);
  Check(song.HasBacking() && pcm.size() == backing.size(),
        "voice and backing lengths differ");
  {
    Audio original(path, true);
    Check(std::ranges::equal(pcm, Probe::Samples(original)),
          "full vocal level differs from original stereo decode");
    Check(!song.SwitchMix(original), "incompatible branch replaced backing");
  }
  // 找一个人声和伴奏均有活动的片段，仅做内存内逐样本比较。
  constexpr size_t kBlock = 4096;
  size_t start = 0;
  for (; start + 3 * kBlock < pcm.size(); start += kBlock) {
    const auto pos = start + kBlock + kBlock / 2;
    if (std::abs(pcm[pos] - backing[pos]) > 1000 &&
        std::abs(backing[pos]) > 1000)
      break;
  }
  Check(start + 3 * kBlock < pcm.size(), "missing active vocal interval");
  song.Seek(double(start) * song.Duration() / pcm.size());
  std::array<int16_t, kBlock> output;
  Probe::RenderSong(song, output);
  Check(std::ranges::equal(output, pcm.subspan(start, kBlock)),
        "full mix changed during playback");
  song.SetSinging(false);
  Probe::RenderSong(song, output);
  Check(std::equal(output.begin() + kBlock / 2, output.end(),
                   backing.begin() + start + kBlock + kBlock / 2),
        "miss did not retain original backing");
  song.SetSinging(true);
  Probe::RenderSong(song, output);
  Check(std::equal(output.begin() + kBlock / 2, output.end(),
                   pcm.begin() + start + 2 * kBlock + kBlock / 2),
        "voice restoration changed playback position");
  song.SetSinging(false);
  song.Seek(-1.);
  Probe::RenderSong(song, output);
  Check(std::ranges::all_of(output, [](int v) { return v == 0; }),
        "retry countdown contains audio");
  song.Seek(0.);
  Probe::RenderSong(song, output);
  Check(std::ranges::equal(output, pcm.first(kBlock)),
        "retry did not restore singing");
  Audio standby(path, true, nullptr, 0., true);
  Check(song.SwitchMix(standby) &&
            Probe::Backing(standby).data() == backing.data() &&
            Probe::Samples(standby).data() == pcm.data(),
        "branch did not transfer both tracks");
  Check(AudioTest(path, false, true) == song.Duration(),
        "callback changed song duration");
  std::cout << "Split vocals, original mix, fallback and dummy clock passed\n";
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc >= 3 && std::string_view(argv[1]) == "--timestamp-videos") {
      for (int i = 2; i < argc; ++i)
        TimestampMovie(fs::absolute(argv[i]));
      return 0;
    }
    const bool video_only =
        argc == 3 && std::string_view(argv[2]) == "--video-only";
    const bool voice_only =
        argc == 3 && std::string_view(argv[2]) == "--voice-only";
    Check(argc == 2 || video_only || voice_only,
          "Usage: media_test ROM [--video-only|--voice-only] or "
          "media_test --timestamp-videos FILE.usm ...");
    auto rom = fs::absolute(argv[1]).lexically_normal();
    if (fs::is_directory(rom / "rom"))
      rom /= "rom";
    std::optional<test::DummyAudio> dummy;
    if (!video_only) {
      const auto ogg = rom / "sound/song/pv_203.ogg";
      dummy.emplace();
      VoiceTest(rom);
      if (voice_only)
        return 0;
      HitOutputTest(rom);
      MovieTailTest(ogg);
      std::atomic_bool cancel{true};
      bool cancelled = false;
      try {
        Audio ignored(ogg, false, &cancel);
      } catch (const std::runtime_error& e) {
        cancelled = std::string_view(e.what()) == "Audio loading cancelled";
      }
      Check(cancelled, "Cancelled OGG load opened a device");
      const auto duration = AudioTest(ogg, false);
      Check(AudioTest(ogg, true) == duration,
            "Muted playback changed duration");
      std::cout << "PV203 OGG: " << duration
                << " s, SDL dummy and silent clocks passed\n";
    }
    MovieTest(rom / "movie/pv_203.usm");
    std::cout << "PV203 USM: " << kFrameCount
              << " frames, sync/async decode and rewinds passed\n";
    auto db = Rom::Open(rom);
    if (!video_only)
      SoundSweep(db);
    MixedVideoTiming(db);
    MovieCutTiming(db);
    MovieSweep(db);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Media test failed: " << error.what() << '\n';
    return 1;
  }
}
