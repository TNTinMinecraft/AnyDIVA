#include "actors/model.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <span>

#include "actors/costume.h"
#include "actors/costume_swaps.h"
#include "actors/shirt.h"
#include "animation/motion.h"
#include "physics/physics_skin.h"
#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/object_set.h"
#include "resources/rom.h"
#include "resources/texture_mips.h"
#include "sprites/sprites.h"

namespace anydiva {

// obj_db 引用低 16 位为库内编号，不是对象排列次序。OBJ +24 的 u32 表
// 与 +20 的名称表逐项对应。缺表、越界或编号重复均不能证明使用的是同一个物件。
std::optional<std::size_t> costume_swaps::UniqueObjectIndex(
    std::span<const std::uint8_t> obj, std::uint16_t id) {
  const object::Reader file{obj};
  if (obj.size() < 28 || file.U(0) != 0x05062500 || id == UINT16_MAX)
    return {};
  const auto count = file.U(4);
  const std::size_t table = file.U(24);
  if (count > 65536 || table < 36 || table > obj.size() ||
      count > (obj.size() - table) / 4)
    return {};
  std::optional<std::size_t> index;
  for (std::size_t i = 0; i < count; ++i) {
    if (file.U(table + i * 4) != id)
      continue;
    if (index)
      return {};
    index = i;
  }
  return index;
}

namespace {
namespace fs = std::filesystem;
using namespace rig;
using costume_swaps::BankPath;
using object::Check;
using object::Lower;
using object::ObjectFiles;
using object::Word;
using TextureMap = std::map<Word, ObjectFiles::Mip>;

// 角色主贴图有原生 2048² 层，MM 发色固定从原图的第三级采样。
constexpr Word kActorTexturePixels = 2048 * 2048;

// ROM 对象名仅对 ASCII 折叠大小写，不依赖系统区域设置。
std::string Upper(std::string s) {
  for (char& c : s)
    if (c >= 'a' && c <= 'z')
      c -= 32;
  return s;
}

// 0x4E6A20 → 0x182D8F20 把 25 种服装 sub_id 转成运行时对象位置。
// 身体、发型和附件各占一个位置，同一对象的材质分批必须一起显隐。
int RuntimePart(int slot) {
  constexpr std::array<int, 25> kPositions{18, 15, -1, -1, 19, -1, 22, -1, 20,
                                           -1, 16, -1, -1, -1, -1, -1, 21, -1,
                                           -1, 17, -1, -1, -1, -1, -1};
  // 基础头模与手部另行装配。当前 ROM 中 24 的实体对象均使用 rpk=1，
  // 14 是首个从位置 23 分配的单对象（0x4E62DF、0x4E700F）。
  if (slot == 24)
    return 1;
  if (slot == 14)
    return 23;
  return static_cast<unsigned>(slot) < kPositions.size() ? kPositions[slot]
                                                         : -1;
}

// force_item 仅覆盖本物件包，其他服装中同名材质仍使用各自的着色器。
std::set<std::string> ItemOverrides(const Rom& rom, const fs::path& path) {
  std::set<std::string> result;
  std::string stem = Lower(path.stem().string());
  if (stem.ends_with("_obj"))
    stem.resize(stem.size() - 4);
  auto folder = rom.Local("material_adjust_param/" + stem);
  if (!AssetIsDirectory(folder))
    return result;
  for (const auto& p : AssetFiles(folder)) {
    if (Lower(p.extension().string()) != ".txt" || !object::Regular(p) ||
        AssetSize(p) > 65536)
      continue;
    AssetInput input(p);
    std::string line;
    while (std::getline(input, line)) {
      auto first = line.find_first_not_of(" \t");
      if (first == line.npos)
        continue;
      auto space = line.find_first_of(" \t", first);
      if (space == line.npos ||
          Lower(line.substr(first, space - first)) != "force_item")
        continue;
      auto value = line.find_first_not_of(" \t", space);
      if (value != line.npos && line[value] == '1' &&
          line.find_first_not_of(" \t\r", value + 1) == line.npos) {
        result.insert(Lower(p.stem().string()));
        break;
      }
    }
  }
  return result;
}

// 辅助骨找不到已知祖先时，根据衣物名称和绑定中心（米）近似选择身体挂点。
int Anchor(const std::string& name, const std::string& part, Vec p) {
  auto has = [&](const char* s) { return name.find(s) != std::string::npos; };
  bool right = has("_r_") || (!has("_l_") && p.x < 0);
  int arm = right ? 143 : 107, leg = right ? 186 : 179;
  if (has("kubi"))
    return 102;
  if (has("mune") || has("waki") || has("tie_") || has("collar") || has("cape"))
    return 9;
  if (has("kosi") || has("koshi") || has("skirt") || has("coat") || has("belt"))
    return 177;
  if (has("head") || has("kao") || has("mimi") || has("hair") || has("kami") ||
      has("atam") || has("eye") || has("matu") ||
      part.find("_atam_") != std::string::npos)
    return 13;
  if (has("toe_"))
    return leg + 4;
  if (has("asi_") || has("heel") || has("shoe"))
    return leg + 3;
  if (has("hiza") || has("sune"))
    return leg + 1;
  if (has("momo"))
    return leg;
  if (has("kata"))
    return arm;
  if (has("hiji") || has("ude_") || has("sleeve"))
    return arm + 1;
  if (has("_te_") || has("hand") || has("yubi"))
    return arm + 3;
  if (p.y < 1.03f)
    return 177;
  if (p.y > 1.31f)
    return 13;
  return std::abs(p.x) > .38f ? arm + 3 : 9;
}

using SkinReader = physics_detail::SkinReader;

// 读取对象自己的逆绑定矩阵。角色骨骼按名字映射到身体，挂件最多向上查找 64 级以防父链成环。
std::vector<ModelBone> Joints(const SkinReader& r, const std::string& uid,
                              const MotionPlayer* motion) {
  if (!r.skin)
    return {};
  size_t ids = r.U32(r.skin), bind = r.U32(r.skin + 4),
         names = r.U32(r.skin + 8);
  size_t count = r.U32(r.skin + 16), parents = r.U32(r.skin + 20);
  Check(count <= 8192, "Invalid bone count");
  r.Check(ids, count, 4);
  r.Check(bind, count, 64);
  r.Check(names, count, 4);
  if (parents)
    r.Check(parents, count, 4);
  std::map<Word, size_t> indices;
  std::vector<ModelBone> bones(count);
  for (size_t i = 0; i < count; ++i) {
    auto& b = bones[i];
    b.key = r.Name(names + 4 * i);
    b.inverse_bind = r.Matrix(bind + 64 * i);
    if (motion)
      b.id = motion->Find(b.key);
    else
      b.key = Upper(b.key);
    indices.emplace(r.U32(ids + 4 * i), i);
  }
  if (motion)
    for (size_t i = 0; i < count; ++i) {
      auto& b = bones[i];
      if (b.id >= 0)
        continue;
      size_t cur = i;
      if (parents && b.key.starts_with("j_"))
        for (int j = 0; j < 64; ++j) {
          auto it = indices.find(r.U32(parents + 4 * cur));
          if (it == indices.end() || it->second == cur)
            break;
          cur = it->second;
          if (bones[cur].id >= 0) {
            b.anchor = bones[cur].id;
            break;
          }
        }
      if (b.anchor < 0)
        b.anchor = Anchor(b.key, uid, Pos(Inverse(b.inverse_bind)));
    }
  return bones;
}

// 每顶点最多四个有效权重，归一化后使用局部骨骼索引。刚体或全零权重绑定到第零项。
Weight SkinWeight(const SkinReader& r, size_t weights, size_t rows,
                  size_t vertex, const std::vector<uint16_t>& palette) {
  Weight w;
  float sum = 0;
  if (!palette.empty())
    for (int k = 0; k < 4; ++k) {
      float amount = r.Number(weights + 16 * vertex + 4 * k);
      if (!(amount > 0))
        continue;
      // ROM 记录着色器常量的首行号，每个骨骼矩阵连续占三行。
      float slot = r.Number(rows + 16 * vertex + 4 * k) / 3.f;
      Check(slot >= 0 && slot < palette.size() && slot == std::floor(slot),
            "Invalid local bone index");
      w.joint[k] = palette[size_t(slot)];
      w.amount[k] = amount;
      sum += amount;
    }
  if (sum > 0)
    for (float& a : w.amount)
      a /= sum;
  else
    w.amount[0] = 1;
  return w;
}

// 道具的多个子网格共用一份骨架。先按名称合并，再把本子网格的权重指向共享索引。
uint16_t PropIndex(std::vector<ModelBone>& list, const ModelBone& bone) {
  const auto it = std::find_if(list.begin(), list.end(), [&](const auto& b) {
    return b.key == bone.key;
  });
  auto index = size_t(it - list.begin());
  Check(index < 8192, "Prop palette too large");
  if (it == list.end())
    list.push_back(bone);
  return uint16_t(index);
}

// 骨骼调色板与权重表偏移只在当前子网格有效。CLS 使用模拟点，手持刚体由道具轨直接驱动。
struct SkinPalette {
  const ClothBinding* cloth{};
  size_t weights{}, rows{};
  std::vector<uint16_t> indices;
};

// 将子网格骨骼号映射到角色局部调色板或道具共享调色板，静态布片回退到腰部挂点。
SkinPalette ReadPalette(Part& part, const SkinReader& r, object::Reader obj,
                        size_t mesh, size_t sub,
                        std::span<const ModelBone> bones,
                        std::vector<ModelBone>* prop_joints,
                        const ClothBinding* binding, bool rigid,
                        std::string_view mesh_name) {
  SkinPalette palette;
  palette.cloth = binding;
  if (binding || rigid)
    return palette;
  size_t n = obj.U(sub + 32), offset = obj.U(sub + 36);
  palette.weights = obj.U(mesh + 80);
  palette.rows = obj.U(mesh + 84);
  if (n && offset && palette.weights && palette.rows && !bones.empty()) {
    Check(n <= 8192, "Invalid skin palette count");
    r.Check(r.object + offset, n, 2);
    palette.indices.reserve(n);
    for (size_t j = 0; j < n; ++j) {
      auto local = r.U16(r.object + offset + 2 * j);
      Check(local < bones.size(), "Missing palette bone");
      if (prop_joints)
        palette.indices.push_back(PropIndex(*prop_joints, bones[local]));
      else {
        palette.indices.push_back(uint16_t(j));
        part.bones.push_back(bones[local]);
      }
    }
  } else if (!prop_joints) {
    Check(mesh_name.starts_with("cloth_"), "Missing actor weights");
    auto it = std::find_if(bones.begin(), bones.end(), [](const auto& b) {
      return b.key == "kl_kosi_etc_wj";
    });
    Check(it != bones.end(), "Missing cloth anchor");
    part.bones.push_back(*it);
  }
  return palette;
}

// CLS 正反面及 UV 接缝处可能多个顶点指向同一模拟点，每个点只生成一个局部矩阵。
Weight ClothWeight(Part& part, const ClothBinding& binding, size_t vertex,
                   std::map<int, uint16_t>& points) {
  int point = binding.points.at(vertex);
  auto [it, fresh] = points.try_emplace(point, uint16_t(points.size()));
  if (fresh) {
    Check(points.size() <= size_t(std::numeric_limits<uint16_t>::max()) + 1,
          "Cloth palette too large");
    part.bones.push_back({binding.sheet + std::to_string(point), -1, 177});
  }
  return Weight{{it->second}, {1.f}};
}

// 不同子网格可能以不同调色板引用同一个顶点。按索引出现顺序压紧，每个原始顶点只读一次。
void CompactVertices(SceneBatch& batch, Part& part, const SkinReader& r,
                     const SkinPalette& palette,
                     std::span<const object::V2> secondary) {
  Check(secondary.empty() || secondary.size() == batch.vertices.size(),
        "Invalid secondary UV count");
  std::vector<Word> compact(batch.vertices.size(), UINT32_MAX);
  std::map<int, uint16_t> points;
  for (auto& index : batch.indices) {
    auto& next = compact.at(index);
    if (next == UINT32_MAX) {
      auto& v = batch.vertices[index];
      next = Word(part.rest.size());
      v.u2 = secondary.empty() ? v.u : secondary[index][0];
      v.v2 = secondary.empty() ? v.v : secondary[index][1];
      part.rest.push_back(v);
      part.weights.push_back(
          palette.cloth
              ? ClothWeight(part, *palette.cloth, index, points)
              : SkinWeight(r, r.object + palette.weights,
                           r.object + palette.rows, index, palette.indices));
    }
    index = next;
  }
  part.palette.resize(part.bones.size());
  batch.vertices = std::vector<SceneVertex>(part.rest.size());
  part.index_count = batch.indices.size();
}

// 仅合并已转为三角列表、权重已映射到同一道具调色板的网格。保留原索引顺序和单批尺寸上限。
bool AppendOpaque(Part& target, SceneBatch& batch, const Part& source,
                  const SceneBatch& extra) {
  if (target.rest.size() + source.rest.size() > 4194304 ||
      batch.indices.size() + extra.indices.size() > 16777216)
    return false;
  const Word offset = Word(target.rest.size());
  target.rest.insert(target.rest.end(), source.rest.begin(), source.rest.end());
  target.weights.insert(target.weights.end(), source.weights.begin(),
                        source.weights.end());
  for (Word index : extra.indices)
    batch.indices.push_back(offset + index);
  target.index_count = batch.indices.size();
  batch.vertices.resize(target.rest.size());
  return true;
}
}  // namespace

struct ModelLoader::Bank {
  ObjectFiles files;
  std::vector<std::string> names;
  std::set<std::string> overrides;
  std::set<size_t> selected;
  std::map<std::string, int> expressions;
  std::set<std::string> mod_heads;

