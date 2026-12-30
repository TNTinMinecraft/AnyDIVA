#include "pipeline/texture.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "pipeline/mip_chain.h"
#include "resources/texture_mips.h"
#include "scene/scene.h"

namespace anydiva {
namespace {
// 只在后端原生支持时交出原始 BC 数据，不让模拟格式重建游戏提供的各级贴图。
bgfx::TextureFormat::Enum MaterialFormat(MipFormat format, bool cube = false) {
  using Format = bgfx::TextureFormat;
  auto native = Format::RGBA8;
  if (format == MipFormat::kBc1)
    native = Format::BC1;
  else if (format == MipFormat::kBc3)
    native = Format::BC3;
  else if (format == MipFormat::kBc5)
    native = Format::BC5;
  const auto flag =
      cube ? BGFX_CAPS_FORMAT_TEXTURE_CUBE : BGFX_CAPS_FORMAT_TEXTURE_2D;
  return (bgfx::getCaps()->formats[native] & flag) ? native : Format::RGBA8;
}
}  // namespace

StageFormats Texture::NativeStageFormats() {
  using Format = bgfx::TextureFormat;
  return {MaterialFormat(MipFormat::kBc1) == Format::BC1,
          MaterialFormat(MipFormat::kBc3) == Format::BC3,
          MaterialFormat(MipFormat::kBc5) == Format::BC5,
          MaterialFormat(MipFormat::kBc1, true) == Format::BC1,
          MaterialFormat(MipFormat::kBc3, true) == Format::BC3};
}

Texture::Texture(Texture&& other) noexcept
    : handle_(other.handle_),
      w_(other.w_),
      h_(other.h_),
      format_(other.format_) {
  other.handle_ = BGFX_INVALID_HANDLE;
}

void Texture::swap(Texture& other) noexcept {
  std::swap(handle_, other.handle_);
  std::swap(w_, other.w_);
  std::swap(h_, other.h_);
  std::swap(format_, other.format_);
}

void Texture::Clear() {
  if (*this)
    bgfx::destroy(handle_);
  handle_ = BGFX_INVALID_HANDLE;
  w_ = h_ = 0;
}

void Texture::Update(const SceneImage& image) {
  Update(image.width, image.height, image.rgba.data());
}

void Texture::UpdateRows(const SceneImage& image, int first, int count) {
  if (image.width < 1 || image.height < 1 || first < 0 || count <= 0 ||
      first > image.height - count ||
      uint64_t(image.width) * image.height * 4 != image.rgba.size())
    throw std::invalid_argument("Invalid sprite upload interval");
  UpdatePixels(image.width, image.height, image.rgba.data(),
               bgfx::TextureFormat::RGBA8, first, count);
}

void Texture::UpdatePixels(int width, int height, const uint8_t* pixels,
                           bgfx::TextureFormat::Enum type, int first,
                           int count) {
  if (!pixels || width < 1 || height < 1) {
    Clear();
    return;
  }
  int max = bgfx::getCaps()->limits.maxTextureSize;
  const uint64_t bytes =
      uint64_t(width) * height * (type == bgfx::TextureFormat::R8 ? 1 : 4);
  if (width > max || height > max || bytes > UINT32_MAX)
    throw std::runtime_error("Texture exceeds backend limits");
  if (width != w_ || height != h_ || type != format_ || !*this) {
    auto fresh = bgfx::createTexture2D(uint16_t(width), uint16_t(height), false,
                                       1, type, 0, nullptr);
    if (!bgfx::isValid(fresh))
      throw std::runtime_error("Texture allocation failed");
    Clear();
    handle_ = fresh;
    w_ = width;
    h_ = height;
    format_ = type;
  }
  if (count < 0)
    count = h_;
  const auto stride = uint32_t(bytes / h_);
  bgfx::updateTexture2D(handle_, 0, 0, 0, uint16_t(first), uint16_t(w_),
                        uint16_t(count),
                        bgfx::copy(pixels + first * stride, count * stride));
}

// 材质使用完整 mip 链。动态视频使用 UpdatePlane 更新单层纹理，避免逐帧生成 mip。
void Texture::UploadMaterial(const SceneImage& image) {
  UploadMaterial(image, nullptr);
}

void Texture::UploadMaterial(const SceneImage& image,
                             std::vector<uint8_t>* prepared) {
  // 静态舞台可只持有完整 BC 链，上传时无需额外解码一份第 0 级。
  if (prepared ? prepared->empty()
               : image.rgba.empty() && image.source_mips.empty())
    return;
  const auto width = image.width, height = image.height;
  if (width <= 0 || height <= 0 ||
      std::max(width, height) > bgfx::getCaps()->limits.maxTextureSize)
    throw std::runtime_error("Invalid material dimensions");
  const auto format = MaterialFormat(image.mip_format, image.cube);
  // 仅在不支持当前 BC 格式的设备上展开。提交回调独立持有副本，原场景可在上传失败时重试。
  std::vector<std::uint8_t> expanded;
  if (image.mip_format != MipFormat::kRgba8 &&
      format == bgfx::TextureFormat::RGBA8) {
    expanded =
        object::ExpandBlocks(image, prepared ? *prepared : image.source_mips);
    prepared = &expanded;
  }
  const auto bytes = prepared ? pipeline_detail::BufferBytes(*prepared)
                              : material::MipBytes(image);
  bgfx::TextureInfo info{};
  bgfx::calcTextureSize(info, width, height, 1, image.cube, true, 1, format);
  if (info.storageSize != bytes)
    throw std::length_error("Material layout disagrees with bgfx");
  const bgfx::Memory* buffer;
  if (prepared)
    buffer = pipeline_detail::SubmitBytes(*prepared, true);
  else {
    buffer = bgfx::alloc(bytes);
    material::WriteMips(image, {buffer->data, bytes});
  }
  auto fresh =
      image.cube
          ? bgfx::createTextureCube(width, true, 1, format, 0, buffer)
          : bgfx::createTexture2D(width, height, true, 1, format, 0, buffer);
  if (!bgfx::isValid(fresh))
    throw std::runtime_error("Material allocation failed");
  Clear();
  handle_ = fresh;
  w_ = width;
  h_ = height;
  format_ = bgfx::TextureFormat::Count;
}

}  // namespace anydiva
