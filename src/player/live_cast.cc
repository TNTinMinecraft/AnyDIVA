#include "player/live_cast.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <utility>

#include "actors/props.h"
#include "effects/scene_fx.h"
#include "player/scene_upload.h"
#include "player/show.h"
#include "scene/stages.h"

namespace anydiva::player {

// 只包含后台可构造的对象。丢弃 Prepared 不会从正在绘制的阵容移走任何资源。
struct LiveCast::Prepared {
  std::string cast;
  CameraTrack camera;
  Actors::Change change;
  std::unique_ptr<SceneFx> effects;
  std::unique_ptr<Stages> stages;
  // change 与 stages 均以堆对象保持地址不变，upload 只能借用本候选对象的场景。
  std::unique_ptr<SceneUpload> upload;
  std::unique_ptr<Geometry> gpu;
};

// 任务持有自己的取消标记。future 最先销毁，等待读取线程退出后才销毁标记。
struct LiveCast::Job {
  explicit Job(bool preview_only) : temporary(preview_only) {}

  const bool temporary;
  const std::chrono::steady_clock::time_point started =
      std::chrono::steady_clock::now();
  std::atomic_bool cancelled{};
  std::unique_ptr<Prepared> staged;
  std::future<std::unique_ptr<Prepared>> result;
};

// 试穿时只保留被替换掉的资源。未改动部分由当前演出借用，退出时用 inverse 原位移回。
struct LiveCast::Preview {
  std::unique_ptr<Actors> original;
  std::unique_ptr<Geometry> gpu;
  std::unique_ptr<SceneFx> effects;
  std::unique_ptr<Stages> stages;
  CameraTrack camera;
  std::string cast;
  CastReuse inverse;
};

LiveCast::LiveCast(Show& owner) : show_(owner) {
}

LiveCast::~LiveCast() {
  if (job_) {
    job_->cancelled = true;
    if (job_->result.valid())
      job_->result.wait();
  }
}

void LiveCast::Open(Library& library, bool clothes) {
  if (show_.finished || job_ || library.Casting())
    return;
  if (!show_.actors ||
      !library.OpenLiveCast(show_.request.song, show_.request.cast, clothes)) {
    show_.Announce("本曲没有可替换的 3D 演出角色");
    return;
  }
  preview_requested_ = false;
  resume_after_edit_ = !show_.audio->Paused() || show_.resume_after_drag;
  show_.dragging_time = show_.resume_after_drag = false;
  if (!show_.audio->Paused())
    show_.Pause(true);
}

void LiveCast::Resume() {
  if (std::exchange(resume_after_edit_, false))
    show_.Pause(false);
}

bool LiveCast::HandleKey(const SDL_KeyboardEvent& event, Library& library) {
  const auto key = event.keysym.sym;
  const bool press = event.type == SDL_KEYDOWN;
  if (job_) {
    if (press && key == SDLK_ESCAPE)
      job_->cancelled = true;
    if (press && key == SDLK_F2)
      show_.SwitchStyle();
    if (press && key == SDLK_F7 && !job_->temporary)
      show_.SwitchPanels();
    return true;
  }
  if (preview_) {
    if (!press || decision_ != Decision::kNone)
      return true;
    if (key == SDLK_F2)
      show_.SwitchStyle();
    else if (key == SDLK_F7 || key == SDLK_F4)
      decision_ = Decision::kBack;
    else if (key == SDLK_ESCAPE)
      decision_ = Decision::kCancel;
    else if (key == SDLK_F3 || key == SDLK_RETURN || key == SDLK_KP_ENTER)
      decision_ = Decision::kAccept;
    return true;
  }
  if (library.Casting()) {
    if (press && key == SDLK_F2)
      show_.SwitchStyle();
    else if (press && key == SDLK_F7)
      preview_requested_ = true;
    else if (press)
      library.Key(key, event.keysym.mod & KMOD_CTRL);
    return true;
  }
  // Ctrl+F4 保留给管线，调试窗口已打开时普通 F4 用于翻页。
  const bool clothes = key == SDLK_F4 && !(event.keysym.mod & KMOD_CTRL) &&
                       !(show_.debug && show_.show_panels);
  if (!press || (key != SDLK_F3 && !clothes))
    return false;
  Open(library, clothes);
  return true;
}

void LiveCast::begin(const Rom& rom, std::string cast, bool temporary) {
  auto next = std::make_unique<Job>(temporary);
  const auto time = show_.audio->Time();
  const bool resident = bool(show_.geometry);
  // 仅在提交成功后才会改动 request.cast、actors 和 cameras。后台不访问 ImGui、声卡或显存。
  next->result = std::async(
      std::launch::async, [this, &rom, cast = std::move(cast), time, resident,
                           cancel = &next->cancelled]() mutable {
        const auto& song = show_.request.song;
        const auto catalog = LoadWardrobe(rom);
        const auto previous = ResolveCast(song, catalog, show_.request.cast);
        const auto updated = ResolveCast(song, catalog, cast);
        const bool changed =
            std::any_of(updated.begin(), updated.end(), [&](const auto& entry) {
              const auto& [slot, look] = entry;
              return previous.at(slot).compare(0, 3, look, 0, 3) != 0;
            });
        auto change = show_.actors->PrepareCast(rom, song, updated, time,
                                                resident, cancel);
        auto camera =
            changed ? Show::CameraFor(rom.root, song, updated) : show_.cameras;
        std::unique_ptr<SceneFx> effects;
        // 粒子和水面会持有角色骨架。先准备完整替代对象，避免失败时破坏现用特效。
        if (changed && show_.fx && !cancel->load())
          effects = std::make_unique<SceneFx>(rom, song, show_.timeline,
                                              show_.effects, updated, cancel);

        // chreff 只在少数舞台替换特定物件。比较已解析的映射，保留不受影响的缓存和显存。
        std::unique_ptr<Stages> stages;
        if (changed && show_.stages && !cancel->load()) {
          const CastEffects variants(rom, song, updated);
          if (variants != CastEffects(rom, song, previous)) {
            stages = std::make_unique<Stages>(
                rom, song, show_.timeline, &variants, show_.opts.stage_formats);
          }
        }
        auto upload = std::make_unique<SceneUpload>(
            stages.get(), time, &change.Additions(), *cancel);
        return std::make_unique<Prepared>(Prepared{std::move(cast),
                                                   std::move(camera),
                                                   std::move(change),
                                                   std::move(effects),
                                                   std::move(stages),
                                                   std::move(upload),
                                                   {}});
      });
  job_ = std::move(next);
}

void LiveCast::Install(Prepared&& next, Library& library) {
  auto gpu = std::move(next.gpu);
  const auto& reuse = next.change.Reuse();
  if (job_->temporary) {
    auto backup = std::make_unique<Preview>();
    backup->inverse = reuse.Reverse(next.change.Additions());
    backup->cast = show_.request.cast;
    backup->camera = show_.cameras;
    preview_ = std::move(backup);
  } else {
    // 偏好写入是最后一项可能分配内存的操作。在此之前抛异常可直接丢弃候选阵容。
    library.CommitLiveCast(show_.request.song.id, next.cast);
  }

  stats_ = {reuse.slots, reuse.KeptBatches(), reuse.KeptImages()};
  if (show_.geometry)
    gpu->Retain(*show_.geometry, reuse);
  auto actors = std::move(next.change).Commit();
  if (preview_) {
    preview_->original = std::move(show_.actors);
    preview_->gpu = std::move(show_.geometry);
    if (next.effects)
      preview_->effects = std::move(show_.fx);
    if (next.stages)
      preview_->stages = std::move(show_.stages);
  }
  if (next.effects)
    show_.fx = std::move(next.effects);
  if (next.stages)
    show_.stages = std::move(next.stages);
  show_.actors = std::move(actors);
  show_.geometry = std::move(gpu);
  show_.cameras = std::move(next.camera);
  show_.request.cast = std::move(next.cast);
  show_.InvalidateCast();

  const auto elapsed = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - job_->started);
  std::cout << (preview_ ? "Live preview" : "Live update") << "  kept slots 0x"
            << std::hex << stats_.slots << std::dec << "  draws "
            << stats_.draws << '/' << show_.actors->scene.batches.size()
            << "  textures " << stats_.images << '/'
            << show_.actors->scene.images.size() << "  " << elapsed.count()
            << " ms" << std::endl;
  if (!preview_)
    show_.Announce(show_.request.cast.empty() ? "已恢复曲目默认阵容"
                                              : "已更新演出阵容");
}