  // 一体式模组会用带骨架、零网格的头部槽屏蔽默认头模。只在原始物件声明
  // 没有网格时接受空绘制。被剔除的三角形、空衣身和缺失的物件仍按错误处理。
  bool EmptyHead(size_t index) const {
    const auto& uid = names.at(index);
    if (!mod_heads.contains(uid))
      return false;
    const SkinReader object(SkinSource{uid, files.obj, index});
    return object.object != 0 && object.skin != 0 &&
           object.U32(object.object + 24) == 0;
  }

  Bank(const Rom& rom, const fs::path& p)
      : files(p), names(files.Names()), overrides(ItemOverrides(rom, p)) {}

  // 同一物件在多项装备中出现时只装入一次，返回 false 允许继续查备用包。
  bool Include(const std::string& uid) {
    auto it = std::find(names.begin(), names.end(), Lower(uid));
    if (it == names.end())
      return false;
    selected.insert(size_t(it - names.begin()));
    return true;
  }

  // 数字命中后仍需保证反查名字唯一，避免把两个不同网格归入同一显隐槽。
  bool IncludeById(std::uint16_t id, std::string& actual) {
    const auto index = costume_swaps::UniqueObjectIndex(files.obj, id);
    if (!index)
      return false;
    const auto& name = names.at(*index);
    if (name.empty() || std::count(names.begin(), names.end(), name) != 1)
      return false;
    actual = name;
    selected.insert(*index);
    return true;
  }
};

struct ModelLoader::Selection {
  Bank& bank;
  const TextureMap& textures;
  const ObjectFiles::CubeMap& cubes;
  const Costume* look{};
  const std::map<Word, Word>* swaps{};
  bool merge_opaque{};
  const std::map<std::string, int>* costume_slots{};
};

void ModelLoader::Reserve(size_t bytes) {
  Check(bytes <= budget_, "Actor memory budget exceeded");
  budget_ -= bytes;
}

void ModelLoader::Reuse(const StageScene& previous,
                        const std::map<uint64_t, int>& keys,
                        std::vector<size_t>& mapping) {
  previous_scene_ = &previous;
  previous_images_ = &keys;
  previous_keys_.assign(previous.images.size(), UINT64_MAX);
  for (const auto& [key, index] : keys) {
    auto& original = previous_keys_.at(size_t(index));
    Check(original == UINT64_MAX && key != UINT64_MAX,
          "Invalid resident model image key");
    original = key;
  }
  destinations_ = &mapping;
  mapping.assign(previous.images.size(), SIZE_MAX);
}

int ModelLoader::FindImage(uint64_t key) {
  if (auto it = images_.find(key); it != images_.end())
    return it->second;
  if (!previous_images_)
    return -1;
  auto old = previous_images_->find(key);
  if (old == previous_images_->end())
    return -1;
  auto id = size_t(old->second);
  const auto& image = previous_scene_->images.at(id);
  Reserve(size_t(image.width) * image.height * 4 * (image.cube ? 6 : 1) +
          object::SourceMipBytes(image));
  auto next = scene_.images.size();
  // 空槽阻止重复上传。提交时再把旧纹理及元数据一并转入，准备失败不改变原场景。
  scene_.images.emplace_back();
  destinations_->at(id) = next;
  return images_[key] = int(next);
}

void ModelLoader::Retain(const Part& part) {
  Reserve(part.rest.size() * (2 * sizeof(SceneVertex) + sizeof(Weight)) +
          part.index_count * 4);
  const auto& batch = previous_scene_->batches.at(part.batch);
  const auto& m = batch.material;
  for (int id : {batch.image, m.second_image, m.normal_image, m.specular_image,
                 m.opacity_image, m.cube_image}) {
    if (id < 0 || destinations_->at(id) != SIZE_MAX)
      continue;
    const auto key = previous_keys_.at(size_t(id));
    Check(key != UINT64_MAX && FindImage(key) >= 0,
          "Missing resident model image");
  }
  scene_.batches.emplace_back();
}

int ModelLoader::StoreImage(uint64_t key, SceneImage&& pixels) {
  Reserve(pixels.rgba.size() + pixels.source_mips.size());
  scene_.images.push_back(std::move(pixels));
  return images_[key] = int(scene_.images.size() - 1);
}

int ModelLoader::Texture(const Selection& selection, Word id) {
  if (id == object::kNoImage)
    return -1;
  // 印花以原始槽位为准。普通贴图以换色表解析后的编号为准。
  const auto* look = selection.look;
  const bool print = look && look->shirt >= 0 && look->shirt_texture == id;
  if (auto* swaps = selection.swaps; swaps && swaps->contains(id))
    id = swaps->at(id);
  // 用户设计在同一槽位覆盖后会获得新键，不能复用上一次上传的旧像素。
  const int slot = print ? look->shirt - kShirtFirstDesign : -1;
  const uint64_t key = slot >= 0 ? ShirtRevision(slot)
                       : print   ? (uint64_t(1) << 32) + look->shirt
                                 : uint64_t(id);
  if (int found = FindImage(key); found >= 0)
    return found;
  if (slot >= 0)
    return StoreImage(key, CustomShirtImage(rom_.root, slot));
  if (print)
    return StoreImage(key, ShirtImage(rom_.root, look->shirt));
  auto it = selection.textures.find(id);
  if (it == selection.textures.end())
    return -1;
  const auto& t = it->second;
  object::Builder decoder;
  decoder.Image(id, t.width, t.height, t.format, t.data);
  if (decoder.scene.images.empty())
    return -1;
  auto& image = decoder.scene.images.front();
  object::ReadSourceMips(t, image);
  return StoreImage(key, std::move(image));
}

int ModelLoader::CubeTexture(const Selection& selection, Word id) {
  if (auto* swaps = selection.swaps; swaps && swaps->contains(id))
    id = swaps->at(id);
  const uint64_t key = (uint64_t(1) << 33) + id;
  if (int found = FindImage(key); found >= 0)
    return found;
  auto it = selection.cubes.find(id);
  if (it == selection.cubes.end())
    return -1;
  auto pixels = it->second.Decode();
  if (!pixels.cube)
    return -1;
  return StoreImage(key, std::move(pixels));
}

void ModelLoader::Draw(Selection& selection, std::vector<Part>& parts,
                       std::vector<ModelBone>* prop_joints,
                       const MotionPlayer* motion, const Physics* physics,
                       const char* label) {
  auto& bank = selection.bank;
  auto image = [&](Word id) { return Texture(selection, id); };
  auto cube = [&](Word id) { return CubeTexture(selection, id); };
  const bool rigid = label && std::string_view(label) == "HNDITM";
  size_t previous = SIZE_MAX;
  // 只允许合并不透明通道中相邻的批次。透明通道保持原始实例和三角形顺序。
  using OpaqueKey = std::array<Word, 7>;
  std::optional<OpaqueKey> last_key;
  size_t last_opaque{};
  std::vector<ModelBone> bones;
  std::optional<SkinReader> source;
  std::set<size_t> rendered;
  bank.files.Meshes(
      [&](const object::Mesh& mesh, size_t i, object::Reader object, size_t m,
          size_t sub) {
        auto& uid = bank.names.at(i);
        if (i != previous) {
          previous = i;
          last_key.reset();
          source.emplace(SkinSource{uid, bank.files.obj, i});
          bones = Joints(*source, uid, motion);
        }
        const auto& r = *source;
        auto mesh_name = r.Text(r.object + m + 152, 64);
        object::Builder builder;
        builder.Mesh(mesh);
        if (builder.scene.batches.empty())
          return;
        auto batch = std::move(builder.scene.batches.front());
        batch.name = label ? label : uid + "/" + mesh_name;
        batch.image = image(mesh.texture);
        object::Material(batch, object, sub, mesh.uv_channel, image, cube);
        if (!bank.overrides.empty())
          batch.material.force_item_npr =
              bank.overrides.contains(Lower(batch.material.name));
        std::vector<object::V2> secondary;
        int channel = batch.material.secondary_uv;
        if (channel != mesh.uv_channel)
          object.Copy(object.U(m + 56 + 4 * channel),
                      Word(batch.vertices.size()), secondary);
        auto& part = parts.emplace_back();
        if (auto it = bank.expressions.find(uid);
            it != bank.expressions.end()) {
          part.edit_blush_id = it->second;
          part.runtime_part = 8;
        } else if (selection.costume_slots) {
          part.runtime_part = RuntimePart(selection.costume_slots->at(uid));
        }
        part.transparent = batch.transparent;
        part.batch = scene_.batches.size();
        auto binding = physics ? physics->Cloth(uid, mesh_name) : nullptr;
        auto palette = ReadPalette(part, r, object, m, sub, bones, prop_joints,
                                   binding, rigid, mesh_name);
        CompactVertices(batch, part, r, palette, secondary);
        Reserve(part.rest.size() * (2 * sizeof(SceneVertex) + sizeof(Weight)) +
                part.index_count * 4);
        if (selection.merge_opaque && !batch.transparent) {
          // 同物件的材质索引、八个 UV 槽、子网格标志、采样状态和主纹理都相同才可拼接。
          // mesh.flags 包含 alpha test，sub+60 包含接收阴影与顶点透明度标志。
          OpaqueKey key{object.U(sub + 20),   object.U(sub + 24),
                        object.U(sub + 28),   object.U(sub + 60),
                        mesh.flags,           mesh.texture,
                        Word(mesh.uv_channel)};
          if (last_key == key) {
            auto& target = parts[last_opaque];
            if (AppendOpaque(target, scene_.batches[target.batch], part,
                             batch)) {
              parts.pop_back();
              return;
            }
          }
          last_key = key;
          last_opaque = parts.size() - 1;
        }
        scene_.batches.push_back(std::move(batch));
        rendered.insert(i);
      },
      &bank.selected, &selection.textures);
  for (auto index : bank.selected) {
    if (!rendered.contains(index) && !bank.EmptyHead(index))
      throw std::runtime_error("Empty model object: " + bank.names.at(index));
  }
}

std::vector<Part> ModelLoader::Outfit(
    const std::string& outfit, const MotionPlayer& motion, Physics& physics,
    GarmentDrivers* garments, std::span<const EditBlushPart> expressions) {
  return Outfit(ResolveCostume(rom_, outfit), motion, physics, garments,
                expressions);
}

std::vector<Part> ModelLoader::Outfit(
    const Costume& look, const MotionPlayer& motion, Physics& physics,
    GarmentDrivers* garments, std::span<const EditBlushPart> expressions) {
  std::map<std::string, int> costume_slots;
  std::map<std::string, Bank> banks;
  std::vector<Bank*> order;
  TextureMap textures;
  ObjectFiles::CubeMap cubes;
  std::map<Word, Word> swaps;
  auto open = [&](const std::string& code) -> Bank& {
    auto [it, added] =
        banks.try_emplace(Upper(code), rom_, BankPath(rom_, code));
    if (added)
      it->second.files.Textures(textures, kActorTexturePixels, &cubes);
    return it->second;
  };
  for (auto& part : look.parts) {
    for (auto& code : part.sets)
      open(code);
  }
  for (auto& part : look.parts)
    for (auto& uid : part.objects) {
      Bank* found = nullptr;
      auto actual = Lower(uid);
      const auto* owner = rom_.Owner(uid);
      if (owner) {
        auto& bank = open(owner->name);
        if (bank.Include(uid))
          found = &bank;
      }
      if (!found)
        for (auto& code : part.sets) {
          auto& bank = open(code);
          if (bank.Include(uid)) {
            found = &bank;
            break;
          }
        }
      // 首先在所有声明库中尝试精确名字。只有追加部件允许按 obj_db 所属库
      // 及其物件编号查找。保留 OBJ 真名，让骨骼、物理和显隐共用同一个槽键。
      if (!found && part.from_extension && owner) {
        if (auto id = rom_.ObjectId(uid)) {
          auto& bank = open(owner->name);
          if (bank.IncludeById(*id, actual))
            found = &bank;
        }
      }
      if (!found)
        throw std::runtime_error("Unknown costume object " + uid);
      if (part.from_extension && part.slot == 24)
        found->mod_heads.insert(actual);
      costume_slots.try_emplace(actual, part.slot);
      if (std::find(order.begin(), order.end(), found) == order.end())
        order.push_back(found);
    }
  // 运行时面部装备与服装表的颈饰是独立槽位。使用替换后的角色代号，即使特殊头部也从 ITM000 取网格。
  if (!expressions.empty()) {
    const auto code = Upper(look.character) + "ITM000";
    auto& bank = open(code);
    for (const auto& face : expressions) {
      auto uid = code + "_EQUIP_" + std::string(face.suffix) + "__DIVSKN";
      if (!bank.Include(uid)) {
        scene_.warnings.push_back("Missing facial accessory: " + uid);
        continue;
      }
      bank.expressions.emplace(Lower(uid), face.id);
    }
    if (!bank.expressions.empty() &&
        std::find(order.begin(), order.end(), &bank) == order.end())
      order.push_back(&bank);
  }
  // 所有引用库均已读入，再决定替换。追加表可能登记了未随库发布的配色 ID。
  // 此时沿用网格自带贴图，不影响原版替换的严格检查。
  for (const auto& part : look.parts) {
    for (auto [original, replacement] : part.swaps) {
      if (!textures.contains(replacement) && !cubes.contains(replacement)) {
        Check(part.from_extension, "Missing replacement texture");
        swaps.erase(original);
        scene_.warnings.push_back("Missing mod texture " +
                                  std::to_string(replacement) + ", retaining " +
                                  std::to_string(original));
        continue;
      }
      swaps[original] = replacement;
    }
  }
  std::vector<SkinSource> sources;
  for (auto* bank : order)
    for (auto i : bank->selected) {
      const auto& name = bank->names[i];
      const auto slot = costume_slots.find(name);
      sources.push_back({name, bank->files.obj, i,
                         slot == costume_slots.end() ? -1 : slot->second});
    }
  physics.Load(rom_, sources);
  if (garments)
    garments->Load(motion, sources);
  std::vector<Part> parts;
  for (auto* bank : order) {
    Selection selection{*bank, textures, cubes, &look, &swaps};
    selection.costume_slots = &costume_slots;
    Draw(selection, parts, nullptr, &motion, &physics, nullptr);
  }
  Check(!parts.empty(), "Empty costume");
  return parts;
}

std::vector<PropGeometry> ModelLoader::Props(
    const std::vector<PropTrack>& tracks) {
  std::vector<PropGeometry> models(tracks.size());
  std::map<fs::path, std::vector<size_t>> groups;
  for (size_t i = 0; i < tracks.size(); ++i) {
    auto& uid = tracks[i].uid;
    auto owner = rom_.Owner(uid);
    auto path =
        BankPath(rom_, owner ? owner->name : uid.substr(0, uid.find('_')));
    if (object::Regular(path))
      groups[path].push_back(i);
    else
      scene_.warnings.push_back("Prop bank unavailable: " + uid);
  }
  for (auto& [path, indices] : groups) {
    Bank bank(rom_, path);
    TextureMap textures;
    ObjectFiles::CubeMap cubes;
    bank.files.Textures(textures, kActorTexturePixels, &cubes);
    std::optional<ObjectFiles> shared;
    if (auto base = object::BankFor(path); !base.empty()) {
      shared.emplace(base);
      shared->Textures(textures, kActorTexturePixels, &cubes);
    }
    for (size_t i : indices) {
      auto& track = tracks[i];
      bank.selected.clear();
      if (!bank.Include(track.uid)) {
        scene_.warnings.push_back("Prop object unavailable: " + track.uid);
        continue;
      }
      Selection selection{bank, textures, cubes};
      selection.merge_opaque = track.instanced;
      auto& model = models[i];
      Draw(selection, model.parts, &model.joints, nullptr, nullptr,
           track.hand >= 0       ? "HNDITM"
           : track.performer < 0 ? "HRC"
                                 : "ITMPV");
    }
  }
  return models;
}
}  // namespace anydiva
