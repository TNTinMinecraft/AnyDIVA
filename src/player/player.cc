#include "player/player.h"

#ifdef __ANDROID__
#include <android/log.h>

#include <imgui_internal.h>
#endif

#include <chrono>
#include <future>
#include <iostream>
#include <utility>
#include <vector>

#include "app/input.h"
#include "app/touch_pad.h"
#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "media/audio_output.h"
#include "media/hitsound.h"
#include "pipeline/pipeline.h"
#include "platform/native_window.h"
#include "platform/window_input.h"
#include "player/branch.h"
#include "player/capture.h"
#include "player/checks.h"
#include "player/library_reload.h"
#include "player/playback_pacer.h"
#include "player/scene_upload.h"
#include "player/show.h"
#include "player/show_load.h"

namespace anydiva {
namespace {
using player::Show;

// 宿主持有 Renderer。曲库和演出都必须在对应窗口的 GPU 资源释放前销毁。
class Session {
  Options opts_;
  Renderer& renderer_;
  PlayerExit exit_ = PlayerExit::kQuit;
  Input input_;
  TouchPad touch_;
  bool using_controller_{};
  player::LibraryHost catalog_;
  player::FrameCapture captures_;
  player::PlaybackPacer pacer_;
  bool mv_dashboard_{};  // 同一次会话切歌时延续开关，每首歌独立统计。
  std::unique_ptr<Show> show_;
  player::BranchSwitch branch_;

  // 主线程拥有请求和进度，工作线程只返回完整的 CPU 演出对象。
  std::shared_ptr<ShowLoad> load_info_;
  std::future<std::unique_ptr<player::PreparedShow>> loading_;
  std::unique_ptr<player::PreparedShow> uploading_;
  uint64_t load_sequence_{};
  bool paused_on_load_{};
  // 录屏中同一会话连续载入保留同一张图。原版选择规则未确认，按每次启动选取。
  const int loading_background_ = static_cast<int>(SDL_GetTicksNS() % 5);
  bool loading_fallback_{};

  // 切换 DSC 分支时等新演出就绪后再跳回旧时刻，正常选曲没有这一状态。
  struct Resume {
    double time;
    bool paused;
  };

  std::optional<Resume> resume_;

 public:
  // 用户的渲染选项优先于配置文件，输入绑定交由 Input 做冲突检查。
  Session(Rom source, const Options& options, Renderer& renderer)
      : opts_(options),
        renderer_(renderer),
        catalog_(std::move(source), opts_),
        captures_(opts_) {
    // 主线程只查询一次设备能力。后续换装、分支和切场沿用这份会话快照。
    opts_.stage_formats = Texture::NativeStageFormats();
    if (opts_.aa >= 0)
      renderer_.Graphics().Settings().aa = opts_.aa;
    if (opts_.scale >= 0)
      renderer_.Graphics().Settings().scale = opts_.scale;
    renderer_.Graphics().Settings().mm_scatter = opts_.mm_sss;
    if (opts_.meter_hz >= 0)
      renderer_.Graphics().Settings().meter_hz = opts_.meter_hz;
    renderer_.ConfigurePipeline(opts_.omit, opts_.buffers, opts_.inspect_fx);
    BindMenu();
    if (opts_.prefs) {
      if (!opts_.check) {
        auto& system = opts_.prefs->system;
        renderer_.Graphics().Settings().quality = system.quality;
        if (!opts_.fullscreen && !opts_.explicit_resolution &&
            system.window.display >= 0 &&
            !renderer_.ChangeWindow(system.window))
          catalog_->menu.error = "显示设备或分辨率已不可用，已恢复当前窗口";
      }
      InputMapping mapping{};
      for (size_t i = 0; i < mapping.keys.size(); ++i)
        mapping.keys[i] = SDL_Keycode(opts_.prefs->keys[i]);
      mapping.buttons = opts_.prefs->buttons;
      input_.SetMapping(mapping);
    }
    if (opts_.fullscreen) {
      renderer_.ToggleFullscreen();
      if (renderer_.CurrentWindow().mode != 1)
        throw std::runtime_error("Cannot enter desktop fullscreen");
    }
  }

