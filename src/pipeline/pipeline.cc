#include <sstream>
#include <stdexcept>

#include "pipeline/projection.h"
#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

Pipeline::Pipeline() : p_(std::make_unique<Impl>()) {
}

Pipeline::~Pipeline() = default;

void Pipeline::Configure(const std::string& omit, bool overview,
                         bool inspect_fx) {
  p_->inspect_fx = inspect_fx;
  p_->overview = overview;
  std::istringstream list(omit);
  auto& o = p_->opt;
  for (std::string name; std::getline(list, name, ',');) {
    for (char& c : name)
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    if (name == "lens")
      o.lens = false;
    else if (name == "ibl")
      o.ibl = false;
    else if (name == "shadows")
      o.shadow = false;
    else if (name == "reflection")
      o.reflect = 2;
    else if (name == "skin")
      o.mm_scatter = o.scatter = false;
    else if (name == "contour")
      o.contour = false;
    else if (name == "dof")
      o.dof = 2;
    else if (name == "bloom")
      o.bloom = false;
    else if (name == "exposure")
      o.automatic = false;
    else if (name == "mlaa" || name == "fxaa" || name == "aa")
      o.aa = 2;
    else if (name == "fog")
      o.fog = false;
    else if (name == "water")
      o.water = false;
    else if (name == "particles")
      o.particles = false;
    else if (name == "weather")
      o.weather = false;
    else if (name == "vertexhdr")
      o.vertex_hdr = false;
    else if (name == "movietextures")
      o.movie_textures = false;
    else if (name == "detail")
      o.detail = false;
    else
      throw std::invalid_argument("Unknown --omit pass: " + name);
  }
}

void Pipeline::ResetExposure() {
  p_->exposure_history.valid = false;
  p_->shadow_anchor.count = 0;
}

void Pipeline::ResetFrame() {
  p_->queued_photos = 0;
  p_->prefetched_particle = false;
  p_->video = p_->stage_movie = nullptr;
  p_->sprite_background = BGFX_INVALID_HANDLE;
  p_->variants.clear();
  if (!p_->target[kPresent].name)
    p_->exposure_history.valid = false;
  // 延迟到 Render 看到当前镜头类型后再决定是否丢弃测光历史。
  p_->missing_present = !p_->target[kPresent].name;
  for (auto& t : p_->target) {
    t.draws = 0;
    t.name = nullptr;
  }
}

SceneMatrix Pipeline::Render(int w, int h, int msaa, double time,
                             const float* view, const SceneMatrix& projection,
                             const std::array<float, 3>& interest,
                             const RenderParams& params, bool toon,
                             const StageScene* stage, const Geometry* stage_gpu,
                             const StageScene* actors,
                             const Geometry* actor_gpu, bool pose,
                             TextureId white, SceneFx* fx, bool edit_camera,
                             int camera_cue) {
  p_->camera_cue = camera_cue;
  if (p_->missing_present && !edit_camera)
    p_->exposure_history.valid = false;
  p_->missing_present = false;
  p_->Resize(w, h, msaa);
  const auto aligned = RasterProjection(projection, p_->w, p_->h);
  const float* proj = aligned.data();
  if (p_->toon != toon)
    p_->exposure_history.valid = false;
  p_->params = params;
  p_->toon = toon;
  p_->white = white;
  p_->interest = interest;
  const bool prime_monitor = p_->photo_slot == SceneMaterial::kStageMonitorSlot;
  p_->stage_monitor.Bind(p_->photo_slot < 0 || prime_monitor ? stage : nullptr);
  if (stage)
    p_->UpdateScreen(*stage);
  // 取景回放可能访问早于主镜头的姿态，不能用历史帧覆盖当前播放的投影中心。
  const auto main_shadow = p_->shadow_anchor;
  p_->Start(view, proj, stage, actors, time, fx);
  if (p_->photo_slot >= 0)
    p_->shadow_anchor = main_shadow;
  p_->ConfigureLens(view, proj, stage, stage_gpu);
  p_->DrawScene(view, proj, stage, stage_gpu, actors, actor_gpu, pose);
  // bgfx 按视图编号执行。半透明批次已入队，但实际混色排在轮廓合成之后。
  if (p_->outline)
    p_->DrawNprFrame(proj);
  p_->DrawFx(view, proj);
  if (p_->photo_slot >= 0) {
    // 只有定位回放和舞台预热需要额外渲染。历史更新只写另一面，
    // 恢复索引后主视口仍从上一拍测光，普通连拍直接复用主视口结果。
    const auto history = p_->history;
    const auto previous = p_->exposure_history;
    p_->Finish(time, stage);
    p_->history = history;
    p_->exposure_history = previous;
    p_->photo_slot = -1;
    bgfx::frame(BGFX_FRAME_FLUSH);
    bgfx::touch(0);
    p_->variants.clear();
    for (auto& t : p_->target) {
      t.draws = 0;
      t.name = nullptr;
    }
  } else {
    p_->Finish(time, stage);
  }
  return std::to_array(p_->view_projection);
}

void Pipeline::Background(const VideoFrame& video) {
  p_->video = &video;
}

void Pipeline::SpriteBackground(bgfx::TextureHandle image, bool framebuffer) {
  p_->sprite_background = image;
  p_->sprite_framebuffer = framebuffer;
}

void Pipeline::StageVideo(const VideoFrame& video) {
  p_->stage_movie = &video;
}

bgfx::ProgramHandle Pipeline::BindVideo(const VideoFrame& video) {
  p_->BindVideo(&video);
  return p_->video_program.handle;
}

void Pipeline::QueuePhotos(unsigned slots) {
  p_->queued_photos = slots & 0x1fu;
}

void Pipeline::Capture(int slot, bool monitor, bool reset) {
  if (reset)
    p_->ClearFrames();
  if (slot == 5) {
    p_->monitor = 5;
    p_->captured[5] = false;
    p_->captured[6] = false;
  }
  p_->photo_slot = slot;
  p_->monitor_active = monitor;
}

bool Pipeline::PrepareStageMonitor(int texture_id, double seconds, bool seek) {
  const int latest = p_->stage_monitor.latest;
  const bool lost =
      latest >= 0 &&
      !bgfx::isValid(
          p_->target[latest == 0 ? kStageMonitorA : kStageMonitorB].tex);
  if (!p_->stage_monitor.Select(texture_id, seconds, seek || lost))
    return false;
  p_->photo_slot = SceneMaterial::kStageMonitorSlot;
  return true;
}

int Pipeline::Submissions() const {
  int count = 0;
  for (const auto& t : p_->target)
    count += t.draws;
  return count;
}

PipelineSettings& Pipeline::Settings() {
  return p_->opt;
}

}  // namespace anydiva
