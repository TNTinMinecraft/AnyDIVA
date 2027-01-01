#include "player/show.h"

#include <algorithm>
#include <cmath>
#include <future>
#include <iostream>

#include "actors/props.h"
#include "effects/scene_fx.h"
#include "gameplay/hud.h"
#include "gameplay/hud_rom.h"
#include "gameplay/rhythm.h"
#include "media/hitsound.h"
#include "pipeline/captions.h"
#include "player/show_load.h"
#include "resources/camera_settings.h"
#include "resources/mod_lyrics.h"
#include "scene/stages.h"
#include "sprites/titles.h"

namespace anydiva::player {

CameraTrack Show::CameraFor(const fs::path& root, Song s,
                            const SlotNames& outfits) {
  for (const auto& [slot, outfit] : outfits)
    s.cast[slot] = outfit.substr(0, 3);
  return CameraTrack::Load(root, s);
}

void Show::Warn(std::string message) {
  std::cerr << message << '\n';
  if (!warning.empty())
    warning += "  /  ";
  warning += message;
}

Show::MovieSelection Show::SelectMovie(double time) const {
  const auto& song = request.song;
  Movie* other = second_movie.get();
  if (movie && song.second_movie_path == song.movie_path)
    other = movie.get();
  const auto state =
      timeline.MovieSlotsAt(time, {bool(movie), other != nullptr});
  if (state.slots[1].display)
    return {other, state.slots[1], 1};
  return {movie.get(), state.slots[0], 0};
}

bool Show::OpeningReady(double time) const {
  // 演员 Geometry 在交接前必须已经创建。没有演员的纯视频、2D 和教程场景
  // 不应因为这个条件被永久阻塞。
  if (actors && !geometry)
    return false;

  // 开场取景可能切到历史场次，必须重新核对主视口正在使用的包。
  // 无场次、脚本主动隐藏舞台和已有明确缺包警告的降级路径无需等待。
  if (stages && playback.draw_stage && params->StageVisible(time) &&
      stages->error.empty() && !stages->ReadyAt(time))
    return false;

  // DrawMovie 在首帧会同步请求当前可见的视频帧。只有确实落在视频层的
  // 时刻才检查 uploaded，隐藏视频层和没有视频资源的曲目直接通过。
  if ((movie || second_movie) && playback.draw_video) {
    const auto [decoder, slot, index] = SelectMovie(time);
    const auto layer = request.song.GetVideoLayer(slot.display);
    const bool visible = decoder && layer != VideoLayer::kHidden &&
                         slot.seconds >= 0. &&
                         slot.seconds < decoder->Duration();
    if (visible && (movie_layer != layer || uploaded_slot != index ||
                    uploaded < 0 || uploaded != decoder->frame))
      return false;
  }
  return true;
}

void Show::LoadChart(const Rom& rom, ShowLoad* progress, Purpose purpose) {
  auto& s = request.song;
  auto c = s.Choose();
  if (progress)
    progress->Checkpoint(ShowLoad::kScript);
  if (c) {
    timeline = ChartTimeline::Load(
        c->path, request.branch.value_or(opts.branch), s.edit);
    if (request.mode == Mode::kMovie)
      camera_angles = CameraAngles(ReadCameraSettings(rom.root));
    // 仅挂载歌词文件不代表游戏会主动显示，默认保留原始脚本的空白段。
    if (opts.mod_lyrics)
      ApplyModLyrics(rom, s, timeline);
    level = c->label;
  }
  if (request.mode != Mode::kMovie) {
    if (!c)
      throw std::runtime_error("没有可用谱面");
    auto chart = RhythmChart::Read(timeline.script, timeline.branch);
    if (chart.groups.empty())
      throw std::runtime_error("谱面没有可演奏的音符");
    // 音轨零点对应 MUSIC_PLAY。未指定练习时间时从脚本零点预滚。
    lead = std::max(0., chart.music_start);
    // 备用分支的预读时刻和离线抽帧的第一个样本都不代表练习起点。
    const bool initial = purpose == Purpose::kPlayback && opts.samples.empty();
    BeginRound(std::move(chart), initial ? request.start : 0.);
    if (progress)
      progress->Checkpoint(ShowLoad::kHud);
    hud = std::make_unique<RhythmHud>(rom, request.song, timeline,
                                      request.menu_language);
  } else if (!request.playlist && opts.mode == Mode::kLibrary) {
    movie_actions = std::make_unique<HudRom>(
        rom, request.song, request.menu_language, HudRom::Pages::kMovieResult);
  }
}

SlotNames Show::LoadScene(const Rom& rom, ShowLoad* progress) {
  const auto& song = request.song;
  if (song.MusicOnly())
    return {};
  if (progress)
    progress->Checkpoint(ShowLoad::kScene);
  params = std::make_unique<RenderParamTrack>(rom, song, timeline);
  SlotNames outfits;
  if (opts.actors || !request.cast.empty())
    outfits = ResolveCast(song, LoadWardrobe(rom), request.cast);
  if (opts.stage) {
    const CastEffects variants(rom, song, outfits);
    stages = std::make_unique<Stages>(
        rom, song, timeline, &variants, opts.stage_formats,
        progress ? &progress->cancelled : nullptr);
  }
  try {
    cameras = CameraFor(rom.root, song, outfits);
  } catch (const std::exception& error) {
    Warn(error.what());
  }
  return outfits;
}

void Show::BeginRound(RhythmChart chart, double practice_start) {
  game = std::make_unique<RhythmGame>(
      std::move(chart), std::min(3, request.level),
      request.mode == Mode::kPractice, request.no_fail || request.song.tutorial,
      practice_start);
}

double Show::RoundStart() const {
  // 24F396 的音乐定位以 MUSIC_PLAY 为原点。起点早于音乐时仍有一段静音预滚。
  return game->PracticeStart() - lead;
}

double Show::LoadMedia(const Rom& rom, ShowLoad* progress, Purpose purpose) {
  const auto& s = request.song;
  if (progress)
    progress->Checkpoint(ShowLoad::kSound);
  try {
    const bool silent = (opts.muted && !opts.trace_sync) || opts.check ||
                        purpose == Purpose::kAlternateBranch;
    audio = std::make_unique<Audio>(
        s.audio_path, silent, progress ? &progress->cancelled : nullptr,
        game ? timeline.end_time : timeline.PlaybackEnd(),
        game && !request.rhythm_display.sing_on_miss);
    if (opts.trace_sync) {
      // 在设备暂停时设置演出音量。--mute 也保留真实出队节奏。
      audio->SetVolume(opts.trace_volume);
      if (!audio->Audible())
        throw std::runtime_error("Sync trace requires an audio output device");
    }
  } catch (...) {
    if (progress && progress->cancelled)
      throw LoadCancelled{};
    throw;
  }
  // 开场的舞台、视频和二维图层按首次实际呈现的脚本时间预读。
  // 备用分支在目标处接管已有时钟，不能再从脚本零点开始。
  const bool alternate = purpose == Purpose::kAlternateBranch;
  if (game && !alternate && game->PracticeStart() > 0. &&
      RoundStart() >= Duration() - .00001) {
    // 试听音轨可能长于实际演出。越界时按有效时长重选起点，判定和画面一起回退。
    const double limit = std::max(0., std::floor(Duration() + lead - 30.));
    BeginRound(std::move(game->chart), limit);
  }
  const double at = game && !alternate
                        ? RoundStart()
                        : std::clamp(request.start, 0., Duration());
  if (alternate)
    return at;
  if (game && !request.rhythm_display.sing_on_miss && !audio->HasBacking())
    Warn("当前曲目未检测到独立人声，失误时保留原始混音");
  if (game && audio->Audible())
    hit = std::make_unique<HitSound>(
        rom.root, s.id, request.rhythm_display.hit_selection, level);
  if (!audio->Audible() && !opts.muted && !opts.check)
    Warn("音频输出不可用，正在静音播放");
  if (progress)
    progress->Checkpoint(ShowLoad::kMovie);
  if (!s.HasMovie() || !opts.video)
    return at;
  const auto load = [&](std::unique_ptr<Movie>& decoder, const fs::path& path) {
    if (path.empty())
      return;
    try {
      decoder = std::make_unique<Movie>(path, true);
    } catch (const std::exception& e) {
      if (opts.check || s.MusicOnly())
        throw;
      Warn(e.what());
    }
  };
  load(movie, s.movie_path);
  // 备用分支交接时复用解码器，因此按完整脚本预检，但不为未引用或同源的槽一额外开流。
  if (!s.second_movie_path.empty() && s.second_movie_path != s.movie_path &&
      std::any_of(timeline.script.commands.begin(),
                  timeline.script.commands.end(), [&](const DscCommand& c) {
                    return c.op == 102 && timeline.script.Args(c)[0] == 1;
                  }))
    load(second_movie, s.second_movie_path);
  // --start 可从任意镜头进入。预解码时也必须使用选定槽的局部时钟。
  const auto [decoder, slot, index] = SelectMovie(at);
  if (decoder) {
    try {
      const bool visible = slot.display && slot.seconds >= 0 &&
                           slot.seconds < decoder->Duration();
      const double cut_delay =
          visible && s.GetVideoLayer(slot.display) == VideoLayer::kBack
              ? timeline.MovieCutDelay(at)
              : 0.;
      decoder->Sample(visible ? slot.seconds : 0., true, cut_delay);
    } catch (const std::exception& e) {
      if (opts.check || s.MusicOnly())
        throw;
      (decoder == movie.get() ? movie : second_movie).reset();
      Warn(e.what());
    }
  }
  return at;
}

void Show::LoadEffects(const Rom& rom, const SlotNames& outfits,
                       ShowLoad* progress, double stage_time) {
  const auto& s = request.song;
  const auto* c = s.Choose();
  if (progress)
    progress->Checkpoint(ShowLoad::kStage);
  if (stages) {
    stages->Sample(stage_time, true, progress ? &progress->cancelled : nullptr);
    if (!stages->error.empty())
      Warn(stages->error);
  }
  if (progress)
    progress->Checkpoint(ShowLoad::kGraphics);
  if (game || !s.verses.empty())
    try {
      captions = std::make_unique<Captions>(rom, s);
    } catch (const std::exception& e) {
      Warn(std::string("ROM 字库不可用，使用界面字体  ") + e.what());
    }
  if (c)
    try {
      titles = std::make_unique<Titles>(opts.home, rom, s, timeline,
                                        request.menu_language);
      if (opts.aet && !opts.cpu_aet)
        titles->StartStreaming(stage_time);
    } catch (const std::exception& e) {
      Warn(e.what());
    }
  if (progress)
    progress->Checkpoint(ShowLoad::kEffects);
  if (s.AnimationOnly() && (!titles || !titles->Active()))
    throw std::runtime_error("2D 动画缺少可用的 AET 图层");
  effects = ShowEffects::Load(rom, s);
  if (c && !s.MusicOnly()) {
    const SlotNames empty;
    fx = std::make_unique<SceneFx>(rom, s, timeline, effects,
                                   opts.actors ? outfits : empty,
                                   progress ? &progress->cancelled : nullptr);
  }
  if (effects.missing || effects.unresolved_play)
    Warn(effects.notes);
  try {
    mixed_sounds = audio->MixEffects(s, timeline, effects);
  } catch (const std::exception& e) {
    if (opts.check)
      throw;
    Warn(e.what());
  }
}

Show::Show(Request req, const Rom& rom, const Options& options, int calibration,
           ShowLoad* progress, Purpose purpose)
    : request(std::move(req)),
      opts(options),
      source_rom(rom),
      offset(calibration),
      debug(opts.debug),
      toon(request.toon.value_or(opts.toon)) {
  if (progress)
    progress->Checkpoint(ShowLoad::kCheck);
  // 命令行直接进曲时也冻结本次语言，让教学动画、HUD 和备用分支使用同一套图集。
  if (request.menu_language.empty())
    request.menu_language = opts.menu_language;
  CheckResources(request, opts);
  controls = !opts.clean;
  lyrics = opts.lyrics && request.rhythm_display.lyrics;
  playback.tab = opts.debug_tab;
  playback.magnifier = opts.magnifier;
  playback.draw_aet = opts.aet;
  if (opts.frames > 0)
    playback.frame_limit = static_cast<std::size_t>(opts.frames);
  playback.rig.SetPreset(opts.rig);
  auto& s = request.song;
  LoadChart(rom, progress, purpose);
  if (hud) {
    hud->dim = request.rhythm_display.dim;
    hud->modifier = request.rhythm_display.modifier;
    hud->clear_marks = request.rhythm_display.clear_marks;
    hud->rhythm_icons = request.rhythm_display.rhythm_icons;
    hud->hit_sounds = request.rhythm_display.hit_sounds;
    hud->assist = request.rhythm_display.assist;
    hud->song_offset = request.song_offset;
  }
  const auto outfits = LoadScene(rom, progress);

  // 演员和媒体解码并行。future 在本函数退出前等待，不允许演员读取已析构的歌曲或时间轴。
  std::future<std::unique_ptr<Actors>> loading;
  if (!s.MusicOnly() && s.Choose() && opts.actors) {
    loading = std::async(std::launch::async, [this, &rom] {
      return std::make_unique<Actors>(rom, request.song, timeline,
                                      request.cast);
    });
  }
  const bool alternate = purpose == Purpose::kAlternateBranch;
  const double stage_time = LoadMedia(rom, progress, purpose);
  request.start = stage_time;  // 上传、近切预取与视频解码共用同一次范围校正。
  LoadEffects(rom, outfits, progress, stage_time);
  if (progress)
    progress->Checkpoint(ShowLoad::kCast);
  if (loading.valid()) {
    try {
      actors = loading.get();
    } catch (const std::exception& e) {
      if (!request.cast.empty() || opts.check || alternate)
        throw;
      Warn(std::string("角色载入失败  ") + e.what());
    }
  }
  pipeline = opts.pipeline;
  // 备用分支接管当前音频设备及其音量，不在后台读取主线程正在保存的偏好。
  if (!alternate && opts.prefs) {
    audio->SetVolume(opts.prefs->stage_volume);
    if (hit)
      hit->SetVolume(opts.prefs->voice_volume);
  }
  playback.navigation.Collect(timeline, Duration());
  // 后台预采样分支目标附近的 CPU 姿态。首次绘制仍按音频实时时刻采样并上传动态顶点。
  if (alternate && actors)
    actors->Sample(stage_time, &timeline);
  if (game) {
    audio->Seek(stage_time);
    settle_stage = settle_movie = true;
  } else {
    Seek(opts.check ? 0 : stage_time, SeekMode::kRestart);
  }
  if (progress)
    progress->Checkpoint(ShowLoad::kMips);
  if (alternate)
    return;
  std::cout << "PV " << s.id << "  " << s.title << "  " << Duration()
            << "s  stage " << (stages ? stages->name : "-") << "  actors "
            << (actors ? actors->size() : 0) << "  movie "
            << (movie ? movie->width : 0) << "  SE " << mixed_sounds << "  "
            << level << std::endl;
}

Show::~Show() = default;

void Show::Pause(bool value) {
  if (finished)
    return;
  if (value && hit)
    hit->Stop();
  camera_timer.Reset();
  camera_step = 0.f;
  if (!value)
    actor_clock.Reset();
  audio->Pause(value);
  down = 0;
  frame_input = {};
  rhythm_clock.reset();
  pause_choice = 0;
  if (hud && !value)
    hud->Reset();
}

void Show::Retry() {
  if (leave || (!game && !finished))
    return;
  ResetRound();
  restart_pending = true;
}

void Show::ResetRound() {
  // 即使从连续播放触发重试，切换音频队列和定位舞台也必须在暂停状态下完成。
  audio->Pause(true);
  if (!game) {
    playback.frame_rate.Clear();
    finished = false;
    movie_choice = 0;
    movie_result_since = -1.;
    Seek(0., SeekMode::kRestart);
    return;
  }
  reset_input = true;
  hud->timing_adjusted = false;
  // 分支交换会带走判定对象。用本局记录的练习起点，不复用备用分支的预热时刻。
  BeginRound(std::move(game->chart), game->PracticeStart());
  finished = new_best = false;
  audio->Seek(RoundStart());
  ResetTimelineHistory();
  Pause(true);
  hud->Reset();
}

void Show::Action(int command) {
  if (command == 1)
    Pause(false);
  if (command == 2)
    Retry();
  if (command == 3)
    leave = true;
}

double Show::Duration() const {
  const double end = game ? timeline.end_time : timeline.PlaybackEnd();
  return end > 0. ? std::min(end, audio->Duration()) : audio->Duration();
}

void Show::Seek(double seconds, SeekMode mode) {
  if (hit)
    hit->Stop();
  seconds = std::clamp(seconds, 0., Duration());
  playback.navigation.Reset(seconds);
  audio->Seek(seconds);
  ResetTimelineHistory(mode);
}

void Show::ResetTimelineHistory(SeekMode mode) noexcept {
  const bool keep_animation_history = mode == SeekMode::kRevisit;
  if (titles)
    titles->ResetPlayback(keep_animation_history);
  title_time = -999;
  if (stages)
    stages->ResetPlayback(keep_animation_history);
  if (fx)
    fx->particles.ResetPlayback();
  capture_clock.Reset();
  alpha_clock.Reset();
  post_clock.Reset();
  camera_clock.Reset();
  camera_angles.Reset();
  lyric_clock.Reset();
  camera_timer.Reset();
  camera_step = 0.f;
  actor_clock.Reset(true);
  sampled = ActorClock::kUnseen;
  if (actors)
    actors->ResetPhysics();
  reset_meter = true;
  // 向前跳转同样会越过拍照指令。清空连续提交标志，避免把所有历史照片
  // 用跳转后的同一姿态拍一次。下次主画面从首条指令按时间顺序重建。
  last_frame = -1e10;
  was_monitor = false;
  settle_movie = true;
  settle_stage = true;
}

void Show::Tick(Scores& scores) {
  if (finished || audio->Paused())
    return;
  double t = audio->Time();
  if (game)
    AdvanceRhythm(t);
  else if (auto stop = playback.navigation.Poll(t)) {
    if (stop->pause)
      Pause(true);
    Seek(stop->time);
    return;
  }
  if ((game && game->failed) || t >= Duration() - .00001) {
    if (!game) {
      // 先冻结设备，防止终场操作页背后继续播放原始 OGG 的尾音。
      // 歌单和命令行直达仍自动离场。交互单曲等待玩家选择重开或返回。
      audio->Pause(true);
      finished = true;
      leave = request.playlist || opts.mode != Mode::kLibrary;
      movie_choice = 0;
      movie_result_since = -1.;
      return;
    }
    SettleRhythm(scores);
  }
}

void Show::SettleRhythm(Scores& scores) {
  audio->Pause(true);
  if (hit)
    hit->Stop();
  game->Finish();
  finished = true;
  if (opts.check || request.mode != Mode::kRhythm || request.song.tutorial)
    return;

  // 成绩与经验共享一次落盘。奖励页重绘、切换界面和回看均使用该次提交的快照。
  const auto update = scores.Submit(request.song.id, request.level, *game,
                                    request.rhythm_display.modifier);
  new_best = update.new_score;
  if (!hud)
    return;
  const auto& rank = update.rank;
  hud->SetRank(rank);
  if (hit && rank.Earned() > 0) {
    hit->PrepareRank(rank.after.level > rank.before.level, rank.after.maxed,
                     opts.prefs ? opts.prefs->sfx_volume : 1.f,
                     opts.prefs ? opts.prefs->music_volume : 1.f);
  }
}

}  // namespace anydiva::player
