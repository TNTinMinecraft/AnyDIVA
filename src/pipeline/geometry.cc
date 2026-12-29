#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

#include "actors/assets.h"
#include "media/media.h"
#include "pipeline/mip_chain.h"
#include "pipeline/upload.h"
#include "resources/texture_mips.h"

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

// bgfx 的缓冲长度采用 32 位字节数。先校验再缩窄，避免网格过大时截断写入。
template <class T>
uint32_t BufferBytes(const std::vector<T>& values) {
  if (values.size() > std::numeric_limits<uint32_t>::max() / sizeof(T))
    throw std::length_error("Geometry exceeds backend limits");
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

void VideoFrame::Upload(const Movie& frame) {
  const int w = frame.width, h = frame.height, cw = (w + 1) / 2,
            ch = (h + 1) / 2;
  const size_t luma = size_t(w) * h, uv = size_t(cw) * ch;
  if (w <= 0 || h <= 0 || frame.pixels.size() != luma + 2 * uv)
    throw std::runtime_error("Invalid I420 video frame");
  const auto* data = frame.pixels.data();
  y.UpdatePlane(w, h, data);
  u.UpdatePlane(cw, ch, data + luma);
  v.UpdatePlane(cw, ch, data + luma + uv);
  chroma = frame.chroma;
  full_range = frame.full_range;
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
  const auto bytes =
      prepared ? BufferBytes(*prepared) : material::MipBytes(image);
  bgfx::TextureInfo info{};
  bgfx::calcTextureSize(info, width, height, 1, image.cube, true, 1, format);
  if (info.storageSize != bytes)
    throw std::length_error("Material layout disagrees with bgfx");
  const bgfx::Memory* buffer;
  if (prepared)
    buffer = SubmitBytes(*prepared, true);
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

void Geometry::UpdateImages(const StageScene& scene) const {
  for (size_t id = scene.dynamic_start; id < scene.images.size(); ++id) {
    const auto& src = scene.images[id];
    if (src.revision == revision_[id])
      continue;
    images_[id].Update(src);
    revision_[id] = src.revision;
  }
}

bool Geometry::Draw::Upload(const SceneBatch& batch, bool pose_changed,
                            bool ft_tights) const {
  if (!bgfx::isValid(dynamic))
    return false;
  const bool weave = ft_tights && !batch.weave_bend.empty() &&
                     batch.weave_bend.size() == batch.vertices.size();
  if (!pose_changed && uploaded == batch.vertex_revision &&
      uploaded_weave == weave)
    return weave;
  auto* copy = bgfx::copy(batch.vertices.data(), BufferBytes(batch.vertices));
  // CPU 仍保留实际透明度供检查和阴影判定。4D9DA0 在整组结束后统一混色，
  // 网格内部只能使用原始材质与顶点遮罩，否则眼睛、发片和袖口会重复淡出。
  if (batch.alpha_order.queue && batch.alpha_order.opacity > 0.f) {
    auto* vertices = reinterpret_cast<SceneVertex*>(copy->data);
    for (size_t k = 0; k < batch.vertices.size(); ++k)
      vertices[k].color[3] /= batch.alpha_order.opacity;
  }
  // FT 从 COLOR0.r 读取衣料弯曲度。只改上传副本，暂停时从 FT 切回 MM 仍能恢复原色。
  if (weave) {
    auto* vertices = reinterpret_cast<SceneVertex*>(copy->data);
    for (size_t k = 0; k < batch.weave_bend.size(); ++k)
      vertices[k].color[0] = batch.weave_bend[k];
  }
  bgfx::update(dynamic, 0, copy);
  uploaded = batch.vertex_revision;
  uploaded_weave = weave;
  return weave;
}

Geometry::Draw::~Draw() {
  if (bgfx::isValid(vertices))
    bgfx::destroy(vertices);
  if (bgfx::isValid(dynamic))
    bgfx::destroy(dynamic);
  if (bgfx::isValid(indices))
    bgfx::destroy(indices);
}

void Geometry::Draw::Allocate(SceneBatch& source, bool dynamic_mesh,
                              const bgfx::VertexLayout& layout,
                              bool take_buffers) {
  if (source.vertices.empty() || source.indices.empty())
    return;
  if (dynamic_mesh || source.vertex_revision) {
    // 静态舞台使用上传时的包围盒。动态演员可能在后续帧才第一次进入透明队列。
    // 演员和道具的 CompactVertices 已按子网格压紧顶点，舞台 Morph 仍需检查索引子集。
    if (!source.reflection_only)
      blend_vertices.Init(source, dynamic_mesh);
    BufferBytes(source.vertices);
    dynamic = bgfx::createDynamicVertexBuffer(uint32_t(source.vertices.size()),
                                              layout);
  } else {
    bounds.Init(source);
    vertices = bgfx::createVertexBuffer(
        SubmitBytes(source.vertices, take_buffers), layout);
  }
  indices = bgfx::createIndexBuffer(SubmitBytes(source.indices, take_buffers),
                                    BGFX_BUFFER_INDEX32);
  if (!bgfx::isValid(indices) ||
      (!bgfx::isValid(vertices) && !bgfx::isValid(dynamic)))
    throw std::runtime_error("Geometry allocation failed");
}

Geometry::Geometry(const StageScene& model)
    : draws_(model.batches.size()), images_(model.images.size()) {
  layout_.begin()
      .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
      .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
      .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
      .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Float)
      .add(bgfx::Attrib::TexCoord1, 2, bgfx::AttribType::Float)
      .add(bgfx::Attrib::Tangent, 4, bgfx::AttribType::Int16, true)
      .end();
  static_assert(sizeof(SceneVertex) == 64);
  revision_.resize(images_.size());
}

Geometry::Geometry(StageScene& model, bool dynamic) : Geometry(model) {
  for (size_t i = 0; i < images_.size(); ++i) {
    if (model.images[i].revision)
      continue;
    images_[i].UploadMaterial(model.images[i]);
  }
  for (size_t i = 0; i < draws_.size(); ++i) {
    draws_[i].Allocate(model.batches[i], dynamic, layout_, false);
  }
  // 全部成功后才归还 CPU 数组。中途失败时，调用方可以用同一场景重试上传。
  for (auto& image : model.images)
    if (!image.revision) {
      std::vector<uint8_t>().swap(image.rgba);
      std::vector<uint8_t>().swap(image.source_mips);
    }
  for (size_t i = 0; i < draws_.size(); ++i) {
    auto& src = model.batches[i];
    if (bgfx::isValid(draws_[i].vertices))
      std::vector<SceneVertex>().swap(src.vertices);
    if (bgfx::isValid(draws_[i].indices))
      std::vector<uint32_t>().swap(src.indices);
  }
}

GeometryUpload::GeometryUpload(StageScene& model, bool dynamic_mesh,
                               const std::atomic_bool& cancelled)
    : GeometryUpload(model, dynamic_mesh,
                     material::PrepareMips(model, cancelled)) {
}

GeometryUpload::GeometryUpload(StageScene& model, bool dynamic_mesh,
                               material::MipBuffers&& prepared)
    : scene_(model), dynamic_(dynamic_mesh), materials_(std::move(prepared)) {
  if (materials_.size() != scene_.images.size())
    throw std::logic_error("Prepared texture count mismatch");
}

std::unique_ptr<Geometry> GeometryUpload::Advance(Clock::time_point deadline,
                                                  std::size_t byte_budget) {
  if (complete_)
    throw std::logic_error("Geometry already submitted");
  if (!gpu_)
    gpu_.reset(new Geometry(scene_));
  // makeRef 的 CPU 提交很快，单看时钟会把大量字节塞到渲染线程。大于单帧预算的
  // 独立纹理仍可独占一帧，其余数据顺延，避免大图永远得不到提交机会。
  std::size_t submitted = 0;
  auto fits = [&](std::size_t bytes) {
    if (submitted &&
        (submitted >= byte_budget || bytes > byte_budget - submitted))
      return false;
    submitted += bytes;
    return true;
  };
  while (image_ < materials_.size()) {
    if (!fits(materials_[image_].size()))
      return {};
    gpu_->images_[image_].UploadMaterial(scene_.images[image_],
                                         &materials_[image_]);
    ++image_;
    if (Clock::now() >= deadline)
      return {};
  }
  while (draw_ < gpu_->draws_.size()) {
    auto& batch = scene_.batches[draw_];
    if (!fits(batch.vertices.size() * sizeof(SceneVertex) +
              batch.indices.size() * sizeof(uint32_t)))
      return {};
    gpu_->draws_[draw_].Allocate(scene_.batches[draw_], dynamic_, gpu_->layout_,
                                 true);
    ++draw_;
    if (Clock::now() >= deadline)
      return {};
  }
  complete_ = true;
  return std::move(gpu_);
}

void Geometry::Retain(Geometry& previous, const CastReuse& reuse) noexcept {
  // 目标中的对应槽位由构造器留空。一起转移缓冲与上传版本，回滚时可按反向索引原位换回。
  for (size_t i = 0; i < reuse.batches.size(); ++i) {
    const auto j = reuse.batches[i];
    if (j == SIZE_MAX)
      continue;
    auto& src = previous.draws_[i];
    auto& dst = draws_[j];
    std::swap(dst.vertices, src.vertices);
    std::swap(dst.dynamic, src.dynamic);
    std::swap(dst.indices, src.indices);
    std::swap(dst.bounds, src.bounds);
    std::swap(dst.blend_vertices, src.blend_vertices);
    std::swap(dst.uploaded, src.uploaded);
    std::swap(dst.uploaded_weave, src.uploaded_weave);
  }
  for (size_t i = 0; i < reuse.images.size(); ++i) {
    const auto j = reuse.images[i];
    if (j == SIZE_MAX)
      continue;
    images_[j].swap(previous.images_[i]);
    std::swap(revision_[j], previous.revision_[i]);
  }
}

}  // namespace anydiva