  // 窗口检查使用和正式播放相同的资源及渲染器，不进入持久化设置的路径。
  PlayerExit Loop() {
#ifndef __ANDROID__
    if (opts_.action == "--check-reload") {
      player::TestReload(catalog_, opts_, renderer_);
      return exit_;
    }
    if (opts_.action == "--check-branch") {
      player::TestBranch(catalog_->rom, opts_, renderer_, catalog_->scores);
      return exit_;
    }
    if (opts_.action == "--check-live") {
      player::TestLive(catalog_->rom, opts_, renderer_, catalog_->menu,
                       catalog_->scores, input_);
      return exit_;
    }
    if (opts_.action == "--check-controls") {
      player::TestControls(catalog_->rom, opts_, renderer_, catalog_->menu,
                           catalog_->scores);
      return exit_;
    }
    if (opts_.action == "--check-fullscreen-menu") {
      player::TestFullscreenMenu(renderer_, catalog_->menu);
      return exit_;
    }
    if (opts_.action == "--check-menu" || opts_.action == "--check-flow") {
      player::TestMenuFlow(catalog_->rom, opts_, renderer_, catalog_->menu,
                           catalog_->scores, opts_.action == "--check-flow");
      return exit_;
    }
#endif
    if (opts_.prefs && !opts_.prefs->error.empty())
      catalog_->menu.error = "设置文件已保留  " + opts_.prefs->error;
    if (opts_.check && !catalog_->menu.error.empty())
      throw std::runtime_error(catalog_->menu.error);

    bool completed = false;
    while (!catalog_->menu.quit) {
      // 分阶段物理每次主画面派发积分一步。先按原版 60 Hz 上限等待，再采样
      // 输入和媒体时钟，避免高刷屏多发物理步。离线、载入和暂停各有独立时钟。
      const bool paced = Playing();
      if (paced) {
        pacer_.Wait();
#ifdef ANYDIVA_METAL_PRESENT
        if (captures_.Pace(renderer_.IsFullscreen())) {
          // 仍从真正开始取样的时刻算下一拍，不追补短帧。
          pacer_.Reset();
          pacer_.Wait();
        }
#endif
      } else {
        pacer_.Reset();
#ifdef ANYDIVA_METAL_PRESENT
        captures_.StopPacing();
#endif
      }
      Events();
      if (catalog_->menu.quit)
        break;
      Update();
      if (opts_.trace_sync && show_ && show_->finished) {
        captures_.FinishSync(*show_);
        completed = true;
        break;
      }
      if (!renderer_.begin()) {
        pacer_.Reset();
        captures_.BreakInterval();
        if (opts_.Tracing() && show_)
          throw std::runtime_error("Live trace lost drawable window");
        SDL_Delay(50);
        continue;
      }
      if (Frame(paced)) {
        completed = true;
        break;
      }
#ifdef __ANDROID__
      const bool keyboard = ImGui::GetIO().WantTextInput;
      if (keyboard != editing_) {
        editing_ = keyboard;
        if (keyboard)
          SDL_StartTextInput(renderer_.Window());
        else
          SDL_StopTextInput(renderer_.Window());
      }
#endif
      if (opts_.backend == "noop")
        SDL_Delay(8);
    }
    if (IsLoading()) {
      load_info_->Cancel();
      if (loading_.valid())
        loading_.wait();
      uploading_.reset();
    }
    // 备用分支构造时仍可能读取音量偏好。退出前与正常切歌一样先取消并回收任务，再写共享设置。
    branch_.Reset();
    if (show_)
      KeepPlaybackSettings();
    if (opts_.Tracing() && !completed)
      throw std::runtime_error("Live trace was interrupted");
    Save();
    return exit_;
  }

 private:
  // 回调捕获会话而非旧菜单。每次成功提交挂载后重新绑定。
  void BindMenu() {
    catalog_->menu.SetSaveHandler([this] { return Save(true); });
    catalog_->menu.SetAssignmentHandler(
        [this](bool chords) { input_.Open(chords); });
  }

