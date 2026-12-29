#include <algorithm>
#include <bit>
#include <cmath>
#include <mutex>
#include <set>

#include "resources/a3da.h"
#include "resources/asset_io.h"
#include "resources/object_set.h"
#include "resources/texture_mips.h"
#include "scene/capture_sizes.h"
#include "scene/stage_memory.h"

namespace anydiva {
namespace a3da {
namespace {
using Directory = std::unordered_map<object::Word, std::string>;

/// 45DD90 从子网格取球心，45EEC0 的前置队列使用父网格半径。
/// 资源未填写球界或半径非法时留空，避免原点或非有限值破坏透明层次。
std::optional<StageBlendBounds> ReadBlendBounds(const object::Reader& src,
                                                std::size_t mesh,
                                                std::size_t sub,
                                                unsigned attributes) {
  StageBlendBounds bounds;
  for (int i = 0; i < 3; ++i) {
    bounds.center[i] = std::bit_cast<float>(src.U(sub + 4 + 4 * i));
    if (!std::isfinite(bounds.center[i]))
      return std::nullopt;
  }
  const float radius = std::bit_cast<float>(src.U(sub + 16));
  if (!std::isfinite(radius) || radius <= 0)
    return std::nullopt;
  bounds.sort_by_radius = (attributes & 4u) != 0;
  if (bounds.sort_by_radius) {
    bounds.mesh_radius = std::bit_cast<float>(src.U(mesh + 16));
    if (!std::isfinite(bounds.mesh_radius) || bounds.mesh_radius <= 0)
      return std::nullopt;
  }
  return bounds;
}

// 舞台材质每个纹理槽的 +24 存储行主序 4×4 矩阵。常量缓冲 cb2[22:23]
// 取两行的 x、y、w 分量乘以 (u,v,1)。仅使用实际选中的主图，不影响角色或副图。
void BindBaseUv(SceneBatch& batch, object::Reader src, std::size_t sub,
                object::Word texture) {
  const auto index = src.U(sub + 20);
  if (texture == object::kNoImage || index >= src.U(32))
    return;
  const auto material = src.U(36) + std::size_t(index) * 1200;
  for (std::size_t i = 0; i < 8; ++i) {
    const auto slot = material + 20 + i * 120;
    if ((src.U(slot + 8) & 15) != 1 || src.U(slot + 4) != texture)
      continue;
    const auto matrix = slot + 24;
    const std::array uv{src.Real(matrix),      src.Real(matrix + 4),
                        src.Real(matrix + 12), src.Real(matrix + 16),
                        src.Real(matrix + 20), src.Real(matrix + 28)};
    if (uv != SceneSurface{}.uv && src.Real(matrix + 60) == 1.f &&
        std::all_of(uv.begin(), uv.end(),
                    [](float x) { return std::isfinite(x); }))
      batch.surfaces.emplace_back().uv = uv;
    return;
  }
}

// Object sets use numeric texture IDs. The animation and capture scripts
// name those textures, and patches may replace individual directory rows.
std::shared_ptr<const Directory> TextureNames(const Rom& rom) {
  static std::mutex mutex;
  static std::shared_ptr<const Directory> cached;
  static std::map<fs::path, fs::file_time_type> previous;
  std::map<fs::path, fs::file_time_type> stamps;
  auto paths = TablePaths(rom, "objset/tex_db.bin");
  for (auto& path : paths) {
    std::error_code ec;
    stamps[path] = AssetTime(path, ec);
  }
  std::lock_guard lock(mutex);
  if (cached && previous == stamps)
    return cached;
  auto names = std::make_shared<Directory>();
  for (auto& path : paths) {
    try {
      auto bytes = object::ReadFile(path, 32u << 20);
      object::Reader dir{bytes};
      auto count = dir.U(0), offset = dir.U(4);
      dir.At(offset, std::size_t(count) * 8);
      for (std::size_t i = 0; i < count; ++i) {
        auto at = offset + 8 * i;
        if (auto pos = dir.U(at + 4))
          (*names)[dir.U(at)] = Upper(dir.Name(pos));
      }
    } catch (const std::runtime_error&) {
      // Texture names are optional. Keep static numeric bindings.
    }
  }
  previous = std::move(stamps);
  return cached = std::move(names);
}

bool Numbered(Text name) {
  return name.size() > 3 &&
         name.substr(name.size() - 3).find_first_not_of("0123456789") ==
             Text::npos;
}

// 动画循环里，大纹理重新解压并上传的代价更高。优先回收相同尺寸的槽，避免 bgfx 销毁再建。
// 每 256 KiB 记三次采样，同尺寸少付同等代价。停用满 24 次采样后只按最近使用时间排序。
std::uint64_t Retention(const SceneImage& image,
                        const StageTextures::Frame& frame,
                        std::uint64_t generation) {
  if (!image.last_use || generation - image.last_use >= 24)
    return image.last_use;
  const bool resize =
      image.width != int(frame.width) || image.height != int(frame.height);
  return image.last_use + image.rgba.size() * 3 / (256u << 10) +
         (resize ? 3 : 0);
}
}  // namespace

void StageTextures::Reserve(StageScene& scene) const {
  if (frames.empty())
    return;
  std::vector<std::size_t> costs;
  for (auto& [_, f] : frames)
    costs.push_back(std::size_t(f.width) * f.height * 4);
  std::sort(costs.rbegin(), costs.rend());
  costs.resize(std::min<std::size_t>(32, costs.size()));
  scene.dynamic_start = scene.images.size();
  scene.stream_bytes = compressed_bytes;
  for (auto cost : costs) {
    scene.images.push_back({1, 1, {0, 0, 0, 0}, 1});
    scene.stream_bytes += cost;
  }
}

int StageTextures::Sample(StageScene& scene, std::uint64_t generation,
                          const std::string& name, int index) const {
  if (frames.empty() || index < 0 || index > 999 || !Numbered(name))
    return -1;
  auto key = name.substr(0, name.size() - 3) + Id3(index);
  if (key == name)
    return -1;
  auto frame = frames.find(key);
  if (frame == frames.end())
    return -1;
  const auto& f = frame->second;
  std::size_t slot = SIZE_MAX;
  std::uint64_t lowest = 0;
  for (auto i = scene.dynamic_start; i < scene.images.size(); ++i) {
    auto& image = scene.images[i];
    if (image.name == key) {
      image.last_use = generation;
      return int(i);
    }
    // 本帧已有材质引用的槽不得覆盖，包括跨图层复用的贴图。
    if (image.last_use >= generation)
      continue;
    const auto score = Retention(image, f, generation);
    if (slot == SIZE_MAX || score < lowest) {
      slot = i;
      lowest = score;
    }
  }
  if (slot == SIZE_MAX)
    return -1;
  object::Builder decoder;
  try {
    decoder.Image(0, f.width, f.height, f.format, f.bytes);
  } catch (const std::runtime_error&) {
    return -1;
  }
  if (decoder.scene.images.empty())
    return -1;
  auto& next = decoder.scene.images.front();
  next.revision = scene.images[slot].revision + 1;
  next.name = std::move(key);
  next.last_use = generation;
  scene.images[slot] = std::move(next);
  return int(slot);
}

namespace {
using object::ObjectFiles;
using object::Word;

/// 完整的 BC 链可直接上传。不能把 BC2 或单通道纹理误交给同样块大小的格式。
MipFormat PackedFormat(Word format) {
  switch (format) {
    case 6:
      return MipFormat::kBc1;
    case 9:
      return MipFormat::kBc3;
    case 11:
      return MipFormat::kBc5;
    default:
      return MipFormat::kRgba8;
  }
}

/// 合并其他物件时可能切换共享纹理库。只在本次加载期间保留已绑定的压缩数据，
/// 不借用原归档的地址。大于暂存预算的链从更低的有效层级开始读取。
bool CollectPacked(StageDetail& detail, Word id, ObjectFiles::Mip mip,
                   const SceneImage& base) {
  constexpr std::size_t kPendingLimit = 128u << 20;
  const auto format = PackedFormat(mip.format);
  const auto limit = std::min(detail.limit, kPendingLimit);
  // 不支持的格式仍走后台 RGBA 预算路径，避免在主线程上临时展开整条高分辨率链。
  if (!detail.formats.CanPack(format) || detail.compressed_bytes >= limit ||
      mip.first >= mip.levels ||
      mip.levels - mip.first != std::bit_width(std::max(mip.width, mip.height)))
    return false;
  try {
    while (mip.width >= unsigned(base.width) &&
           mip.height >= unsigned(base.height) && mip.width % 4 == 0 &&
           mip.height % 4 == 0) {
      SceneImage chain{int(mip.width), int(mip.height), {}};
      chain.source_levels = std::uint8_t(mip.levels - mip.first);
      chain.mip_format = format;
      if (object::SourceMipBytes(chain) <= limit - detail.compressed_bytes) {
        object::ReadSourceMips(mip, chain);
        detail.compressed_bytes += chain.source_mips.size();
        detail.packed.emplace(id, std::move(chain));
        return true;
      }
      mip.data = mip.Level(1);
      ++mip.first;
      mip.width /= 2;
      mip.height /= 2;
    }
  } catch (const std::runtime_error&) {
    // 不完整的可选层不应使已经成功解码的基础贴图失效。
  }
  return false;
}

/// 在已有预算内选择尽可能大的原始层级。仅复制完整链的后缀，
/// 保留已有槽号、纹理名和 ROM 标识。上传时才在不支持 BC 的后端逐级展开。
std::size_t UsePackedLevels(SceneImage& image, const SceneImage& chain,
                            std::size_t allowance) {
  const auto before = stage_memory::TextureBytes(image);
  int width = chain.width, height = chain.height;
  auto levels = chain.source_levels;
  std::size_t offset = 0;
  while (width >= image.width && height >= image.height && width % 4 == 0 &&
         height % 4 == 0) {
    const auto bytes = chain.source_mips.size() - offset;
    if (bytes <= before + allowance) {
      if (image.mip_format != MipFormat::kRgba8 && width == image.width &&
          height == image.height)
        break;
      image.source_mips.assign(chain.source_mips.begin() + offset,
                               chain.source_mips.end());
      image.source_levels = levels;
      image.mip_format = chain.mip_format;
      image.width = width;
      image.height = height;
      std::vector<std::uint8_t>().swap(image.rgba);
      return bytes;
    }
    offset += object::LevelBytes(width, height, chain.mip_format);
    --levels;
    width /= 2;
    height /= 2;
  }
  return before;
}

/// 先收回压缩节省的空间，再分配升级预算。已有舞台超出预取份额时，
/// 只能使用自身节省的字节，不能再挤占外部物件和相邻舞台的份额。
void ApplyPacked(const StageDetail& detail, StageScene& scene,
                 const std::atomic_bool* stop, std::size_t& used) {
  if (detail.packed.empty())
    return;
  const auto limit = std::max(used, detail.limit);
  for (bool upgrade : {false, true}) {
    for (auto& image : scene.images) {
      CheckLoadCancelled(stop);
      if (image.cube || image.revision ||
          (image.rgba.empty() && image.source_mips.empty()))
        continue;
      auto it = detail.packed.find(image.rom_texture_id);
      if (it == detail.packed.end())
        continue;
      const auto& chain = it->second;
      try {
        if (!detail.formats.CanPack(chain.mip_format) ||
            chain.source_mips.size() != object::SourceMipBytes(chain))
          continue;
      } catch (const std::runtime_error&) {
        continue;
      }
      const auto before = stage_memory::TextureBytes(image);
      const auto after =
          UsePackedLevels(image, chain, upgrade ? limit - used : 0);
      used = used - before + after;
    }
  }
}

/// 保留短纹理序列原有的槽位和分辨率。普通静态贴图优先读取原生压缩链。
/// 缺失完整链时仍可使用已验证过的上一层纹理，再从该层生成较小 mip。
void CollectDetail(StageDetail& detail, const object::Builder& builder,
                   const ObjectFiles& own, const ObjectFiles* shared,
                   const std::map<std::string, std::vector<Word>>& sequences,
                   const std::atomic_bool* stop) {
  constexpr std::size_t kSingleLevelLimit = 48u << 20;
  if (!detail.limit)
    return;
  std::set<Word> animated;
  for (const auto& [_, group] : sequences)
    if (group.size() > 1)
      animated.insert(group.begin(), group.end());
  std::map<Word, ObjectFiles::Mip> levels;
  own.Textures(levels, 2048 * 2048);
  if (shared)
    shared->Textures(levels, 2048 * 2048);
  for (const auto& [id, index] : builder.textures) {
    CheckLoadCancelled(stop);
    if (animated.contains(id) || detail.frames.contains(id) ||
        detail.packed.contains(id))
      continue;
    const auto& image = builder.scene.images[index];
    auto it = levels.find(id);
    if (it == levels.end())
      continue;
    auto m = it->second;
    if (CollectPacked(detail, id, m, image) ||
        detail.compressed_bytes >= kSingleLevelLimit ||
        builder.bytes >= detail.limit)
      continue;
    try {
      while (m.width > image.width * 2u && m.height > image.height * 2u) {
        m.data = m.Level(1);
        ++m.first;
        m.width /= 2;
        m.height /= 2;
      }
    } catch (const std::runtime_error&) {
      continue;
    }
    if (m.width != image.width * 2u || m.height != image.height * 2u ||
        m.data.size() > kSingleLevelLimit - detail.compressed_bytes)
      continue;
    detail.compressed_bytes += m.data.size();
    detail.frames.emplace(
        id, StageTextures::Frame{
                m.width, m.height, m.format, {m.data.begin(), m.data.end()}});
  }
}
}  // namespace

void StageDetail::Apply(StageScene& scene, const std::atomic_bool* stop) const {
  if (frames.empty() && packed.empty())
    return;
  std::size_t used = stage_memory::Bytes(scene);
  ApplyPacked(*this, scene, stop, used);
  if (used >= limit)
    return;
  for (auto& image : scene.images) {
    CheckLoadCancelled(stop);
    if (image.cube || image.revision || image.rgba.empty())
      continue;
    auto it = frames.find(image.rom_texture_id);
    if (it == frames.end())
      continue;
    const auto& mip = it->second;
    if (mip.width != image.width * 2u || mip.height != image.height * 2u)
      continue;
    auto extra = stage_memory::ImageBytes(mip.width, mip.height) -
                 stage_memory::ImageBytes(image.width, image.height);
    if (extra > limit - used)
      continue;
    object::Builder decoder;
    try {
      decoder.Image(0, mip.width, mip.height, mip.format, mip.bytes);
    } catch (const std::runtime_error&) {
      continue;
    }
    if (decoder.scene.images.empty())
      continue;
    auto& next = decoder.scene.images.front();
    image.width = next.width;
    image.height = next.height;
    image.rgba = std::move(next.rgba);
    used += extra;
  }
}

StageMeshLoader::StageMeshLoader(const std::atomic_bool* stop,
                                 StageDetail* extra)
    : stop_(stop), extra_(extra) {
}

StageMeshLoader::~StageMeshLoader() = default;

StageScene StageMeshLoader::Load(const fs::path& path, const Rom* rom,
                                 StageTextures* textures, const Stage* stage,
                                 const std::set<std::string>* selected,
                                 const std::set<std::string>* shape_prefixes) {
  using namespace object;
  CheckLoadCancelled(stop_);
  Check(!path.empty() && Regular(path), "Missing or redirected stage archive");
  auto bank = BankFor(path).lexically_normal();
  // 切换库先释放旧字节，避免峰值同时保留两个共享包。若读取失败，下一次请求仍可重试。
  if (bank != bank_path_) {
    shared_.reset();
    bank_path_.clear();
  }
  Builder builder;
  ObjectFiles scene(path, stop_);
  std::map<Word, ObjectFiles::Mip> images;
  ObjectFiles::CubeMap cubes;
  scene.Textures(images, 512 * 512, &cubes);
  if (!bank.empty() && !shared_) {
    shared_ = std::make_unique<const ObjectFiles>(bank, stop_);
    bank_path_ = std::move(bank);
  }
  if (shared_)
    shared_->Textures(images, 512 * 512, &cubes);
  std::set<std::size_t> include;
  if (selected) {
    auto names = scene.Names();
    for (std::size_t i = 0; i < names.size(); ++i) {
      auto key = Upper(names[i]);
      if (selected->contains(key) ||
          (shape_prefixes && Numbered(key) &&
           shape_prefixes->contains(key.substr(0, key.size() - 3))))
        include.insert(i);
    }
    if (include.empty())
      return {};
  }
  auto names = rom ? TextureNames(*rom) : nullptr;
  std::map<std::string, std::vector<Word>> sequences;
  if (textures && names && !textures->patterns.empty()) {
    for (auto& name : textures->patterns)
      if (Numbered(name))
        sequences.try_emplace(name.substr(0, name.size() - 3));
    for (auto& [id, mip] : images) {
      auto found = names->find(id);
      if (found == names->end() || !Numbered(found->second))
        continue;
      auto group =
          sequences.find(found->second.substr(0, found->second.size() - 3));
      if (group != sequences.end())
        group->second.push_back(id);
    }
    // Keep the native 1024x512 detail in short alpha sequences.
    std::map<Word, ObjectFiles::Mip> detailed;
    for (auto& [_, group] : sequences)
      if (group.size() > 1 && group.size() <= 32) {
        if (detailed.empty()) {
          scene.Textures(detailed, 1024 * 512);
          if (shared_)
            shared_->Textures(detailed, 1024 * 512);
        }
        for (Word id : group)
          images.at(id) = detailed.at(id);
      }
  }

  struct Source {
    Reader object;
    std::size_t mesh, sub;
    int uv;
  };

  std::vector<Source> sources;
  scene.Meshes(
      [&](const Mesh& mesh, std::size_t, Reader object, std::size_t offset,
          std::size_t sub) {
        CheckLoadCancelled(stop_);
        auto count = builder.scene.batches.size();
        builder.Mesh(mesh);
        if (builder.scene.batches.size() != count)
          sources.push_back({object, offset, sub, mesh.uv_channel});
      },
      selected ? &include : nullptr, &images);
  for (Word id : builder.bindings) {
    CheckLoadCancelled(stop_);
    auto it = images.find(id);
    if (it == images.end())
      continue;
    auto& src = it->second;
    builder.Image(id, src.width, src.height, src.format, src.data);
  }
  // Keep all base textures and their original indices. Optional detail
  // maps use the remaining stage budget.
  auto detail = [&](Word id) -> int {
    if (auto known = builder.textures.find(id); known != builder.textures.end())
      return known->second;
    auto it = images.find(id);
    if (it == images.end())
      return -1;
    auto& src = it->second;
    if (builder.bytes + std::size_t(src.width) * src.height * 4 > (512u << 20))
      return -1;
    builder.Image(id, src.width, src.height, src.format, src.data);
    auto image = builder.textures.find(id);
    return image == builder.textures.end() ? -1 : image->second;
  };
  std::map<Word, int> decoded_cubes;
  auto cube = [&](Word id) -> int {
    if (auto found = decoded_cubes.find(id); found != decoded_cubes.end())
      return found->second;
    auto it = cubes.find(id);
    if (it == cubes.end() ||
        builder.bytes + std::size_t(it->second.size) * it->second.size * 24 >
            (512u << 20))
      return -1;
    auto image = extra_ ? ReadStageCube(it->second, extra_->formats)
                        : it->second.Decode();
    if (!image.cube)
      return -1;
    if (names && names->contains(id))
      image.name = names->at(id);
    builder.Reserve(image.rgba.size() + image.source_mips.size());
    builder.scene.images.push_back(std::move(image));
    return decoded_cubes[id] = int(builder.scene.images.size() - 1);
  };
  for (std::size_t i = 0; i < sources.size(); ++i) {
    CheckLoadCancelled(stop_);
    auto& src = sources[i];
    auto& batch = builder.scene.batches[i];
    // 网格记录的第 120 字节是显示属性，与子网格的透明混合标志独立。
    const auto attributes = src.object.U(src.mesh + 120);
    batch.axial_billboard = (attributes & 2u) != 0;
    batch.camera_billboard = (attributes & 8u) != 0;
    batch.stage_blend =
        ReadBlendBounds(src.object, src.mesh, src.sub, attributes);
    Material(batch, src.object, src.sub, src.uv, detail, cube);
    BindBaseUv(batch, src.object, src.sub, builder.bindings[i]);
    auto& mat = batch.material;
    if (mat.second_image < 0 && mat.opacity_image < 0)
      continue;
    const auto offset = src.object.U(src.mesh + 56 + 4 * mat.secondary_uv);
    if (!offset) {
      mat.second_image = mat.opacity_image = -1;
      continue;
    }
    auto coords = src.object.At(offset, batch.vertices.size() * sizeof(V2));
    for (std::size_t j = 0; j < batch.vertices.size(); ++j) {
      V2 uv;
      std::memcpy(uv.data(), coords.data() + j * sizeof(V2), sizeof(V2));
      batch.vertices[j].u2 = uv[0];
      batch.vertices[j].v2 = uv[1];
    }
  }
  if (stage) {
    auto lens = [&](int id) { return id > 0 ? detail(Word(id)) : -1; };
    builder.scene.halo_image = lens(stage->lens[0]);
    builder.scene.streak_image = lens(stage->lens[1]);
    builder.scene.ghost_image = lens(stage->lens[2]);
  }
  if (rom && !selected) {
    auto file = rom->Local("objset/effcmn.farc");
    if (Regular(file))
      try {
        ObjectFiles common(file, stop_);
        std::map<Word, ObjectFiles::Mip> sun;
        common.Textures(sun);
        if (auto it = sun.find(4549); it != sun.end()) {
          auto& mip = it->second;
          builder.Image(4549, mip.width, mip.height, mip.format, mip.data);
          if (builder.textures.contains(4549))
            builder.scene.sun_image = builder.textures.at(4549);
        }
      } catch (const std::runtime_error&) {
        // A missing optional common bank leaves the sun disabled.
      }
  }
  for (auto& [id, index] : builder.textures) {
    auto& image = builder.scene.images[index];
    image.rom_texture_id = id;
    if (names) {
      if (auto n = names->find(id); n != names->end())
        image.name = n->second;
    }
  }
  for (auto& [_, group] : sequences) {
    CheckLoadCancelled(stop_);
    if (group.size() < 2 ||
        std::none_of(group.begin(), group.end(), [&](Word id) {
          return builder.textures.contains(id) &&
                 textures->patterns.contains(names->at(id));
        }))
      continue;
    for (auto id : group) {
      auto& key = names->at(id);
      auto& mip = images.at(id);
      if (textures->frames.contains(key) ||
          mip.width * mip.height > 1024 * 512 ||
          textures->compressed_bytes + mip.data.size() > (192u << 20))
        continue;
      textures->compressed_bytes += mip.data.size();
      textures->frames.emplace(
          key, StageTextures::Frame{mip.width,
                                    mip.height,
                                    mip.format,
                                    {mip.data.begin(), mip.data.end()}});
    }
  }
  if (extra_)
    CollectDetail(*extra_, builder, scene, shared_.get(), sequences, stop_);
  return builder.Finish();
}
}  // namespace a3da

namespace {

// 与场景材质使用相同的 tex_db 覆盖次序。只索引当前曲目的六个目标。
std::map<object::Word, int> CaptureSlots(const Rom& rom, const Song& song) {
  std::map<object::Word, int> slots;
  std::map<std::string, int> wanted;
  for (std::size_t slot = 0; slot < song.frame_textures.size(); ++slot)
    if (!song.frame_textures[slot].empty())
      wanted.emplace(a3da::Upper(song.frame_textures[slot]), int(slot));
  if (wanted.empty())
    return slots;
  const auto names = a3da::TextureNames(rom);
  for (const auto& [id, name] : *names)
    if (const auto it = wanted.find(name); it != wanted.end())
      slots.emplace(id, it->second);
  return slots;
}

}  // namespace

FrameSizes ReadCaptureSizes(const Rom& rom, const Song& song,
                            const std::atomic_bool* stop) {
  FrameSizes result{};
  CheckLoadCancelled(stop);
  const auto slots = CaptureSlots(rom, song);
  if (slots.empty())
    return result;

  // 不重复读取同一场的别名与共用纹理库。只保留原始 TXP 第一级宽高，
  // 不解析网格、不展开像素，也不受本场纹理预算选择的较小 mip 影响。
  std::set<std::filesystem::path> archives;
  for (const auto& [index, stage] : song.fields) {
    CheckLoadCancelled(stop);
    if (stage.empty())
      continue;
    const auto path = rom.StagePath(stage);
    if (path.empty() || !archives.insert(path).second)
      continue;
    if (auto bank = object::BankFor(path); !bank.empty())
      archives.insert(std::move(bank));
  }
  // 同一套取景槽也可供道具材质使用。与 PropTracks 共用 ITMPV 物件集命名。
  if (const auto* items = rom.FindObjectSet("ITMPV" + a3da::Id3(song.id))) {
    const auto& file = items->archive.empty() ? items->obj : items->archive;
    if (!file.empty()) {
      const auto path = rom.Local("objset/" + file);
      if (object::Regular(path))
        archives.insert(path);
    }
  }
  for (const auto& path : archives) {
    CheckLoadCancelled(stop);
    try {
      const object::ObjectFiles files(path, stop);
      std::map<object::Word, object::ObjectFiles::Mip> images;
      files.Textures(images, 16384u * 16384u);
      for (const auto& [id, slot] : slots) {
        const auto it = images.find(id);
        if (it == images.end())
          continue;
        const auto& image = it->second;
        auto& size = result[slot];
        // 场内占位图和共享库可能同名，沿用材质解码优先较大原图的规则。
        if (image.area > static_cast<unsigned>(size.width * size.height))
          size = {static_cast<int>(image.width),
                  static_cast<int>(image.height)};
      }
    } catch (const std::runtime_error&) {
      // 取景元数据可选，损坏的包仍交给实际场次加载器报告。取消异常继续上抛。
    }
  }
  CheckLoadCancelled(stop);
  return result;
}

void BindPropCaptures(const Rom& rom, const Song& song, StageScene& scene,
                      const std::map<std::uint64_t, int>& images) {
  std::map<int, int> bindings;
  for (const auto& [id, slot] : CaptureSlots(rom, song))
    if (const auto it = images.find(id); it != images.end())
      bindings.emplace(it->second, slot);
  if (bindings.empty())
    return;
  const auto bind = [&](int image, int& slot) {
    if (const auto it = bindings.find(image); it != bindings.end())
      slot = it->second;
  };
  for (auto& batch : scene.batches) {
    if (!batch.is_prop)
      continue;
    auto& m = batch.material;
    bind(batch.image, m.frame_slot);
    bind(m.second_image, m.second_frame_slot);
    bind(m.opacity_image, m.opacity_frame_slot);
  }
}

StageScene StageScene::Load(const std::filesystem::path& path) {
  return a3da::StageMeshLoader{}.Load(path, nullptr, nullptr);
}
}  // namespace anydiva
