#include <algorithm>

#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

void Pipeline::Impl::BindVideo(const VideoFrame* frame) {
  video_y.Bind(7, frame ? frame->y.Get() : white);
  video_u.Bind(8, frame ? frame->u.Get() : white);
  video_v.Bind(9, frame ? frame->v.Get() : white);
  chroma.Set(frame ? frame->chroma : kZero);
  luma.Set(frame && !frame->full_range ? V{16.f / 255, 255.f / 219, 0, 0}
                                       : V{0, 1, 0, 0});
}

void Pipeline::SetCaptureSizes(const FrameSizes& sizes) {
  p_->capture_sizes = sizes;
}

void Pipeline::Impl::ClearFrames() {
  queued_photos = 0;
  std::fill_n(captured, 7, false);
  monitor = 5;
  monitor_active = false;
  monitor_time = -1;
  stage_monitor = {};
}

TextureId Pipeline::Impl::CaptureTexture(int index) const {
  if (index == 5)
    index = monitor;
  return captured[index] ? target[kPhotoA + index].tex : black.Get();
}

namespace {

// 无预载尺寸时再检查本场材质绑定，允许隐藏网格预先收到照片。
const SceneImage* CaptureTarget(const StageScene* stage, int slot) {
  if (!stage)
    return nullptr;
  for (const auto& batch : stage->batches) {
    const auto& m = batch.material;
    int image = -1;
    if (m.frame_slot == slot)
      image = batch.image;
    else if (m.second_frame_slot == slot)
      image = m.second_image;
    else if (m.opacity_frame_slot == slot)
      image = m.opacity_image;
    if (image >= 0 && size_t(image) < stage->images.size())
      return &stage->images[image];
  }
  return nullptr;
}

}  // namespace

void Pipeline::Impl::TakeSnapshot(View src, int index,
                                  const StageScene* stage) {
  View slot_view = View(kPhotoA + index);
  static constexpr const char* kNames[] = {"Photo A",  "Photo B", "Photo C",
                                           "Photo D",  "Photo E", "Monitor A",
                                           "Monitor B"};
  // POST_PP 源和取景槽均为显示颜色，无需二次扩成 HDR 附件。
  const int slot = std::min(index, 5);
  const int max_size = bgfx::getCaps()->limits.maxTextureSize;
  const auto valid = [max_size](CaptureSize size) {
    return size.width > 0 && size.height > 0 && size.width <= max_size &&
           size.height <= max_size;
  };
  // 4A76B1 读目标原图尺寸。若当前舞台不显示它，也要在拍摄前按后续舞台
  // 的原始规格分配，不能把尚未出现的目标误定为播放器窗口大小。
  CaptureSize size = capture_sizes[slot];
  if (!valid(size)) {
    if (const auto* image = CaptureTarget(stage, slot); image && !image->cube)
      size = {image->width, image->height};
    if (!valid(size))
      size = {w, h};
  }
  Prepare(slot_view, kNames[index], size.width, size.height, false,
          Format::RGBA8);
  sigma.Set(kZero);
  Quad(slot_view, filter, target[src].tex, {0, 0, 3, 0});
  captured[index] = true;
}

void Pipeline::Impl::WriteStageMonitor(View src) {
  const int index = stage_monitor.AcquireWrite();
  if (index < 0)
    return;
  const View dst = index == 0 ? kStageMonitorA : kStageMonitorB;
  Prepare(dst, index == 0 ? "Stage monitor A" : "Stage monitor B",
          stage_monitor.width, stage_monitor.height, false, Format::RGBA8);
  // reduce_tex_reduce_4_noalpha 对四个对角纹素取均值，且固定 A=1。
  // 写入时只覆盖 RGB。材质采样沿用取景槽的 V 翻转，避免与跨后端全屏坐标重复翻转。
  bgfx::setViewClear(dst, BGFX_CLEAR_COLOR, 0x000000ff);
  sigma.Set(kZero);
  Quad(dst, filter, target[src].tex,
       {1.f / target[src].width, 1.f / target[src].height, 0, 0});
}

void Pipeline::Impl::UpdateScreen(const StageScene& scene) {
  if (!opt.movie_textures || !stage_movie || scene.movie_image < 0 ||
      size_t(scene.movie_image) >= scene.images.size())
    return;
  const auto& dst = scene.images[scene.movie_image];
  if (dst.width < 1 || dst.height < 1 || dst.cube)
    return;
  // The stage table selects the destination, not the video resolution.
  // Keep this target independent of both the backplate and FB05.
  Prepare(kMovieScreen, "Stage movie texture", dst.width, dst.height, false,
          Format::RGBA8);
  BindVideo(stage_movie);
  Quad(kMovieScreen, screen_program, white, {float(flip), 0, 0, 0});
}

}  // namespace anydiva