  // 菜单确认后先切换内存视图，确认成功才显式保存配置。
  bool UpdateLibrary() {
    using Result = player::LibraryHost::Result;
    const auto result = catalog_.Update();
    if (result == Result::kCommitted) {
      renderer_.Graphics().Settings().quality.percent =
          catalog_->menu.RenderPercent();
      if (opts_.assets_loaded)
        opts_.assets_loaded(catalog_->rom);
      BindMenu();
      DropPlayInput();
      input_.SetArcadeController(catalog_->menu.ArcadeController(),
                                 catalog_->rom.root);
      Save(true);
    } else if (result == Result::kFailed) {
      std::cerr << catalog_->menu.error << '\n';
    }
    return result != Result::kIdle;
  }

  // 仅正常演出使用实时帧率上限。离线时钟、加载和时间轴手动拖动独立推进。
  bool Playing() const {
    return show_ && !opts_.check && !IsLoading() && !show_->finished &&
           !show_->dragging_time && !show_->audio->Paused();
  }

  // CPU 读取、显存上传和首帧提交都属于载入，只有完成移交后才允许操作演出。
  bool IsLoading() const noexcept {
    return loading_.valid() || bool(uploading_);
  }

  // 保存时只读取主线程持有的配置，离线抽帧和回归测试不得覆盖用户设置。
  bool Save(bool explicit_save = false) {
    if (!opts_.prefs || opts_.check || catalog_->menu.PreviewingOptions())
      return false;
    auto& prefs = *opts_.prefs;
    catalog_->menu.StorePreferences();
    prefs.aa = renderer_.Graphics().Settings().aa;
    prefs.scale = renderer_.Graphics().Settings().scale;
    prefs.msaa = renderer_.CurrentMsaa();
    const auto& mapping = input_.Mapping();
    for (size_t i = 0; i < mapping.keys.size(); ++i)
      prefs.keys[i] = int(mapping.keys[i]);
    prefs.buttons = mapping.buttons;
    // 后台构建演出会读取内存里的音量和键位。自动保存只控制文件写入。
    if (!explicit_save && !catalog_->menu.AutoSave())
      return false;
    if (!prefs.Save(opts_.DataDirectory() / "preferences.json")) {
      catalog_->menu.error = "设置未保存  " + prefs.error;
      std::cerr << catalog_->menu.error << '\n';
      return false;
    }
    return true;
  }

  // 失焦或改键时撤销全部延后恢复意图，加载、拖动和试穿结束均不得自行播放。
  void KeepPaused() {
    paused_on_load_ = true;
    if (!show_ || opts_.check)
      return;
    show_->live.KeepPaused();
    show_->resume_after_drag = false;
    if (!show_->audio->Paused())
      show_->Pause(true);
  }

  // 清除上一局的实体来源。正常暂停只冻结时钟，同一局切换演出分支也保留当前持键。
  void DropPlayInput() {
    CancelTouch();
    std::vector<SDL_KeyboardEvent> ignored;
    input_.ReleaseAll(ignored);
    if (show_)
      show_->reset_input = false;
  }

  bool TouchPlay() const {
    return opts_.touch_scale > 0 && !opts_.check && !opts_.trace_sync &&
           !IsLoading() && !input_.BlocksPlayback() && show_ &&
           !(show_->show_panels && (show_->debug || show_->pipeline)) &&
           player::LiveContext(show_.get(), catalog_->menu) ==
               InputContext::kPlaying;
  }

  // 暂停页会接管手指的抬起事件。移除虚拟来源，不能同时松开仍按住的实体手柄。
  void CancelTouch() {
    if (!touch_.Active())
      return;
    touch_.Clear();
    SDL_Event removed{};
    removed.type = SDL_EVENT_GAMEPAD_REMOVED;
    removed.gdevice.which = Input::kTouchPadID;
    removed.gdevice.timestamp = SDL_GetTicksNS();
    input_.Process(removed, player::LiveContext(show_.get(), catalog_->menu));
  }

