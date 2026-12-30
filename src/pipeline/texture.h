#ifndef ANYDIVA_SRC_PIPELINE_TEXTURE_H_
#define ANYDIVA_SRC_PIPELINE_TEXTURE_H_

#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <bgfx/bgfx.h>
#include <imgui.h>

#include "pipeline/imgui_bgfx.h"
#include "scene/stage_formats.h"

namespace anydiva {
struct SceneImage;

/// 独占 bgfx 纹理句柄。移动或交换后由目标对象负责释放。
class Texture {
  bgfx::TextureHandle handle_ = BGFX_INVALID_HANDLE;
  int w_{}, h_{};
  bgfx::TextureFormat::Enum format_ = bgfx::TextureFormat::Count;
  /// 更新可写单层纹理，尺寸或格式变化时重建。空像素指针代表清除。
  void UpdatePixels(int width, int height, const uint8_t* pixels,
                    bgfx::TextureFormat::Enum type, int first = 0,
                    int count = -1);

 public:
  /// 仅在 bgfx 初始化后从主线程读取，工作线程按此快照选择舞台贴图层级。
  static StageFormats NativeStageFormats();

  /// 消耗后台已生成的 mip，交给 bgfx 后不再访问其像素。同步上传时传空指针。
  void UploadMaterial(const SceneImage& image,
                      std::vector<std::uint8_t>* prepared);

  /// 在渲染线程归还句柄，空对象或已移动的对象可直接析构。
  ~Texture() { Clear(); }

  Texture() = default;
  Texture(const Texture&) = delete;
  Texture& operator=(const Texture&) = delete;
  /// 接管句柄、尺寸和格式，使源对象失效。
  Texture(Texture&& other) noexcept;
  /// 用于 Live 无分配转移，保留纹理的格式及尺寸信息。
  void swap(Texture& other) noexcept;
  /// 释放句柄并复位尺寸，允许重复清理。
  void Clear();

  /// 上传紧密排列的 RGBA8 像素，bgfx 复制数据后调用方可复用源内存。
  void Update(int width, int height, const uint8_t* rgba) {
    UpdatePixels(width, height, rgba, bgfx::TextureFormat::RGBA8);
  }

  /// 按实际平面宽高上传一张 R8 纹理，适用于 I420 色度半分辨率。
  void UpdatePlane(int width, int height, const uint8_t* bytes) {
    UpdatePixels(width, height, bytes, bgfx::TextureFormat::R8);
  }

  /// 将普通场景图像当作可写 RGBA 纹理更新。
  void Update(const SceneImage& image);

  /// 分帧上传 RGBA8 图块中的 [first, first+count) 行，整图传完之前不允许作为采样源。
  void UpdateRows(const SceneImage& image, int first, int count);
  /// 构建不可变材质的完整 mip 链。空数据表示预留给资源复用的槽位。
  void UploadMaterial(const SceneImage& image);

  /// 返回借用句柄，不移交所有权。
  bgfx::TextureHandle Get() const { return handle_; }

  /// 检查当前是否持有有效的 GPU 对象。
  explicit operator bool() const { return bgfx::isValid(handle_); }

  /// ImGui 约定零为无纹理，因此把 bgfx 下标加一。
  ImTextureID Id() const { return ImTextureID(handle_.idx) + 1; }

  /// 高位只选择字形着色器，低 16 位仍为可由 ImGui 合批的纹理句柄。
  static constexpr ImTextureID kGlyphFlag = ImGuiBgfx::kGlyphFlag;

  ImTextureID GlyphId() const { return Id() | kGlyphFlag; }
};

namespace pipeline_detail {
// bgfx 的缓冲长度采用 32 位字节数。先校验再缩窄，避免网格或贴图过大时截断写入。
template <class T>
uint32_t BufferBytes(const std::vector<T>& values) {
  if (values.size() > std::numeric_limits<uint32_t>::max() / sizeof(T))
    throw std::length_error("Buffer exceeds backend limits");
  return static_cast<uint32_t>(values.size() * sizeof(T));
}

// 可丢弃场景直接交出向量存储。回调可能由任意线程调用，因此只拥有独立的字节数组。
template <class T>
const bgfx::Memory* SubmitBytes(std::vector<T>& values, bool take_buffers) {
  const auto bytes = BufferBytes(values);
  if (!take_buffers)
    return bgfx::copy(values.data(), bytes);
  auto storage = std::make_unique<std::vector<T>>(std::move(values));
  const auto* ref = bgfx::makeRef(
      storage->data(), bytes,
      [](void*, void* user) { delete static_cast<std::vector<T>*>(user); },
      storage.get());
  storage.release();
  return ref;
}
}  // namespace pipeline_detail
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_TEXTURE_H_
