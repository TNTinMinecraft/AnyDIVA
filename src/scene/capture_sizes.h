#ifndef ANYDIVA_SRC_SCENE_CAPTURE_SIZES_H_
#define ANYDIVA_SRC_SCENE_CAPTURE_SIZES_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <map>

namespace anydiva {

struct Rom;
struct Song;
class StageScene;

/// 拍照槽 A…E 与自动取景槽的原始像素尺寸。零值表示没有可用的二维目标。
struct CaptureSize {
  int width{};
  int height{};

  bool operator==(const CaptureSize&) const = default;
};

using FrameSizes = std::array<CaptureSize, 6>;

/// 只在装载曲目时查询。目标材质可能直到后续舞台才出现，不能依赖首帧可见网格。
FrameSizes ReadCaptureSizes(const Rom& rom, const Song& song,
                            const std::atomic_bool* stop = nullptr);

/// 为独立道具的主图、副图、透明遮罩绑定取景槽。键表含尚未提交的热换装复用图片。
void BindPropCaptures(const Rom& rom, const Song& song, StageScene& scene,
                      const std::map<std::uint64_t, int>& images);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_CAPTURE_SIZES_H_
