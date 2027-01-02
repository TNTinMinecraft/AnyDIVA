#include "player/capture.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

#include <SDL3/SDL.h>

#include "app/input.h"
#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "media/audio_clock.h"
#include "player/show.h"
#include "scene/stages.h"

namespace anydiva::player {
namespace {
// 为 PNG、管线 CSV 与调试记录生成共同的 UTF-8 路径前缀。
std::string SnapshotPath(const Options& opts, int pv, double t,
                         std::string_view label, std::size_t index = 0) {
  fs::create_directories(opts.output);
  std::ostringstream name;
  name << "pv" << std::setfill('0') << std::setw(3) << pv << '-' << label
       << '-';
  // 相邻脚本时刻可能落在同一毫秒。连续导出按索引区分，保留单帧文件名兼容性。
  if (opts.capture_each)
    name << std::setw(5) << index << '-';
  name << std::fixed << std::setprecision(3) << t;
  auto u = (opts.output / name.str()).u8string();
  return {reinterpret_cast<const char*>(u.data()), u.size()};
}
}  // namespace

FrameCapture::FrameCapture(const Options& options)
    : opts_(options), samples_(opts_.samples), warmup_(opts_.check) {
  if (opts_.trace_frames)
    live_.reserve(opts_.trace_frames);
  if (opts_.trace_sync)
    live_.reserve(18000);
  if (opts_.frames > 0) {
    intervals_.reserve(opts_.frames);
    samples_.reserve(samples_.size() + std::size_t(opts_.frames));
  }
  if (!opts_.frame_times.empty())
    samples_ = opts_.frame_times;
  else
    for (int i = 0; i < opts_.frames; ++i)
      samples_.push_back(opts_.start + i / opts_.capture_fps);
  if (samples_.empty())
    samples_.push_back(opts_.mode == Mode::kLibrary ? 0 : 10);
}

// 一次输入按一个采样轮提交。让持续方向穿过纯续点，面键的第二套来源可在 HOLD 中重按。
// 取样时刻是最后一轮的时间，和手动控制时一样在该轮结束后再画图标。
void FrameCapture::ReplayRhythm(Show& show, double time, double last_step) {
  auto& game = *show.game;
  if (game.chart.groups.empty())
    return;
  const int offset =
      ClampTimingMs(show.offset) + ClampTimingMs(show.hud->song_offset);
  game.assist = show.hud->assist;
  const double before = time - last_step;
  const int steps = std::max(0, 1 + int(std::ceil((before + show.lead) * 60.)));
  int slides = 0;
  unsigned alternate = 0;
  for (int f = steps; f >= 0; --f) {
    const double now = f == 0 ? time : before - (f - 1) / 60.;
    const float dt = f == 0 ? static_cast<float>(last_step) : 1.f / 60.f;
    RhythmInputFrame sample;
    sample.pv_end =
        show.timeline.end_time > 0. && now >= show.timeline.end_time - .00001;
    if (show.opts.replay_misses) {
      game.AdvanceFrame(now, dt, sample, offset);
      show.hud->AdvanceLife(game, now);
      continue;
    }
    unsigned second_slide = 0;
    if (game.Active(game.next)) {
      const auto& group = game.chart.groups[game.next];
      if (!group.PureContinuation() &&
          game.Remaining(game.next, now) <= 1.f / 120.f) {
        if (group.notes.size() == 2 && group.notes[0].Slide() &&
            group.notes[0].lane == group.notes[1].lane) {
          second_slide = unsigned(group.Mask()) << 6;
          slides = group.Mask();
        }
        sample.pressed = game.hit_mask ? 0 : group.Mask();
        alternate ^= sample.pressed & 15;
      }
    }
    sample.held = game.hold_mask | slides | sample.pressed;
    const auto keys = [&](unsigned mask) {
      return (mask & ~alternate) | ((mask & alternate) << 6);
    };
    sample.source_keys = keys(sample.held) | second_slide;
    sample.pressed_keys =
        keys(sample.pressed) | (sample.pressed ? second_slide : 0);
    for (int i = 0; i < 2; ++i)
      sample.slide_down[i] = InputMapping::Sources(4 + i) &
                             InputMapping::SourceSlots(sample.source_keys);
    for (int lane = 0; lane < 4; ++lane) {
      const auto sources = InputMapping::Sources(lane);
      sample.down[lane] =
          sources & InputMapping::SourceSlots(sample.source_keys);
      sample.fresh[lane] =
          sources & InputMapping::SourceSlots(sample.pressed_keys);
    }
    const auto before = game.next;
    game.AdvanceFrame(now, dt, sample, offset);
    show.hud->AdvanceLife(game, now);
    if (game.next != before) {
      const auto& g = game.chart.groups[before];
      slides =
          (g.chain_head || g.continuation) && !g.chain_end ? g.Mask() & 48 : 0;
    }
    show.down = sample.source_keys;
  }
}

double FrameCapture::Time(Show& show, bool starting) {
  if (!opts_.check) {
    if (starting)
      BreakInterval();
#ifdef ANYDIVA_METAL_PRESENT
    if (starting && bgfx::getRendererType() == bgfx::RendererType::Metal) {
      using Mode = platform::MetalPresentTrace::Mode;
      present_.emplace(opts_.trace_sync ? Mode::kRecord : Mode::kPacing);
    }
#endif
    if (opts_.Tracing())
      sampled_at_ = std::chrono::steady_clock::now();
    if (opts_.trace_sync) {
      device_at_sample_ = show.audio->OutputPosition();
      if (live_.empty()) {
        const auto* driver = SDL_GetCurrentAudioDriver();
        const auto timing = show.audio->OutputTiming();
        std::cout << "Sync driver=" << (driver ? driver : "unknown")
                  << " source=" << show.audio->SampleRate()
                  << " rate=" << timing.rate << " block=" << timing.frames
                  << " volume=" << opts_.trace_volume
                  << " duration=" << show.Duration() << std::endl;
      } else if (sampled_at_ - started_ >
                 std::chrono::duration<double>(show.Duration() + 15.)) {
        throw std::runtime_error("Sync trace timed out before the MV ended");
      }
    }
    double seconds = show.audio->Time();
    // 交接时上次显示的姿态已就绪。若还不足一拍，先呈现这一姿态。
    // 保留完整音频差到下一拍，不覆盖跳转、重新定位或真正的长帧。
    const double previous = show.actor_clock.Time();
    if (starting && previous != ActorClock::kUnseen && seconds >= previous &&
        seconds - previous < 1. / 60.)
      seconds = previous;
    show.camera_step = show.camera_timer.Sample(seconds, !show.audio->Paused());
    return seconds;
  }
  // 原始采集的 ns 从 DSC 零点起算，动作和相机轨道则以 MUSIC_PLAY 为零点。
  // 不丢弃音乐之前的真实预热拍。每拍 M 独立，不能用两个脚本时刻相减代替。
  double sample = samples_.at(index_);
  if (!opts_.measured_ratios.empty()) {
    sample -= show.timeline.music_start;
    show.measured_step = opts_.measured_ratios.at(index_);
    show.camera_step =
        opts_.camera_steps.empty() ? 0.f : opts_.camera_steps.at(index_);
  }
  const double duration = show.audio->Duration();
  // 单点抽帧不继承邻近样本的亮度和监视器画面。等距和非等距的连续回放都逐帧累积。
  if (warmup_ && !opts_.frames)
    show.ResetTimelineHistory();
  // start + index / fps 在音频末端可能多出一个双精度间隔。只接纳紧邻的
  // 下一个浮点数，统一使用真实音频长度为各个通道取样。
  if (sample > std::nextafter(duration, sample))
    throw std::runtime_error("Sample after end of song");
  const double t = std::min(sample, duration);
  if (show.game) {
    show.ResetRound();
    ReplayRhythm(
        show, t,
        opts_.sample_steps.empty() ? 1. / 60. : opts_.sample_steps.at(index_));
  }
  return t;
}

// 实播记录沿用主画面路径。分别记录采样和结束提交时刻，媒体时间与倍率取
// 同一帧已接受的值，重复帧以零增量标记，不能当成新的模拟步。
bool FrameCapture::TracePlayback(const Show& show, double draw,
                                 double submit_device, std::uint32_t frame_id) {
  if (show.audio->Paused() || show.finished || show.leave)
    throw std::runtime_error("Live trace interrupted before requested count");
  if (live_.empty())
    started_ = sampled_at_;
  const double elapsed =
      std::chrono::duration<double>(sampled_at_ - started_).count();
  const double submitted =
      std::chrono::duration<double>(timer_ - started_).count();
  const double accepted = show.actor_clock.Time();
  if (!std::isfinite(accepted) || accepted == ActorClock::kUnseen)
    throw std::runtime_error("Missing live actor clock");
  live_.push_back({elapsed, submitted, accepted,
                   show.actor_clock.Ratio(accepted), show.pose_ratio,
                   show.pose_steps, device_at_sample_, submit_device, draw,
                   frame_id});
  if (opts_.trace_sync) {
    // 设备可能在播放中发生变化，不能用写盘时的设备格式覆盖整段记录。
    const auto timing = show.audio->OutputTiming();
    live_.back().output_rate = timing.rate;
    live_.back().output_frames = timing.frames;
  }
  if (opts_.trace_sync ||
      live_.size() < static_cast<std::size_t>(opts_.trace_frames))
    return false;
  WriteTrace(show);
  return true;
}

void FrameCapture::FinishSync(const Show& show) {
  if (!show.finished || live_.empty() ||
      show.audio->Time() < show.Duration() - .00001)
    throw std::runtime_error("Incomplete MV clock trace");
  const double end = show.audio->OutputPosition();
  std::cout << "Sync complete, frames=" << live_.size()
            << " final device=" << end << std::endl;
  WriteTrace(show);
}

void FrameCapture::WriteTrace(const Show& show) {
#ifdef ANYDIVA_METAL_PRESENT
  platform::MetalPresentRecords presented;
  if (opts_.trace_sync && present_) {
    bgfx::frame(BGFX_FRAME_FLUSH);
    presented = present_->Finish(std::chrono::milliseconds(1000));
  }
#endif
  std::ofstream out(opts_.output / "playback.csv");
  out << "frame,wall_s,submit_s,music_s,dsc_s,M,pose_ratio,pose_steps";
  if (opts_.trace_sync)
    out << ",device_s,submit_device_s,duration_s,rate_hz,buffer_frames,draw_s,"
           "completed,source_rate_hz";
#ifdef ANYDIVA_METAL_PRESENT
  if (opts_.trace_sync && present_)
    out << ",present_status,present_s";
#endif
  out << '\n' << std::setprecision(15);
  for (std::size_t i = 0; i < live_.size(); ++i) {
    const auto& f = live_[i];
    out << i << ',' << f.elapsed << ',' << f.submitted << ',' << f.media << ','
        << f.media + show.timeline.music_start << ',' << f.ratio << ','
        << f.pose_ratio << ',' << f.pose_steps;
    if (opts_.trace_sync)
      out << ',' << f.device << ',' << f.submit_device << ',' << show.Duration()
          << ',' << f.output_rate << ',' << f.output_frames << ',' << f.draw
          << ',' << (show.finished && i + 1 == live_.size()) << ','
          << show.audio->SampleRate();
#ifdef ANYDIVA_METAL_PRESENT
    if (opts_.trace_sync && present_) {
      const auto found = presented.find(f.frame_id);
      if (found == presented.end()) {
        out << ",missing,";
      } else {
        const auto& sample = found->second;
        out << ',' << sample.status << ',';
        if (std::string_view(sample.status) == "presented")
          out << std::chrono::duration<double>(sample.steady - started_)
                     .count();
      }
    }
#endif
    out << '\n';
  }
  if (!out.flush())
    throw std::runtime_error("Cannot write playback.csv");
}

bool FrameCapture::Submit(Renderer& renderer, Show* show, int menu_pv,
                          double time) {
  using Clock = std::chrono::steady_clock;
  if (opts_.fullscreen && opts_.Tracing() && show) {
    const auto& io = ImGui::GetIO();
    if (!renderer.IsFullscreen())
      throw std::runtime_error("Trace left desktop fullscreen");
    if (live_.empty())
      std::cout << "Fullscreen window=" << io.DisplaySize.x << 'x'
                << io.DisplaySize.y << " pixels="
                << io.DisplaySize.x * io.DisplayFramebufferScale.x << 'x'
                << io.DisplaySize.y * io.DisplayFramebufferScale.y << std::endl;
  }
  // 独立样本各预热一次，连续回放只预热首帧。截图回读不额外推进演出时钟。
  if (warmup_) {
    renderer.end();
    if (opts_.frames)
      renderer.EndWarmup();
    timer_ = Clock::now();
    warmup_ = false;
    return false;
  }
  std::string file;
  if ((opts_.check || requested_) &&
      (!opts_.frames || opts_.capture_each || index_ + 1 == samples_.size())) {
    if (show) {
      file = SnapshotPath(opts_, show->request.song.id, time,
                          show->game ? "rhythm" : "mv", index_);
    } else {
      file = SnapshotPath(opts_, menu_pv, 0, "library");
    }
  }
  requested_ = false;
  const auto submission = renderer.end(file);
  const auto end = Clock::now();
  const double device =
      opts_.trace_sync && show ? show->audio->OutputPosition() : 0.;
  const auto elapsed =
      timer_ == Clock::time_point{}
          ? 0.
          : std::chrono::duration<double, std::milli>(end - timer_).count();
  // 相邻两次都在实时播放 MV 才采样。暂停、拖动和离线抽帧保留原有 CSV 语义。
  const bool playing_mv = show && !opts_.check && !show->game &&
                          !show->finished && !show->dragging_time &&
                          !show->audio->Paused();
  if (previous_mv_frame_ && playing_mv)
    show->playback.frame_rate.Push(float(elapsed));
  previous_mv_frame_ = playing_mv;
  if (show)
    show->playback.Finish(time, float(elapsed), submission);
  if (opts_.frames)
    intervals_.push_back(elapsed);
  // 完整帧到这里才结束。写通道表和整段 CSV 不应虚增最后一帧的 CPU 间隔。
  // GPU 计数器来自异步回读，不能与这些主线程时段相加。
  if (!file.empty() && show) {
    try {
      renderer.LogPipeline(file);
      show->ExportFrame(file, time, renderer);
    } catch (const std::exception& ex) {
      if (opts_.check)
        throw;
      show->Warn(ex.what());
      show->debug = true;
    }
  }
  timer_ = file.empty() ? end : Clock::now();
  if (opts_.Tracing() && show)
    return TracePlayback(*show, time, device, submission.frame_id);
  warmup_ = opts_.check && !opts_.frames;
  if (!opts_.check || ++index_ < samples_.size())
    return false;
  Verify(renderer, show);
  return true;
}

void FrameCapture::Verify(Renderer& renderer, const Show* show) {
  renderer.VerifyCaptures(opts_.frames && !opts_.capture_each ? 1 : index_);
  if (!intervals_.empty()) {
    std::sort(intervals_.begin(), intervals_.end());
    if (opts_.frame_times.empty())
      std::cout << opts_.capture_fps << " Hz timeline";
    else
      std::cout << (opts_.measured_ratios.empty()
                        ? "Recorded script times"
                        : "Recorded DSC times and actor steps");
    std::cout << ", CPU frame intervals incl. submit/present. Median "
              << intervals_[intervals_.size() / 2] << " ms, p95 "
              << intervals_[intervals_.size() * 95 / 100] << " ms, longest "
              << intervals_.back() << " ms" << std::endl;
  }
  if (show && !show->warning.empty())
    throw std::runtime_error(show->warning);
  if (show && show->stages && !show->stages->error.empty())
    throw std::runtime_error(show->stages->error);
  std::cout << "Validated " << index_ << " frame(s) on " << renderer.Backend()
            << std::endl;
}
}  // namespace anydiva::player