  void RouteInput(const SDL_Event& event) {
    for (const auto& key : input_.Process(
             event, player::LiveContext(show_.get(), catalog_->menu)))
      Dispatch(key);
    if (show_ && show_->reset_input)
      DropPlayInput();
    if (input_.ArcadeTouch() && show_ && show_->hit && show_->hud &&
        show_->hud->hit_sounds)
      show_->hit->Tap(HitCue::kTouch);
    if (input_.Opened())
      KeepPaused();
    if (touch_.Active() && !TouchPlay())
      CancelTouch();
  }

#ifdef __ANDROID__
  bool editing_{};
#endif
  // SDL 原事件先交给 ImGui，再按当前菜单或演出上下文映射为标准按键。
  void Events() {
    // 上一轮 ImGui 可能已经排队一首歌。即使同一批事件中又获得焦点，也保留这次失焦。
    // 一旦进入载入阶段，锁存状态跨帧保留，直到首帧交接或取消。
    if (!IsLoading())
      paused_on_load_ = false;
    if (show_ && show_->reset_input)
      DropPlayInput();
    if (touch_.Active() && !TouchPlay())
      CancelTouch();
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
#ifdef __ANDROID__
      // SDL3 的应用生命周期通知只传给事件监听器。队列里收到的是窗口事件。
      if (event.type == SDL_EVENT_WINDOW_MINIMIZED ||
          event.type == SDL_EVENT_QUIT ||
          (event.type == SDL_EVENT_USER && event.user.code)) {
        if (event.type == SDL_EVENT_WINDOW_MINIMIZED)
          exit_ = PlayerExit::kBackground;
        if (event.type == SDL_EVENT_USER)
          exit_ = PlayerExit::kDirectory;
        KeepPaused();
        catalog_->menu.quit = true;
        return;
      }
      if ((event.type == SDL_EVENT_KEY_DOWN ||
           event.type == SDL_EVENT_KEY_UP) &&
          event.key.key == SDLK_AC_BACK) {
        event.key.key = SDLK_ESCAPE;
        event.key.scancode = SDL_SCANCODE_ESCAPE;
        if (editing_) {
          ImGui::ClearActiveID();
          SDL_StopTextInput(renderer_.Window());
          continue;
        }
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) &&
            !ImGui::GetTopMostPopupModal()) {
          ImGui::ClosePopupToLevel(0, true);
          continue;
        }
      }
#endif
      // SDL 会先投递第一指模拟的鼠标按下。演奏时只收多指事件，保留松键以结束上页的点击。
      const bool pad = TouchPlay();
      if (pad && ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
                   event.button.which == SDL_TOUCH_MOUSEID) ||
                  (event.type == SDL_EVENT_MOUSE_MOTION &&
                   event.motion.which == SDL_TOUCH_MOUSEID)))
        continue;
      if (!opts_.trace_sync)
        platform::ProcessUiEvent(event);
      if (event.type == SDL_EVENT_QUIT) {
        if (IsLoading())
          load_info_->Cancel();
        if (IsLoading() || show_ || catalog_.Pending()) {
          catalog_->menu.quit = true;
          return;
        }
        catalog_->menu.Close();
      }
      if (event.type == SDL_EVENT_AUDIO_DEVICE_REMOVED &&
          !event.adevice.recording) {
        catalog_->menu.AudioRemoved(event.adevice.which);
        if (auto* current = uploading_ ? uploading_->show.get() : show_.get()) {
          if (current->audio->DeviceRemoved(event.adevice.which))
            current->Warn("音频设备已断开，继续静音播放");
          if (current->hit)
            current->hit->DeviceRemoved(event.adevice.which);
        }
      }
      if (event.type == SDL_EVENT_AUDIO_DEVICE_ADDED &&
          !event.adevice.recording && !show_ && !IsLoading())
        catalog_->menu.AudioAdded();
      // 整曲诊断只接受退出和设备事件，切换到其他应用不应暂停测量。
      if (opts_.trace_sync) {
        if ((event.type == SDL_EVENT_KEY_DOWN &&
             event.key.key == SDLK_ESCAPE) ||
            event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
          catalog_->menu.quit = true;
        continue;
      }
      if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        catalog_->menu.PauseGallery();
        KeepPaused();
      }
      input_.SetVibration(catalog_->menu.ControllerVibration());
      input_.SetArcadeController(catalog_->menu.ArcadeController(),
                                 catalog_->rom.root);
      if (pad && (event.type == SDL_EVENT_FINGER_DOWN ||
                  event.type == SDL_EVENT_FINGER_MOTION ||
                  event.type == SDL_EVENT_FINGER_UP ||
                  event.type == SDL_EVENT_FINGER_CANCELED)) {
        if (event.type == SDL_EVENT_FINGER_DOWN &&
            event.tfinger.touchID != SDL_MOUSE_TOUCHID)
          using_controller_ = false;
        for (const auto& control :
             touch_.Process(event.tfinger, ImGui::GetIO().DisplaySize))
          RouteInput(control);
      } else {
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
            (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
             std::abs(int(event.gaxis.value)) > 16000))
          using_controller_ = true;
        RouteInput(event);
      }
    }