void LiveCast::Rollback() noexcept {
  // 原样试穿不会触发资源读取，直接退出预览即可。
  if (!preview_->original)
    return;
  if (preview_->gpu)
    preview_->gpu->Retain(*show_.geometry, preview_->inverse);
  preview_->original->Retain(*show_.actors, preview_->inverse);
  show_.geometry = std::move(preview_->gpu);
  show_.actors = std::move(preview_->original);
  show_.cameras = std::move(preview_->camera);
  if (preview_->effects)
    show_.fx = std::move(preview_->effects);
  if (preview_->stages)
    show_.stages = std::move(preview_->stages);
  show_.request.cast = std::move(preview_->cast);
  show_.InvalidateCast();
}

void LiveCast::DrawPreview(Library& library) {
  const auto display = ImGui::GetIO().DisplaySize;
  ImGui::SetNextWindowPos({display.x * .5f, display.y - 14}, ImGuiCond_Always,
                          {.5f, 1});
  ImGui::Begin("###CastPreview", nullptr,
               ImGuiWindowFlags_NoDecoration |
                   ImGuiWindowFlags_AlwaysAutoResize |
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoNav);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("舞台预览");
  ImGui::SameLine();
  if (ImGui::Button(show_.toon ? "MM  |  F2" : "FT  |  F2", {100, 0}))
    show_.SwitchStyle();
  ImGui::SameLine();
  if (ImGui::Button("继续编辑  F7"))
    decision_ = Decision::kBack;
  ImGui::SameLine();
  if (ImGui::Button("取消  Esc"))
    decision_ = Decision::kCancel;
  ImGui::SameLine();
  if (ImGui::Button("应用  F3"))
    decision_ = Decision::kAccept;
  ImGui::End();

  const auto action = std::exchange(decision_, Decision::kNone);
  if (action == Decision::kNone)
    return;
  if (action == Decision::kAccept) {
    try {
      library.CommitLiveCast(show_.request.song.id, show_.request.cast);
    } catch (const std::exception& error) {
      show_.Warn(error.what());
      show_.Announce("无法保存阵容，可重试或取消试穿");
      return;
    }
    show_.Announce("已应用预览阵容");
  } else {
    Rollback();
  }
  preview_.reset();
  if (action != Decision::kBack) {
    library.EndLivePreview();
    Resume();
  }
}

