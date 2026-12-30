#include "player/scene_upload.h"

#include <iostream>
#include <stdexcept>
#include <utility>

#ifdef ANYDIVA_METAL_PRESENT
#include <optional>

#include "platform/metal_present.h"
#endif

#include "player/show.h"
#include "player/show_load.h"

namespace anydiva::player {
namespace {
// 只在帧已进入常驻表、地址稳定后创建借用 scene 的提交器。后台没有准备过 mip
// 的 CPU 场景走原来的整批上传路径，防止两种路径重复接管同一字节数组。
bool SubmitStage(StageFrame& frame, GeometryUpload::Clock::time_point until,
                 std::size_t bytes) {
  if (frame.gpu)
    return true;
  if (!frame.upload) {
    if (frame.mips.size() != frame.scene.images.size()) {
      frame.gpu = std::make_shared<Geometry>(frame.scene, false);
      return true;
    }
    frame.upload = std::make_shared<GeometryUpload>(frame.scene, false,
                                                    std::move(frame.mips));
  }
  auto gpu = frame.upload->Advance(until, bytes);
  if (!gpu)
    return false;
  frame.gpu = std::move(gpu);
  frame.upload.reset();
  return true;
}
}  // namespace

bool PrepareNextStage(Show& show, double seconds, bool opening) {
  auto& stages = show.stages;
  if (!stages || (show.opts.check && !show.opts.frames) ||
      !show.playback.draw_stage)
    return true;
  const auto* stats = bgfx::getStats();
  stages->Stream(Stages::BudgetFor(stats->gpuMemoryMax, stats->gpuMemoryUsed));
  StageFrame* next{};
  if (!stages->Prefetch(seconds, next, opening, opening && show.opts.check))
    return false;
  if (!next || next->gpu)
    return true;
  if (!next->upload)
    for (auto& warning : next->scene.warnings)
      std::cerr << "Stage prefetch  " << warning << '\n';
  // 提交字节也受限，防止驱动在下一帧集中创建几百张纹理。开场尚未启动播放时钟。
  const auto slice = std::chrono::microseconds(opening ? 1500 : 550);
  return SubmitStage(*next, GeometryUpload::Clock::now() + slice,
                     (opening ? 16u : 4u) << 20);
}

void FinishStageUpload(StageFrame& frame) {
  if (!SubmitStage(frame, GeometryUpload::Clock::time_point::max(), SIZE_MAX))
    throw std::logic_error("Incomplete visible stage upload");
}

SceneUpload::SceneUpload(Stages* stages, double seconds, StageScene* actors,
                         const std::atomic_bool& cancelled) {
  if (stages) {
    frame_ = stages->Sample(seconds, true, &cancelled);
    if (!stages->error.empty())
      throw std::runtime_error(stages->error);
    if (frame_ && !frame_->gpu) {
      // Live 或分支重入时可能已经预取过图像，不能第二次读取已交出的像素。
      if (frame_->upload)
        background_ = frame_->upload;
      else if (!frame_->mips.empty())
        background_ = std::make_shared<GeometryUpload>(frame_->scene, false,
                                                       std::move(frame_->mips));
      else
        background_ =
            std::make_shared<GeometryUpload>(frame_->scene, false, cancelled);
    }
  }
  if (actors)
    performers_ = std::make_unique<GeometryUpload>(*actors, true, cancelled);
}

bool SceneUpload::Advance(std::unique_ptr<Geometry>& destination,
                          std::chrono::microseconds budget) {
  const auto deadline = GeometryUpload::Clock::now() + budget;
  if (background_) {
    auto gpu = background_->Advance(deadline);
    if (!gpu)
      return false;
    frame_->gpu = std::move(gpu);
    frame_->upload.reset();
    background_.reset();
  }
  // 只借用到首次完整上传。随后的监视器取景可能淘汰缓存中的旧 StageFrame。
  frame_ = nullptr;
  if (performers_) {
    if (GeometryUpload::Clock::now() >= deadline)
      return false;
    auto gpu = performers_->Advance(deadline);
    if (!gpu)
      return false;
    destination = std::move(gpu);
    performers_.reset();
  }
  return true;
}

bool SceneUpload::Ready() const noexcept {
  return !background_ && !performers_ && !frame_;
}

PreparedShow::PreparedShow(std::unique_ptr<Show> next,
                           std::shared_ptr<ShowLoad> job)
    : show(std::move(next)),
      progress(std::move(job)),
      // 重试复用现有显存。旧模型的静态像素已经交给 bgfx，禁止二次读取。
      upload(
          !show->restart_pending && show->stages && show->stages->error.empty()
              ? show->stages.get()
              : nullptr,
          show->request.start,
          !show->restart_pending && show->actors ? &show->actors->scene
                                                 : nullptr,
          progress->cancelled) {
  if (show->restart_pending)
    show->request.start = show->audio->Time();
  progress->Checkpoint(ShowLoad::kUpload);
}

PreparedShow::~PreparedShow() = default;

bool PreparedShow::Advance(std::chrono::microseconds budget, Output output) {
  if (progress->cancelled)
    throw LoadCancelled{};
  if (!show || progress->phase != ShowLoad::kUpload)
    throw std::logic_error("Scene upload already completed");
  if (!upload.Advance(show->geometry, budget))
    return false;
  if (show->restart_pending && show->stages && show->playback.draw_stage) {
    // 结算时开场包可能已被逐出。等待异步回读，不能拿缓存中的末场替代开场。
    auto* first = show->stages->Sample(show->request.start);
    // 复用首次加载明确允许的缺包回退。读取有错误时不能提交临时沿用的末场。
    if (show->stages->error.empty() && first &&
        (first->sampled_at != show->request.start ||
         !SubmitStage(*first, GeometryUpload::Clock::now() + budget,
                      16u << 20)))
      return false;
  }
  if (!PrepareNextStage(*show, show->request.start, true))
    return false;
  progress->Checkpoint(output == Output::kInteractive ? ShowLoad::kFirstFrame
                                                      : ShowLoad::kComplete);
  return true;
}

bool PreparedShow::CanStart() const noexcept {
  return show && progress->phase == ShowLoad::kComplete &&
         !progress->cancelled && upload.Ready() &&
         opening_frames_ == kRequiredFrames && show->audio->Paused();
}

void PreparedShow::SubmitOpening(Renderer& renderer,
                                 const std::function<void()>& loading_overlay,
                                 const std::string& capture) {
  if (progress->cancelled)
    throw LoadCancelled{};
  if (!show || progress->phase != ShowLoad::kFirstFrame || !upload.Ready() ||
      !show->audio->Paused() || !loading_overlay)
    throw std::logic_error("Invalid opening frame state");
  const double time = show->audio->Time();
  // 只计入真实场景、可见视频和演奏图集均已提交的帧。尚未就绪时仍绘制加载页。
  const bool ready = show->DrawOpening(renderer, time);
  loading_overlay();
#ifdef ANYDIVA_METAL_PRESENT
  // 预热画面带有加载遮罩。等最后一次遮罩真正呈现再启动歌曲，
  // 防止先前的画面在整个演出期间占用呈现队列。遮挡或系统停顿时有界退出。
  std::optional<platform::MetalPresentTrace> opening;
  if (ready && opening_frames_ + 1 == kRequiredFrames && !show->opts.check &&
      bgfx::getRendererType() == bgfx::RendererType::Metal)
    opening.emplace();
#endif
  renderer.end(capture);
#ifdef ANYDIVA_METAL_PRESENT
  if (opening) {
    bgfx::frame(BGFX_FRAME_FLUSH);
    opening->Finish(std::chrono::milliseconds(150));
  }
#endif
  if (!ready) {
    opening_frames_ = 0;
    if (!waiting_)
      progress->Log("waiting_for_resources", "time=" + std::to_string(time));
    waiting_ = true;
    return;
  }

  waiting_ = false;
  constexpr const char* events[kRequiredFrames] = {"submitted", "processed",
                                                   "primed"};
  progress->Log(events[opening_frames_++], "time=" + std::to_string(time));
  if (opening_frames_ == kRequiredFrames)
    progress->Checkpoint(ShowLoad::kComplete);
}

std::unique_ptr<Show> PreparedShow::TakeOpening(bool keep_paused) {
  if (progress->cancelled)
    throw LoadCancelled{};
  if (!CanStart())
    throw std::logic_error("Opening frame not submitted");
  show->restart_pending = false;
  if (!keep_paused)
    show->Pause(false);
  progress->Log(keep_paused ? "paused" : "started");
  return std::move(show);
}

}  // namespace anydiva::player
