#include <algorithm>

#include <bx/math.h>

#include "animation/rig_math.h"
#include "pipeline/face_probe.h"
#include "pipeline/state.h"

namespace anydiva {
using namespace pipeline_detail;

// 49CE89 的遮挡代理在测光点前方 5 cm、下方 2 cm。即使当帧权重
// 为零也要测量，下次转回镜头时仍需要两拍之前的遮挡结果。
void Pipeline::Impl::PrepareFaceMeter(const StageScene* actors,
                                      const float* view, const float* proj) {
  ExposureFaces faces;
  face_bounds = {};
  face_info = {};
  if (measure && actors && opt.characters) {
    for (size_t slot = 0; slot < kFaceSlots; ++slot) {
      const auto index = ExposureFaces::HeadIndex(actors->head_slots, slot);
      if (index >= kFaceSlots || index >= actors->heads.size())
        continue;
      const auto& head = actors->heads[index];
      const auto project = [&](rig::Vec point) {
        const auto world = rig::TransformPoint(head, point);
        V pos{world.x, world.y, world.z, 1}, clip_position;
        bx::vec4MulMtx(clip_position.data(), pos.data(), view_projection);
        return clip_position;
      };
      // 49CE89 只把装备前移量叠加到遮挡代理。七点测光仍以原脸部中心为基准。
      const float probe_x = .105f + actors->face_depth[slot];
      const auto rect =
          ProjectFaceProbe(project({probe_x, 0, .02f}), proj[0], proj[5], w, h,
                           homogeneous, eye_position[3]);
      face_bounds[slot] = rect.bounds;
      face_info[slot] = rect.info;
      const auto pivot = project({.055f, 0, .04f});
      if (!(pivot[3] > 0))
        continue;
      const auto forward = rig::Unit(rig::TransformVector(head, {1, 0, 0}));
      const float facing = rig::Dot(forward, {view[2], view[6], view[10]});
      const V spot = FaceMeter(pivot[0] / pivot[3], pivot[1] / pivot[3],
                               pivot[3], proj[5], facing, eye_position[3]);
      faces.Record(slot, spot);
    }
  }
  // 六位都参与遮挡判断，亮度着色器仅消费前四位的测光位置。
  for (size_t slot = 0; slot < kFaceSlots; ++slot)
    face_info[slot][3] = faces.weights[slot];
  head_data = faces.spots;
}

// 49C130 读取 R，49CE17 写入 (R + 2) % 3。通过双缓冲保存相邻三拍，
// 保持和原版三槽相同的读写间隔，无需等待 CPU 上一次可用的查询结果。
TextureId Pipeline::Impl::AdvanceFaceProbes(double time) {
  using Step = ExposureHistory::ProbeStep;
  const auto step =
      exposure_history.NextProbeStep(time, opt.meter_hz, photo_slot >= 0);
  if (step == Step::kHold)
    return white;
  const bool active = std::any_of(face_info.begin(), face_info.end(),
                                  [](const V& info) { return info[2] > 0; });
  const bool reuse = probe_valid && step != Step::kRestart;
  // 冷启动的全空表可跳过。已有查询时，即使所有演员暂时退场，读槽仍须推进。
  if (!active && !reuse) {
    probe_valid = false;
    return white;
  }
  const auto previous = probe_history;
  probe_history = previous == kFaceProbeA ? kFaceProbeB : kFaceProbeA;
  Prepare(probe_history, "Face visibility", kFaceSlots, 1);
  bgfx::setUniform(probe_rect.handle, face_bounds.data(), kFaceSlots);
  bgfx::setUniform(probe_info.handle, face_info.data(), kFaceSlots);
  aux.Bind(1, reuse ? target[previous].tex : white,
           kClampUv | BGFX_SAMPLER_POINT);
  const bool depth = UsesContourDepth();
  Quad(probe_history, probe_program,
       depth ? target[kOpaque].depth : target[kOpaque].aux,
       {1.f / w, 1.f / h, float(depth), float(reuse)});
  probe_valid = true;
  return target[probe_history].tex;
}
}  // namespace anydiva