void LiveCast::Poll(Library& library) {
  try {
    if (job_->result.valid() && job_->result.wait_for(std::chrono::milliseconds(
                                    0)) == std::future_status::ready)
      job_->staged = job_->result.get();

    // 中途取消时不提交下一批资源。后台仍在访问旧阵容时必须等它退出才能恢复采样。
    bool waiting = job_->result.valid();
    if (!waiting && !job_->cancelled) {
      auto& next = *job_->staged;
      waiting = !next.upload->Advance(next.gpu, std::chrono::milliseconds(2));
      if (!waiting)
        Install(std::move(next), library);
    }
    if (waiting) {
      CenterBox("Changing", 320, 124);
      ImGui::TextUnformatted(job_->cancelled   ? "正在取消更换…"
                             : job_->temporary ? "正在载入舞台预览…"
                                               : "正在更换演出阵容…");
      // 载入中会隐藏常规播放栏，按钮持续回显当前风格，和键盘 F2 走同一个切换入口。
      if (ImGui::Button(show_.toon ? "MM  |  F2" : "FT  |  F2", {100, 0}))
        show_.SwitchStyle();
      if (!job_->cancelled) {
        ImGui::SameLine();
        if (ImGui::Button("取消  Esc"))
          job_->cancelled = true;
      }
      ImGui::End();
      return;
    }
  } catch (const std::exception& error) {
    if (!job_->cancelled) {
      show_.Warn(error.what());
      show_.debug = show_.show_panels = true;
      show_.Announce("无法更换阵容，已保留当前角色");
    }
  }
  if (job_->cancelled)
    show_.Announce("已取消更换，保留当前阵容");
  if (!job_->temporary)
    Resume();
  job_.reset();
}

void LiveCast::Draw(Library& library, const Rom& rom) {
  if (preview_)
    return DrawPreview(library);
  if (job_)
    return Poll(library);
  if (!library.Casting())
    return;

  LiveCastTools tools{show_.toon, std::exchange(preview_requested_, false)};
  auto candidate = library.EditLiveCast(&tools);
  if (tools.toggle_style)
    show_.SwitchStyle();
  if (!candidate) {
    if (!library.Casting())
      Resume();
    return;
  }
  // 试穿保留编辑器里的草稿，正式应用会关闭编辑器。
  const bool temporary = library.Casting();
  if (*candidate == show_.request.cast) {
    if (temporary)
      preview_ = std::make_unique<Preview>();
    else
      Resume();
    return;
  }
  try {
    begin(rom, std::move(*candidate), temporary);
  } catch (const std::exception& error) {
    show_.Warn(error.what());
    show_.debug = show_.show_panels = true;
    if (!temporary)
      Resume();
    return;
  }
  Poll(library);
}

}  // namespace anydiva::player