#ifdef __ANDROID__
    // SDL3 可合并快速切换的暂停与恢复事件。旧 Surface 即使仍被 bgfx
    // 持有也可能已经失效，交回宿主为新窗口重建渲染会话。
    if ((SDL_GetWindowFlags(renderer_.Window()) & SDL_WINDOW_MINIMIZED) ||
        platform::AndroidSurfaceChanged(renderer_.Window())) {
      KeepPaused();
      catalog_->menu.quit = true;
      exit_ = PlayerExit::kBackground;
      return;
    }
    if (editing_ && !SDL_TextInputActive(renderer_.Window()))
      ImGui::ClearActiveID();
#endif
    // 每轮取走一次边沿，包括菜单与读盘。不能让确认选曲或恢复键落到待判组。
    const auto sample = input_.TakeRhythmInput();
    if (!IsLoading() && show_ &&
        player::LiveContext(show_.get(), catalog_->menu) ==
            InputContext::kPlaying) {
      const bool blocked = input_.Opened() || ImGui::GetIO().WantTextInput;
      show_->QueueRhythm(blocked ? RhythmInput{} : sample);
      if (!blocked && sample.touch_pulse && opts_.touch_feedback &&
          catalog_->menu.TouchVibration())
        opts_.touch_feedback();
    }
  }

  // 全屏和截图适用于任意页面。准备资源期间只允许取消，不把按键传回选曲。
  void Dispatch(const SDL_KeyboardEvent& event) {
    const bool press = event.type == SDL_EVENT_KEY_DOWN;
    const auto key = event.key;
    if (event.repeat &&
        (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE ||
         key == SDLK_SPACE || (key >= SDLK_F1 && key <= SDLK_F12)))
      return;
    if (!show_ && event.repeat &&
        (key == SDLK_A || key == SDLK_DELETE || key == SDLK_P))
      return;
    if (press && key == SDLK_F11 && !catalog_->menu.PreviewingOptions())
      renderer_.ToggleFullscreen();
    else if (press && key == SDLK_F8)
      captures_.Request();
    else if (IsLoading()) {
      if (press && key == SDLK_ESCAPE)
        load_info_->Cancel();
    } else if (show_)
      show_->LiveEvent(event, renderer_, catalog_->menu);
    else if (press && key == SDLK_F6 && (event.mod & SDL_KMOD_SHIFT))
      renderer_.CycleMsaa();
    else if (press)
      catalog_->menu.Key(key, event.mod & SDL_KMOD_CTRL);
  }

  // 单曲校准只属于当前 PV。观看 MV 不应覆盖演奏辅助与单曲值。
  void KeepPlaybackSettings() {
    if (!show_->game)
      mv_dashboard_ = show_->playback.show_dashboard;
    const auto branch = show_->request.playlist
                            ? std::nullopt
                            : std::optional{show_->timeline.branch};
    catalog_->menu.ApplyPlayback(show_->toon, branch, show_->offset);
    if (show_->game && show_->hud)
      catalog_->menu.ApplyRhythm(show_->request.song.id,
                                 show_->hud->song_offset, show_->hud->assist);
  }

  // 完成结算或分支切换。先销毁旧舞台以释放显存，再请求下一首或重载同一首。
  std::optional<Request> LeaveShow() {
#ifdef __ANDROID__
    __android_log_print(
        ANDROID_LOG_INFO, "AnyDIVA", "PV%d -> menu, time=%.3fs audible=%d",
        show_->request.song.id, show_->audio->Time(), show_->audio->Audible());
#endif
    const bool next = show_->request.playlist && show_->finished;
    std::optional<Request> reload;
    if (!show_->leave && show_->branch_request) {
      reload = show_->request;
      reload->branch = show_->branch_request;
      reload->toon = show_->toon;
      resume_ = Resume{show_->audio->Time(), show_->audio->Paused()};
      reload->start = resume_->time;
    }
    KeepPlaybackSettings();
    if (load_info_)
      load_info_->Log(reload ? "branch" : "return");
    branch_.Reset();
    DropPlayInput();
    show_.reset();
    if (!reload) {
      catalog_->menu.ResumeMenu();
      if (next)
        catalog_->menu.Next();
    }
    Save();
    return reload;
  }

  // 一次仅允许一个载入任务。请求和输入补偿取快照，避免工作线程引用菜单状态。
  void BeginLoad(Request request) {
    DropPlayInput();
    Save();
    request.song_offset = catalog_->menu.SongOffset(request.song.id);
    if (opts_.replay_misses)
      request.no_fail = true;
    if (opts_.check && !opts_.samples.empty())
      request.start = opts_.samples.front();
    // 确认选曲后可能在同一轮事件中失焦，载入期间即使重新获得焦点也留给用户手动继续。
    paused_on_load_ = paused_on_load_ || input_.BlocksPlayback() ||
                      (resume_ && resume_->paused);
    load_info_ = std::make_shared<ShowLoad>(++load_sequence_, request, opts_);
    loading_fallback_ = false;
    loading_ = std::async(
        std::launch::async, [this, req = std::move(request),
                             offset = catalog_->menu.PlaybackOffset(),
                             progress = load_info_]() mutable {
          auto next = std::make_unique<Show>(std::move(req), catalog_->rom,
                                             opts_, offset, progress.get());
          return std::make_unique<player::PreparedShow>(std::move(next),
                                                        progress);
        });
  }

  // 资源阶段和首次绘制共用一条失败路径。失败的候选演出始终在暂停状态下释放。
  void DiscardLoad(const std::exception& error) {
    if (load_info_->cancelled)
      load_info_->Log("cancelled");
    else {
      load_info_->Log("failed", error.what());
      catalog_->menu.error = "PV" + std::to_string(load_info_->pv) + "  " +
                             ShowLoad::kNames[load_info_->phase.load()] + "  " +
                             error.what();
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s",
                   catalog_->menu.error.c_str());
    }
    uploading_.reset();
    resume_.reset();
    load_info_.reset();
    catalog_->menu.ResumeMenu();
  }

  // 所有可见资源交给 PreparedShow 后，冻结时钟，等待 Renderer::begin 成功。
  void FinishLoad() {
    try {
      if (loading_.valid()) {
        uploading_ = loading_.get();
        // 新曲继承上次离场的开关。重播复用当前 Show，保留本曲刚修改的值。
        if (!uploading_->show->game)
          uploading_->show->playback.show_dashboard = mv_dashboard_;
      }
      if (load_info_->cancelled)
        throw LoadCancelled{};
      if (load_info_->phase >= ShowLoad::kFirstFrame)
        return;
      using Output = player::PreparedShow::Output;
      const auto output =
          opts_.check ? Output::kBuffered : Output::kInteractive;
      while (!uploading_->Advance(std::chrono::milliseconds(3), output)) {
        if (!opts_.check)
          return;
      }
      if (resume_) {
        uploading_->show->Seek(resume_->time);
        uploading_->show->debug = true;
        resume_.reset();
      }
      // 离线抽帧在 FrameCapture 中独立预热，绝不计入加载遮罩或消耗第一份样本。
      if (opts_.check) {
        show_ = std::move(uploading_->show);
        uploading_.reset();
      }
    } catch (const std::exception& error) {
      if (opts_.check || opts_.Tracing())
        throw;
      DiscardLoad(error);
    }
  }

  // 预热期间始终覆盖加载页。完成后再处理一次事件，窗口可绘制时才移交时钟。
  // 返回 true 表示本次帧已经在此结束，主循环不要二次调用 renderer.end()。
  bool OpeningFrame() {
    try {
      if (!uploading_->CanStart()) {
        uploading_->SubmitOpening(renderer_, [this] { DrawLoading(); });
        return true;
      }
      show_ =
          uploading_->TakeOpening(paused_on_load_ || input_.BlocksPlayback());
      uploading_.reset();
#ifdef __ANDROID__
      const char* driver = SDL_GetCurrentAudioDriver();
      __android_log_print(ANDROID_LOG_INFO, "AnyDIVA",
                          "PV%d started, audio=%s %d Hz audible=%d paused=%d",
                          show_->request.song.id, driver ? driver : "none",
                          show_->audio->SampleRate(), show_->audio->Audible(),
                          show_->audio->Paused());
#endif
      return false;
    } catch (const std::exception& error) {
      renderer_.LoadingBackground();
      DiscardLoad(error);
      renderer_.end();
      if (opts_.Tracing())
        throw;
      return true;
    }
  }

  // 重试复用当前演员和音轨。成功分支需要先恢复普通场景，再预热真实开场。
  void BeginRetry() {
    DropPlayInput();
    if (show_->game && show_->request.auto_branch &&
        show_->timeline.branch == 2) {
      branch_.Update(show_, catalog_->rom, false);
      if (show_->timeline.branch != 1) {
        // 临时换人后旧分支可能已经失效，此时从原始资源重新装配。
        Request request = show_->request;
        request.branch = 1;
        request.start = show_->game->PracticeStart();
        request.toon = show_->toon;
        KeepPlaybackSettings();
        branch_.Reset();
        show_.reset();
        BeginLoad(std::move(request));
        return;
      }
    }
    branch_.Reset();
    paused_on_load_ = paused_on_load_ || input_.BlocksPlayback();
    load_info_ =
        std::make_shared<ShowLoad>(++load_sequence_, show_->request, opts_);
    loading_fallback_ = false;
    uploading_ =
        std::make_unique<player::PreparedShow>(std::move(show_), load_info_);
  }

  // 每帧只推进一次时钟。交互模式轮询异步任务，离线检查直接等待以固定首帧。
  void Update() {
    std::optional<Request> request;
    if (show_ && !opts_.check) {
      if (show_->restart_pending) {
        BeginRetry();
        return;  // 先提交完整的载入画面，下一轮再处理被逐出的舞台。
      }
      if (!show_->leave) {
        const bool finished = show_->finished;
        show_->Tick(catalog_->scores);
        // 仅在普通演奏进入结果页的那一帧入账。退出、重试、练习和离线检查均不重复扣发。
        if (!finished && show_->finished && show_->game && show_->hud &&
            show_->request.mode == Mode::kRhythm &&
            !show_->request.song.tutorial) {
          const int before = catalog_->menu.CustomVp();
          const auto award =
              catalog_->scores.VpAward(show_->request.level, *show_->game);
          if (!award)
            show_->Warn("未找到相应的 VP 奖励配置");
          catalog_->menu.AddCustomVp(award.value_or(0));
          const int total = catalog_->menu.CustomVp();
          show_->hud->SetVpResult(award.value_or(0), total);
          if (total != before)
            Save();
        }
      }
      if (opts_.trace_sync && show_->finished)
        return;  // 保留自然结束的演出，写出最后一个实际提交帧。
      if (opts_.Tracing() && (show_->leave || show_->branch_request))
        throw std::runtime_error("Live trace stopped before requested count");
      if (show_->leave || show_->branch_request)
        request = LeaveShow();
      else
        branch_.Update(show_, catalog_->rom,
                       catalog_->menu.Casting() || show_->live.Pending());
    }
    if (!show_ && !IsLoading()) {
      if (!request && UpdateLibrary())
        return;
      if (!request)
        request = catalog_->menu.Take();
      if (request)
        BeginLoad(std::move(*request));
    }
    if (IsLoading() && (uploading_ || opts_.check ||
                        loading_.wait_for(std::chrono::milliseconds(0)) ==
                            std::future_status::ready))
      FinishLoad();
  }

  // Renderer::begin 成功后恰好提交一帧，抽帧与实时播放共用相同的场景绘制。
  bool Frame(bool paced) {
    double time = 0;
    if (uploading_ && load_info_->phase >= ShowLoad::kFirstFrame &&
        OpeningFrame())
      return false;
    if (IsLoading()) {
      DrawLoading();
    } else if (show_) {
      // 同一轮可能刚交接首帧或收到继续事件。此时不阻塞，但必须从这里
      // 设定下一拍期限，否则紧接着会多发一次只有数毫秒的分阶段积分。
      const bool starting = !paced && Playing();
      if (starting)
        pacer_.Wait();
      time = captures_.Time(*show_, starting);
      try {
        show_->LiveFrame(renderer_, catalog_->scores, time, catalog_->menu,
                         catalog_->rom);
      } catch (const std::exception& ex) {
        if (opts_.check || opts_.Tracing())
          throw;
        catalog_->menu.error = ex.what();
        show_->leave = true;
      }
    } else {
      catalog_->menu.Draw(renderer_);
    }
    if (TouchPlay() &&
        (!using_controller_ || !input_.HasController() || touch_.Active()))
      touch_.Draw(ImGui::GetIO().DisplaySize, show_->hud->rhythm_icons);
    input_.Draw();
#ifdef __ANDROID__
    auto& io = ImGui::GetIO();
    if (io.MouseSource == ImGuiMouseSource_TouchScreen &&
        ImGui::IsMouseReleased(0))
      io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
#endif
    const int pv = opts_.pv ? opts_.pv : catalog_->rom.songs.front().id;
    return captures_.Submit(renderer_, show_.get(), pv, time);
  }

  // 绘制原始 ROM 载入动画，不读取后台任务的数据，也不推动演出时钟。
  void DrawLoading() {
    if (DrawLoadingArtwork(renderer_))
      return;
    // 资源缺失时保留不透明底色，不回到可操作的曲库，也不暴露预热中的舞台。
    renderer_.LoadingBackground();
  }

  /// 在当前 bgfx 帧提交 ROM 的 loading_bg、now_loading、封面和署名。
  /// 返回 false 表示原始资源不可用，调用方仍需遮住舞台。
  bool DrawLoadingArtwork(Renderer& renderer) {
    if (loading_fallback_ || !load_info_)
      return false;
    try {
      if (catalog_->menu.DrawLoading(renderer, load_info_->pv,
                                     loading_background_,
                                     load_info_->Elapsed()))
        return true;
    } catch (const std::exception& ex) {
      load_info_->Log("loading-art", ex.what());
    }
    loading_fallback_ = true;
    return false;
  }
};
}  // namespace

PlayerExit RunPlayer(Rom rom, const Options& opts, Renderer& renderer) {
  // 在歌曲、试听或分支加载任务开始前由主线程初始化音频子系统。
  if (opts.NeedsAudioOutput())
    EnsureAudioOutput();
  return Session(std::move(rom), opts, renderer).Loop();
}

int Run(Rom rom, const Options& opts) {
  Renderer renderer(
      opts.backend, opts.check && opts.action != "--check-fullscreen-menu",
      opts.font, opts.msaa, opts.width, opts.height, opts.test_scale);
  RunPlayer(std::move(rom), opts, renderer);
  return 0;
}
}  // namespace anydiva
