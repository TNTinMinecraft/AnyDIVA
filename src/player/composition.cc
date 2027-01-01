#include <algorithm>
#include <chrono>
#include <iostream>
#include <optional>
#include <utility>

#include "effects/scene_fx.h"
#include "gameplay/hud.h"
#include "pipeline/pipeline.h"
#include "player/scene_upload.h"
#include "player/show.h"
#include "scene/stages.h"
#include "scene/view_camera.h"
#include "sprites/titles.h"

namespace anydiva::player {
namespace {
/// 记录相邻提交步骤的 CPU 墙钟耗时。每次取景使用独立计时器，累加到同一显示帧。
struct PhaseTimer {
  using Clock = std::chrono::steady_clock;
  Clock::time_point last{Clock::now()};

  /// 把上一个阶段起点至现在的毫秒数加入本帧统计，并开始下一段。
  void AddTo(float& milliseconds) {
    const auto now = Clock::now();
    milliseconds +=
        std::chrono::duration<float, std::milli>(now - last).count();
    last = now;
  }
};
}  // namespace

void Show::InvalidateCast() noexcept {
  actor_clock.Reset(true);
  camera_angles.Reset();
  sampled = ActorClock::kUnseen;
  reset_meter = true;
  last_frame = -1e10;
}

// 同一批历史照片复用独立 CPU 与 GPU 资源。最后一张提交后先释放几何，再回收演员线程。
struct Show::PhotoActors {
  std::unique_ptr<Actors> cast;
  std::unique_ptr<Geometry> meshes;
  EditCameraClock clock;
  double sampled = ActorClock::kUnseen;
};

bool Show::DrawScene(Renderer& r, double t, bool capture, PhotoActors* photo) {
  PhaseTimer timer;
  StageFrame* stage = nullptr;
  // 精灵场保留已缓存的舞台，停止提交其几何、镜面及监视器取景。
  if (stages && playback.draw_stage && params->StageVisible(t)) {
    // 主画面确认跳转时先取得目标舞台。录制取景、连续拖动不得消耗这次定位。
    const bool commit =
        !capture && !dragging_time && std::exchange(settle_stage, false);
    stage = stages->Sample(t, opts.check || capture || commit);
    if (!stage && commit && !opts.check && !stages->error.empty())
      stage =
          stages->Sample(t, false);  // 读取失败仍沿用上个可见舞台，并保留报错。
    // 顺播赶上异步预取时可能短暂复用上一场。新场就绪后需重新测光，即使当前时钟已暂停。
    if (!capture && stage && stage->sampled_at != t && stages->error.empty())
      reset_meter = true;
  }
  timer.AddTo(playback.costs.stage);
  if (stage && !stage->gpu) {
    for (auto& message : stage->scene.warnings)
      std::cerr << stages->name << "  " << message << '\n';
    FinishStageUpload(*stage);
  }
  // 取景可能临时跳到历史时刻。只有主画面以当前曲目时钟发起下个舞台预取。
  if (stage && !capture && !dragging_time && stage->sampled_at == t)
    PrepareNextStage(*this, t);
  timer.AddTo(playback.costs.upload);
  auto& options = r.Graphics().Settings();
  const bool draw_actors =
      actors && (options.characters || (options.props && actors->Props()));
  const bool need_actors =
      draw_actors ||
      (actors && (timeline.camera_follows || camera_angles.Enabled()));
  // 定位时的补拍可能早于当前时刻数十秒。独立演员只在这一批补拍期间存在，
  // 避免让主求解器在实时步与固定步间切换，也避免把未来姿态写进历史照片。
  Actors* cast = actors.get();
  Geometry* meshes = geometry.get();
  const EditCameraClock* camera = &camera_clock;
  bool pose = false;
  if (photo) {
    photo->clock.Position(timeline, t);
    camera = &photo->clock;
    if (need_actors) {
      if (!photo->cast)
        photo->cast = std::make_unique<Actors>(source_rom, request.song,
                                               timeline, request.cast);
      cast = photo->cast.get();
      if (photo->sampled != t) {
        // 不相邻的照片没有连续呈现历史，不能沿用前一张的镜头挂点和道具相位。
        if (photo->meshes)
          cast->ResetPhysics();
        cast->Sample(t, &timeline, 0.f, camera);
        if (!photo->meshes)
          photo->meshes = std::make_unique<Geometry>(cast->scene, true);
        pose = true;
        photo->sampled = t;
        photo_pose_time = t;
        ++photo_pose_steps;
      }
      meshes = photo->meshes.get();
    }
  } else if (need_actors && sampled != actor_clock.Time()) {
    // 同拍的监视器和主画面只推进一次，M 仅由主时钟提供。
    pose_ratio =
        actor_clock.AdvancePose(sampled, [this](double at, float step) {
          actors->AdvanceRigs(at, step);
          ++pose_steps;
        });
    ++pose_steps;
    actors->Sample(actor_clock.Time(), &timeline, pose_ratio, camera,
                   &alpha_clock);
    sampled = actor_clock.Time();
    if (!geometry)
      geometry = std::make_unique<Geometry>(actors->scene, true);
    meshes = geometry.get();
    pose = true;
  }
  timer.AddTo(playback.costs.actor);
  if (stage || (actors && draw_actors)) {
    auto name = stages ? stages->name : std::string{};
    auto lighting = params->Sample(name, t, toon, options.Skin(toon),
                                   options.alternate_lighting,
                                   photo ? nullptr : &post_clock);
    const auto view =
        ResolveCamera(timeline, cameras, t, fixed, camera,
                      need_actors ? &cast->scene.camera_targets : nullptr);
    if (need_actors && camera_angles.Enabled()) {
      // 离线补拍不能回写主视口的仰角历史。监视器使用同一时刻时由 Advance 去重。
      auto isolated = camera_angles;
      auto& state = photo ? isolated : camera_angles;
      const bool npr = toon && options.alternate_lighting;
      if (photo || !state.LastTime() || t < *state.LastTime()) {
        state.Reset();
        // 显式定位没有真实派发历史。按脚本 60 Hz 重放轻量根通道，不预演第二份物理。
        // 演员开关可跨舞台保留，不能只回看当前镜头或当前场次。
        const double start = -timeline.music_start;
        for (int frame = 0; frame < 2160000; ++frame) {
          const double at = start + frame / 60.;
          if (at >= t - 1e-7)
            break;
          state.Advance(at, params->LightRevision(at, npr),
                        ResolveCamera(timeline, cameras, at, fixed),
                        cast->CameraAnchorsAt(at));
        }
      }
      state.Advance(t, params->LightRevision(t, npr), view,
                    cast->CameraAnchors());
      state.Apply(lighting);
      cast->SetColorOverrides(state.Colors(timeline, t), timeline, t);
    }
    r.Scene(view, t, lighting, toon, stage ? &stage->scene : nullptr,
            stage ? stage->gpu.get() : nullptr,
            draw_actors ? &cast->scene : nullptr, meshes, pose, fx.get());
  }
  timer.AddTo(playback.costs.scene);
  return stage != nullptr;
}

void Show::FrameTextures(Renderer& r, double t) {
  r.Graphics().SetCaptureSizes(stages ? stages->CaptureSizes() : FrameSizes{});
  // 连续拖动只作主画面预览，松手后一次性补拍所需历史，避免每个鼠标事件重载阵容。
  if (dragging_time) {
    last_frame = -1e10;
    r.Capture(-1, false, false);
    return;
  }
  const auto& names = request.song.frame_textures;
  if (!playback.draw_monitor || !playback.draw_stage) {
    r.Capture(-1, false, true);
    last_frame = -1e10;
    was_monitor = false;
    return;
  }
  auto& options = r.Graphics().Settings();
  // 画中画也要跟随 SSS 的材质档和投影开关，避免切换后还在显示旧的阴影。
  int mode = int(toon) | (int(fixed) << 1) | (int(options.props) << 2) |
             (int(options.characters) << 3) | (int(options.Skin(toon)) << 4) |
             (int(options.shadow) << 5) | (options.aa << 6) |
             (options.scale << 8) | (r.CurrentMsaa() << 10) |
             (int(options.alternate_lighting) << 13);
  bool reset = last_frame < -1e9 || t < last_frame || capture_mode != mode;
  if (reset) {
    photo_cursor = 0;
    photo_pose_steps = 0;
    photo_pose_time = ActorClock::kUnseen;
  }
  capture_mode = mode;
  r.Capture(-1, false, reset);
  // 实播在主视口读取上一拍照片后再写入，不为 98 重演演员、舞台和粒子。
  // 首次定位或切换画风没有可复用的历史，此时各槽仍按原指令时刻补拍。
  const bool live =
      !reset && (!opts.check || opts.frames || !opts.frame_times.empty());
  PhotoActors history;
  unsigned queued = 0;
  while (photo_cursor < timeline.captures.size() &&
         timeline.captures[photo_cursor].time <= t + .000001) {
    auto cue = timeline.captures[photo_cursor++];
    if (names[cue.slot].empty())
      continue;
    if (live) {
      queued |= 1u << cue.slot;
      continue;
    }
    r.Capture(cue.slot, false, false);
    DrawScene(r, cue.time, true,
              actor_clock.IsCurrent(cue.time) ? nullptr : &history);
  }
  const bool monitor = !names[5].empty() && timeline.AutoCaptureAt(t);
  if (!live && monitor && (reset || !was_monitor || t - last_frame > .35)) {
    r.Capture(5, false, false);
    DrawScene(r, t, true);
  }
  // stage_data +0x38 的实时电视独立于拍照和 FB05。跳转时补一帧，避免复用上一场景。
  // 拖动时不要为经过的每个舞台同步读包，松手后与主画面一起确认定位。
  if (!dragging_time) {
    // 异步切场仍显示旧舞台时，保留它的读面。只有确认新场没有屏幕才传 -1。
    const std::optional<int> screen =
        stages && params->StageVisible(t)
            ? stages->PrepareMonitorAt(t, settle_stage || opts.check)
            : std::optional<int>{-1};
    if (screen && r.Graphics().PrepareStageMonitor(*screen, t, settle_stage))
      DrawScene(r, t, true);
  }
  was_monitor = monitor;
  last_frame = t;
  r.Capture(-1, monitor, false);
  r.Graphics().QueuePhotos(queued);
}

bool Show::DrawMovie(Renderer& r, double t) {
  bool frame = false;
  bool update_only = false;
  const auto previous_layer = movie_layer;
  movie_layer = VideoLayer::kHidden;
  if ((movie || second_movie) && playback.draw_video) {
    const auto [decoder, slot, index] = SelectMovie(t);
    const double time = slot.seconds;
    update_only = slot.update_only;
    try {
      const auto layer = request.song.GetVideoLayer(slot.display);
      if (decoder && layer != VideoLayer::kHidden && time >= 0 &&
          time < decoder->Duration()) {
        // 对齐 MovieStream.Update 的首帧等待。只有同一可见图层已有纹理时才允许异步续播。
        const bool can_reuse =
            uploaded >= 0 && uploaded_slot == index && previous_layer == layer;
        const bool exact =
            opts.check || !can_reuse || (settle_movie && !dragging_time);
        const double cut_delay =
            layer == VideoLayer::kBack ? timeline.MovieCutDelay(t) : 0.;
        if (decoder->Sample(time, exact, cut_delay)) {
          if (index != uploaded_slot || decoder->frame != uploaded) {
            video.Upload(*decoder);
            uploaded = decoder->frame;
            uploaded_slot = index;
          }
          frame = true;
          if (exact)
            settle_movie = false;
        } else if (!exact) {
          // 拖动进度条或顺播跳帧时暂留上帧，松开后按目标时间精确取帧。
          frame = true;
        }
        if (frame)
          movie_layer = layer;
      }
    } catch (const std::exception& e) {
      // 纯视频上传失败没有可替代的舞台。把失败交回载入流程，避免黑屏仍开时钟。
      if (request.song.MusicOnly())
        throw;
      (decoder == movie.get() ? movie : second_movie).reset();
      frame = false;
      movie_layer = VideoLayer::kHidden;
      Warn(e.what());
    }
  }
  // 102(mode=2) 和 68(mode=2) 均允许视频更新，只有后者在本版曲目中确认了屏幕贴图去向。
  if (frame && !update_only && movie_layer != VideoLayer::kFull)
    r.Graphics().StageVideo(video);
  if (movie_layer == VideoLayer::kFull || movie_layer == VideoLayer::kBack)
    r.DrawVideoLayer(video, movie_layer);
  return frame;
}

int Show::PrepareTitles(Renderer& r, double t) {
  int layers = 0;
  if (!playback.draw_aet && titles) {
    titles->ResetPlayback();
    title_time = -999;
  }
  if (playback.draw_aet && titles && titles->Active())
    try {
      const float opacity = params ? params->AetOpacity(t, toon) : 1.f;
      layers = titles->SamplePlayback(t, !opts.cpu_aet, actor_clock.Ratio(t),
                                      opacity);
      if (!opts.cpu_aet)
        r.PrimeAet(back_layer, front_layer, titles->Upcoming());
      playback.costs.aet_draws =
          unsigned(titles->back_draws.size() + titles->front_draws.size());
      playback.costs.cpu_layers =
          unsigned((layers & 1) && titles->back_draws.empty()) +
          unsigned((layers & 2) && titles->front_draws.empty());
      if (t != title_time || opacity != title_opacity) {
        if ((layers & 1) && titles->back_draws.empty())
          back.Update(titles->back);
        if ((layers & 2) && titles->front_draws.empty())
          front.Update(titles->front);
        title_time = t;
        title_opacity = opacity;
      }
      if (layers & 1)
        r.SceneAet(back_layer, titles->back_draws, back, false);
    } catch (const std::exception& e) {
      if (request.song.AnimationOnly())
        throw;
      Warn(e.what());
      titles.reset();
      layers = 0;
    }
  return layers;
}

void Show::DrawForeground(Renderer& r, double t, bool stage, bool frame,
                          int layers, bool opening) {
  const auto& s = request.song;
  auto d = ImGui::GetBackgroundDrawList();
  auto display = ImGui::GetIO().DisplaySize;
  if (movie_layer == VideoLayer::kBack || movie_layer == VideoLayer::kFront) {
    if (!stage && !r.camera.valid)
      r.DrawVideoLayer(video, VideoLayer::kFull);
    else if (movie_layer == VideoLayer::kFront)
      r.DrawVideoLayer(video, VideoLayer::kFront);
  }
  if ((layers & 2) && titles)
    r.SceneAet(front_layer, titles->front_draws, front, true);
  // ImGui 在 ROM 界面之后合成。载入和演奏结算时保留场景背景，
  // 跳过演出叠层，避免停在曲末的淡出遮住成绩和重开菜单。
  if (opening || (game && finished))
    return;
  // 已经装载视频时 102(-1, …) 或 68(0) 可以主动清屏，不能误触缺图标题提示。
  if (!stage && !actors && !frame && !game && !layers && !movie &&
      !second_movie) {
    auto size = ImGui::CalcTextSize(s.title.c_str());
    d->AddText({(display.x - size.x) / 2, display.y * .45f}, 0xffc9e948,
               s.title.c_str());
    std::string sub = warning.empty() ? s.artist : warning;
    d->AddText({(display.x - ImGui::CalcTextSize(sub.c_str()).x) / 2,
                display.y * .52f},
               0xffddd8ce, sub.c_str());
  }
  // 三维场景已在色调映射中应用 SCENE_FADE。纯视频和二维层直接使用脚本颜色。
  const auto fade = [&](uint32_t argb) {
    if (argb >> 24)
      d->AddRectFilled(
          {0, 0}, display,
          (argb & 0xff00ff00) | ((argb & 255) << 16) | ((argb >> 16) & 255));
  };
  if (!r.camera.valid)
    fade(timeline.Fade(t));
  // 终场淡出另走全屏通道，必须覆盖 AET 前景和视频。
  fade(timeline.EndFadeAt(t));
}

bool Show::ComposeScene(Renderer& r, double t, bool opening) {
  playback.costs = {};
  pose_steps = 0;
  pose_ratio = 0.f;
  // 最后一场 AET 的右边界不含 PV_END。若终场淡出仍在继续，冻结最后一帧
  // 场景，仅让淡出时钟前进。离线抽帧仍可直接检查脚本之后的原始资源。
  const double clock = t;
  if (!game && !opts.check && timeline.end_time > 0. && t >= timeline.end_time)
    t = std::max(0., timeline.end_time - 1. / 60.);
  // MAN_CAP 只阻止本轮派发跨入下一条 TIME。隐藏画中画也必须消费这条指令。
  // 单点检查和进度条预览是定位，不让历史照片暂停新的演出位置。
  if (!dragging_time &&
      (!opts.check || opts.frames || !opts.frame_times.empty()))
    t = capture_clock.Advance(timeline.capture_boundaries, t);
  else {
    capture_clock.Reset();
    alpha_clock.Reset();
    post_clock.Reset();
  }
  // 暂停时保留曝光历史。切换阵容或显式跳转时仅在第一帧重新测光。
  if (std::exchange(reset_meter, false))
    r.Graphics().ResetExposure();
  // 提交监视器、演员并行任务之前只锁定一次间隔，避免把后台等待时间重复计入。
  if (measured_step > 0.f)
    actor_clock.BeginMeasured(t, measured_step);
  else if (!opts.frame_times.empty())
    actor_clock.BeginRecorded(t);
  else {
    // 暂停刚生效时仍可能有尚未呈现的尾差。即使卡帧后收到暂停，也应补齐
    // 已播放的这段时间。其后音频游标静止，重复提交不会推进任何粒子。
    actor_clock.Begin(t, !opts.check && !dragging_time,
                      opts.frames ? opts.capture_fps : 0.);
  }
  // 声卡游标微回退或 MV_END 冻结时，先统一时间，防止只有相机和测光
  // 回到旧镜头。明确 Seek 已重置主时钟，仍可落在相邻的较早时刻。
  t = actor_clock.Time();
  alpha_clock.Advance(timeline, t);
  // 纯视频和二维曲目没有三维场景参数，仍应按音频时钟更新字幕和视频。
  if (params)
    params->AdvancePost(post_clock, t);
  // 定位后的首帧没有上次派发记录。只补演当前镜头，其后延续同一积分游标。
  if (!camera_clock.Started())
    camera_clock.Position(timeline, t);
  else
    camera_clock.Advance(timeline, t, camera_step);
  // 27B8A8 的运行参数中普通演奏为 1、鉴赏为 3。关闭字幕仍派发事件，避免重新打开时重计时。
  lyric_clock.Advance(timeline.lyrics, t, game ? 1 : 3);
  if (stages)
    stages->AdvancePlayback(t, measured_step);
  if (fx)
    fx->particles.AdvancePlayback(t, measured_step);
  FrameTextures(r, t);
  PhaseTimer timer;
  const bool frame = DrawMovie(r, t);
  timer.AddTo(playback.costs.video);
  const int layers = PrepareTitles(r, t);
  timer.AddTo(playback.costs.aet);
  const bool stage = DrawScene(r, t, false);
  PhaseTimer foreground_timer;
  DrawForeground(r, clock, stage, frame, layers, opening);
  foreground_timer.AddTo(playback.costs.composite);
  return !opening || OpeningReady(t);
}

bool Show::DrawOpening(Renderer& renderer, double time) {
  const bool ready = ComposeScene(renderer, time, true);
  if (game && hud)
    hud->PrimeOpening(renderer, *game, time, level, toon);
  return ready;
}

void Show::Draw(Renderer& r, const Scores& scores, double t, bool scene_only) {
  if (finished && !game) {
    DrawMovieResult(r);
    return;
  }
  r.Graphics().SetInspectorVisible(!scene_only && show_panels && pipeline);
  ComposeScene(r, t, false);
  if (scene_only)
    return;
  if (game)
    DrawRhythmUi(r, scores, t);
  else
    PlaybackUi(t, r);
  DrawOverlay(r, t);
}

void Show::LiveFrame(Renderer& renderer, const Scores& scores, double t,
                     Library& library, const Rom& rom) {
  const bool editing = library.Casting() || live.Pending();
  Draw(renderer, scores, t, editing);
  if (open_editor != Editor::kClosed)
    live.Open(library,
              std::exchange(open_editor, Editor::kClosed) == Editor::kCostume);
  live.Draw(library, rom);
}

}  // namespace anydiva::player
