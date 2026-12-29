#ifndef ANYDIVA_SRC_RESOURCES_OBJECT_SET_H_
#define ANYDIVA_SRC_RESOURCES_OBJECT_SET_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "app/load_cancel.h"
#include "resources/archive.h"
#include "resources/asset_io.h"
#include "scene/scene.h"

namespace anydiva::object {
namespace fs = std::filesystem;
using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
using View = std::span<const Byte>;
using Word = std::uint32_t;
using V2 = std::array<float, 2>;
using V3 = std::array<float, 3>;
using V4 = std::array<float, 4>;
constexpr Word kNoImage = 0xffffffff;
constexpr SceneMatrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
constexpr std::size_t kMaxMember = 256u << 20;
constexpr std::size_t kMaxSceneBytes = 768u << 20;

inline void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

inline std::string Lower(std::string name) {
  for (char& c : name)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return name;
}

inline Word Little(const Byte* b) {
  return b[0] | b[1] << 8 | b[2] << 16 | Word(b[3]) << 24;
}

// An unsigned BC4 channel has two endpoints and sixteen 3-bit selectors.
// BC5 (ATI2) stores two adjacent BC4 channels per block, X then Y.
struct BcChannel {
  Byte table[8];
  std::uint64_t selectors{};

  explicit BcChannel(const Byte* src)
      : table{src[0], src[1], 0, 0, 0, 0, 0, 255} {
    int n = src[0] > src[1] ? 7 : 5;
    for (int i = 1; i < n; ++i)
      table[i + 1] = Byte(((n - i) * src[0] + i * src[1] + n / 2) / n);
    for (int i = 7; i >= 2; --i)
      selectors = (selectors << 8) | src[i];
  }

  Byte operator[](int p) const { return table[selectors >> (3 * p) & 7]; }
};

inline void Channels(SceneImage& image, bool normal, View data) {
  int w = image.width, h = image.height, stride = normal ? 16 : 8;
  Check(data.size() >= std::size_t((w + 3) / 4) * ((h + 3) / 4) * stride,
        "Truncated BC4/BC5 texture");
  auto src = data.data();
  for (int y = 0; y < h; y += 4)
    for (int x = 0; x < w; x += 4, src += stride) {
      BcChannel red(src), green(src + stride - 8);
      for (int dy = 0; dy < 4 && y + dy < h; ++dy)
        for (int dx = 0; dx < 4 && x + dx < w; ++dx) {
          auto pixel = &image.rgba[((y + dy) * w + x + dx) * 4];
          int p = dy * 4 + dx;
          pixel[0] = red[p];
          pixel[1] = green[p];
          pixel[2] = pixel[0];
          if (normal) {
            int nx = 2 * pixel[0] - 255, ny = 2 * pixel[1] - 255;
            int z = int(std::sqrt(std::max(0, 255 * 255 - nx * nx - ny * ny)));
            pixel[2] = Byte((256 + z) >> 1);
          }
          pixel[3] = 255;
        }
    }
}

// DXT1 / DXT1a, DXT3 and DXT5. The right and bottom blocks need not
// coincide with the edge of the source image.
inline void Blocks(SceneImage& image, Word format, View data) {
  int stride = format < 8 ? 8 : 16;
  int w = image.width, h = image.height;
  Check(data.size() >= std::size_t((w + 3) / 4) * ((h + 3) / 4) * stride,
        "Truncated block texture");
  auto unpack = [](int value) -> std::array<int, 3> {
    int r = value >> 11, g = value >> 5 & 63, b = value & 31;
    return {r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2};
  };
  auto src = data.data();
  for (int y = 0; y < h; y += 4)
    for (int x = 0; x < w; x += 4, src += stride) {
      auto c = src + stride - 8;
      int a = c[0] | c[1] << 8, b = c[2] | c[3] << 8;
      bool punch = stride == 8 && a <= b;
      std::array<int, 3> color[4]{unpack(a), unpack(b), {}, {}};
      for (int k = 0; k < 3; ++k) {
        int p = color[0][k], q = color[1][k];
        color[2][k] = punch ? (p + q) / 2 : (2 * p + q) / 3;
        color[3][k] = punch ? 0 : (p + 2 * q) / 3;
      }
      int alpha[8] = {src[0], src[1], 0, 0, 0, 0, 0, 255};
      std::uint64_t selectors{};
      if (format == 9) {
        int n = alpha[0] > alpha[1] ? 7 : 5;
        for (int i = 1; i < n; ++i)
          alpha[1 + i] = ((n - i) * alpha[0] + i * alpha[1]) / n;
        for (int i = 7; i >= 2; --i)
          selectors = selectors << 8 | src[i];
      }
      for (int dy = 0; dy < 4 && y + dy < h; ++dy)
        for (int dx = 0; dx < 4 && x + dx < w; ++dx) {
          int p = dy * 4 + dx;
          int key = c[4 + dy] >> (2 * dx) & 3;
          auto pixel = &image.rgba[((y + dy) * w + x + dx) * 4];
          for (int k = 0; k < 3; ++k)
            pixel[k] = Byte(color[key][k]);
          if (format == 9)
            pixel[3] = Byte(alpha[selectors >> (3 * p) & 7]);
          else if (format == 8)
            pixel[3] = Byte((src[p / 2] >> ((p % 2) * 4) & 15) * 17);
          else
            pixel[3] = punch && key == 3 ? 0 : 255;
        }
    }
}

struct Mesh {
  std::string name;
  Word primitive{}, texture = kNoImage, flags{};
  int uv_channel{};
  V4 diffuse{1, 1, 1, 1};
  std::vector<V3> pos, normal;
  std::vector<V2> uv;
  std::vector<V4> color, tangent;
  std::vector<Word> indices;
};

struct Builder {
  StageScene scene;
  std::map<Word, int> textures;
  std::vector<Word> bindings;
  std::size_t bytes{};

  void Reserve(std::size_t amount) {
    Check(amount <= kMaxSceneBytes - bytes, "Stage exceeds CPU memory budget");
    bytes += amount;
  }

  void Image(Word id, Word w, Word h, Word format, View payload) {
    Check(w > 0 && h > 0 && w <= 16384 && h <= 16384 && w * h <= 16777216,
          "Invalid texture size");
    if (textures.contains(id))
      return;
    if (format > 13 || (format >= 3 && format <= 5))
      return;
    Reserve(w * h * 4);
    SceneImage image{int(w), int(h), Bytes(w * h * 4)};
    if (format >= 6 && format <= 9)
      Blocks(image, format, payload);
    else if (format == 10 || format == 11)
      Channels(image, format == 11, payload);
    else {
      int stride = format == 2 ? 4 : format == 1 ? 3 : format == 13 ? 2 : 1;
      Check(payload.size() == w * h * stride, "Truncated texture");
      for (Word i = 0; i < w * h; ++i) {
        auto dst = &image.rgba[i * 4];
        auto src = payload.data() + i * stride;
        dst[0] = format == 0 ? 255 : src[0];
        dst[1] = stride >= 3 ? src[1] : dst[0];
        dst[2] = stride >= 3 ? src[2] : dst[0];
        dst[3] = format == 0   ? src[0]
                 : stride == 4 ? src[3]
                 : stride == 2 ? src[1]
                               : 255;
      }
    }
    textures.emplace(id, int(scene.images.size()));
    scene.images.push_back(std::move(image));
  }

  void Mesh(const Mesh& source) {
    const auto count = source.pos.size();
    if (count == 0 || source.indices.size() < 3)
      return;
    Check(count <= 4194304 && source.indices.size() <= 16777216,
          "Oversized mesh");
    Check(source.primitive >= 4 && source.primitive <= 6,
          "Invalid mesh primitive");
    Reserve(count * sizeof(SceneVertex) +
            source.indices.size() * 3 * sizeof(Word));
    SceneBatch batch;
    batch.name = source.name;
    batch.alpha_test = (source.flags & 2) != 0;
    batch.transparent = !batch.alpha_test && (source.flags & 1);
    batch.additive = batch.transparent && (source.flags & 4);
    batch.ignore_alpha = (source.flags & 8) != 0;
    batch.clamp_u = (source.flags & 16) != 0;
    batch.clamp_v = (source.flags & 32) != 0;
    batch.transforms.push_back(kIdentity);

    Word a = 0, b = 0, run = 0;
    for (auto c : source.indices) {
      if (c >= count) {
        run = 0;
        continue;
      }  // primitive restart
      if (run >= 2 && a != b && a != c && b != c) {
        if (source.primitive == 5 && (run & 1))
          batch.indices.insert(batch.indices.end(), {b, a, c});
        else
          batch.indices.insert(batch.indices.end(), {a, b, c});
      }
      if (run == 0)
        a = c;
      else if (source.primitive != 6 && run >= 2)
        a = b;
      b = c;
      ++run;
      if (source.primitive == 4 && run == 3)
        run = 0;
    }
    if (batch.indices.empty())
      return;
    batch.vertices.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      auto p = source.pos[i];
      auto n = i < source.normal.size() ? source.normal[i] : V3{0, 1, 0};
      auto uv = i < source.uv.size() ? source.uv[i] : V2{};
      V4 color{};
      for (int k = 0; k < 4; ++k) {
        float v = i < source.color.size() ? source.color[i][k] : 1.f;
        color[k] =
            std::isfinite(v) ? std::clamp(v, 0.f, k == 3 ? 1.f : 65504.f) : 1.f;
      }
      Check(std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]),
            "Invalid stage vertex");
      batch.vertices.push_back(
          {p[0], p[1], p[2], n[0], n[1], n[2], uv[0], uv[1], color});
      if (i < source.tangent.size())
        for (int j = 0; j < 4; ++j) {
          float t = source.tangent[i][j];
          if (std::isfinite(t))
            batch.vertices.back().tangent[j] =
                std::int16_t(std::clamp(t, -1.f, 1.f) * 32767);
        }
    }
    bindings.push_back(source.texture);
    scene.batches.push_back(std::move(batch));
  }

  StageScene Finish() {
    for (std::size_t i = 0; i < bindings.size(); ++i) {
      if (auto it = textures.find(bindings[i]); it != textures.end())
        scene.batches[i].image = it->second;
    }
    return std::move(scene);
  }
};

struct Reader {
  View data;

  View At(std::size_t pos, std::size_t n) const {
    Check(pos <= data.size() && n <= data.size() - pos,
          "Object offset out of range");
    return data.subspan(pos, n);
  }

  Word U(std::size_t pos) const { return Little(At(pos, 4).data()); }

  float Real(std::size_t pos) const {
    auto v = std::bit_cast<float>(U(pos));
    Check(std::isfinite(v), "Invalid object float");
    return v;
  }

  std::string Fixed(std::size_t pos, std::size_t width) const {
    auto bytes = At(pos, width);
    auto begin = reinterpret_cast<const char*>(bytes.data());
    return {begin, std::find(begin, begin + width, '\0')};
  }

  std::string Name(std::size_t pos) const {
    Check(pos < data.size(), "Object name out of range");
    auto n = std::min(std::size_t(4096), data.size() - pos);
    auto begin = reinterpret_cast<const char*>(data.data() + pos);
    auto end = std::find(begin, begin + n, '\0');
    Check(end < begin + n, "Unterminated object name");
    return {begin, end};
  }

  template <typename T>
  void Copy(std::size_t offset, Word count, std::vector<T>& out) const {
    static_assert(std::endian::native == std::endian::little);
    if (offset == 0) {
      out.clear();
      return;
    }
    auto src = At(offset, sizeof(T) * count);
    out.resize(count);
    if (count)
      std::memcpy(out.data(), src.data(), src.size());
  }
};

/// 原版材质 +0x3d4 的 bit28 禁止子网格强制混合，贴图槽的 IgnoreAlpha 只决定采样。
/// 裁剪先单独分组。演出淡出由运行时处理，不应改变常驻网格的基础队列。
inline constexpr bool UsesAlphaBlend(Word blend_flags, Word sub_flags) {
  constexpr Word force_opaque = 1u << 28;
  constexpr Word alpha_test = 1u << 2;
  constexpr Word vertex_alpha = 1u << 2;
  return !(blend_flags & (force_opaque | alpha_test)) &&
         ((blend_flags & 3) || (sub_flags & vertex_alpha));
}

template <class Image, class Cube>
void Material(SceneBatch& batch, Reader src, std::size_t sub, int base_uv,
              Image image, Cube cube) {
  auto index = src.U(sub + 20);
  if (index >= src.U(32))
    return;
  std::size_t offset = src.U(36) + std::size_t(index) * 1200;
  Reader m{src.At(offset, 1200)};
  auto& out = batch.material;
  out.flags = m.U(4);
  out.shader = m.Fixed(8, 8);
  for (auto& c : out.shader)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  out.shader_flags = m.U(16);
  out.blend_flags = m.U(980);
  auto sub_flags = src.U(sub + 60);
  out.double_sided = (out.blend_flags & 8) != 0;
  out.no_fog = (out.blend_flags & (1u << 20)) != 0;
  out.receive_shadow = (out.shader_flags & (1u << 18)) || (sub_flags & 1);
  batch.transparent = UsesAlphaBlend(out.blend_flags, sub_flags);
  batch.additive = batch.transparent && ((out.blend_flags >> 9) & 15) == 1;
  auto color = [&](std::size_t at) -> V4 {
    return {m.Real(at), m.Real(at + 4), m.Real(at + 8), m.Real(at + 12)};
  };
  out.diffuse = color(984);
  out.ambient = color(1000);
  out.specular = color(1016);
  out.emission = color(1032);
  out.shininess = m.Real(1048);
  out.intensity = m.Real(1052);
  out.name = m.Fixed(1072, 64);
  out.bump_depth = m.Real(1136);
  out.anisotropy = (out.shader_flags >> 21) & 3;
  out.unlit = out.shader == "CONSTANT" ||
              (out.shader == "BLINN" && !(out.shader_flags & 0x30));
  if (!out.unlit) {
    int fresnel = (out.shader_flags >> 10) & 15;
    out.rim = ((fresnel ? std::min(fresnel, 9) : 7) - 1) * .0984f;
    out.line_light = ((out.shader_flags >> 14) & 15) * .111f;
  }
  auto uv = [&](int slot) {
    auto channel = src.At(sub + 24 + slot, 1)[0];
    return channel < 4 ? int(channel) : 0;
  };
  bool base = false;
  out.secondary_uv = base_uv;
  for (int i = 0; i < 8; ++i) {
    auto slot = 20 + i * 120;
    Word type = m.U(slot + 8) & 15, flags = m.U(slot);
    bool transmission =
        type == 6 && base && out.shader == "HAIR" && out.line_light != 0;
    if (type != 1 && !transmission)
      continue;
    Word id = m.U(slot + 4);
    if (id == kNoImage || image(id) < 0)
      continue;
    if (!base) {
      base = true;
      out.mirror_u = flags & 4;
      out.mirror_v = flags & 8;
      out.base_blend = (flags >> 5) & 31;
      continue;
    }
    out.second_image = image(id);
    out.secondary_uv = uv(i);
    out.second_clamp_u = !(flags & 5);
    out.second_clamp_v = !(flags & 10);
    out.second_blend = (flags >> 5) & 31;
    out.second_alpha_blend = (flags >> 10) & 31;
    out.second_weight = m.Real(slot + 20);
    out.hair_transmission = transmission;
    break;
  }
  // A submesh maps material slots to physical UV channels. Hair overlays
  // can select UV1 for color but still use that same UV for UV0 detail.
  for (std::size_t i = 0; i < 8; ++i) {
    std::size_t slot = 20 + i * 120;
    Word type = m.U(slot + 8) & 15;
    if (type == 9 && out.cube_image < 0)
      out.cube_image = cube(m.U(slot + 4));
    if (type == 7 && out.opacity_image < 0 &&
        (out.second_image < 0 || uv(int(i)) == out.secondary_uv)) {
      auto flags = m.U(slot);
      out.opacity_image = image(m.U(slot + 4));
      out.opacity_clamp_u = !(flags & 5);
      out.opacity_clamp_v = !(flags & 10);
      if (out.opacity_image >= 0)
        out.secondary_uv = uv(int(i));
    }
    if (type != 2 && type != 3)
      continue;
    auto channel = src.At(sub + 24 + i, 1)[0];
    if ((channel < 4 ? channel : 0) != base_uv && out.shader != "HAIR")
      continue;
    int& dest = type == 2 ? out.normal_image : out.specular_image;
    if (dest < 0)
      dest = image(m.U(slot + 4));
  }
}

inline bool Regular(const fs::path& path) {
  std::error_code error;
  return AssetIsFile(path, error);
}

inline Bytes ReadFile(const fs::path& path, std::size_t limit) {
  Check(Regular(path), "Missing or redirected stage file");
  AssetInput in(path, std::ios::binary | std::ios::ate);
  auto n = in.tellg();
  Check(n > 0 && std::uint64_t(n) <= limit, "Invalid stage file size");
  Bytes out(static_cast<std::size_t>(n));
  Check(bool(in.seekg(0).read(reinterpret_cast<char*>(out.data()), n)),
        "Short stage file");
  return out;
}

struct ObjectFiles {
  Bytes obj, tex;

  /// 单个归档成员由现有读库接口完整返回。成员间检查取消，避免继续加载未使用的纹理包。
  explicit ObjectFiles(const fs::path& path,
                       const std::atomic_bool* stop = nullptr) {
    CheckLoadCancelled(stop);
    if (Lower(path.filename().string()).ends_with("_obj.bin")) {
      obj = ReadFile(path, kMaxMember);
      CheckLoadCancelled(stop);
      auto base = path.filename().string();
      auto image =
          path.parent_path() / (base.substr(0, base.size() - 8) + "_tex.bin");
      if (Regular(image))
        tex = ReadFile(image, kMaxMember);
      return;
    }
    for (const auto& member : ArchiveNames(path)) {
      CheckLoadCancelled(stop);
      const auto name = Lower(member);
      if (!name.ends_with("_obj.bin") && !name.ends_with("_tex.bin"))
        continue;
      auto& dest = name.ends_with("_obj.bin") ? obj : tex;
      Check(dest.empty(), "Ambiguous object member");
      dest = ArchiveRead(path, member);
      CheckLoadCancelled(stop);
      Check(dest.size() <= kMaxMember, "Object member too large");
    }
    Check(!obj.empty(), "Missing object set");
  }

  struct Mip {
    Word width{}, height{}, format{}, area{}, levels{};
    View data;
    // 与 data 一样只在 ObjectFiles 存活期间有效。只在角色实际引用此纹理时继续读后续级。
    View entry{};
    Word first{};

    /// 从选中的最高分辨率开始取相对级别，尺寸、格式或索引异常时拒绝整次候选装载。
    View Level(Word relative) const {
      Check(first < levels && relative < levels - first && relative < 32,
            "Invalid TXP mip index");
      if (!relative)
        return data;
      Reader txp{entry};
      std::size_t p = txp.U(12 + 4 * (first + relative));
      Check(txp.U(p) == 0x02505854 &&
                txp.U(p + 4) == std::max(1u, width >> relative) &&
                txp.U(p + 8) == std::max(1u, height >> relative) &&
                txp.U(p + 12) == format,
            "Invalid TXP mip header");
      return txp.At(p + 24, txp.U(p + 20));
    }
  };

  struct Cube {
    Word size{}, original_size{}, format{}, levels{};
    std::array<View, 6> faces{};
    // TXP5 文件按 +X、-X、+Y、-Y、-Z、+Z 存放。各级共用同一个面顺序。
    static constexpr std::array<std::size_t, 6> kSourceFace{0, 1, 2, 3, 5, 4};
    View entry{};
    Word first{};

    /// 只在归档存活期间调用。尾部损坏由调用者回退到已经验证的首级。
    View Level(std::size_t face, Word relative) const {
      Check(face < faces.size() && first < levels &&
                relative < levels - first && relative < 32,
            "Invalid TXP cube level");
      if (!relative)
        return faces[face];
      Reader txp{entry};
      const auto index = kSourceFace[face] * levels + first + relative;
      const std::size_t p = txp.U(12 + 4 * index);
      const auto side = std::max(1u, size >> relative);
      Check(txp.U(p) == 0x02505854 && txp.U(p + 4) == side &&
                txp.U(p + 8) == side && txp.U(p + 12) == format,
            "Invalid TXP cube mip header");
      return txp.At(p + 24, txp.U(p + 20));
    }

    SceneImage Decode() const {
      SceneImage result{int(size), int(size), {}};
      result.cube = true;
      result.rgba.reserve(std::size_t(size) * size * 24);
      for (auto face : faces) {
        Builder decoder;
        decoder.Image(0, size, size, format, face);
        if (decoder.scene.images.empty())
          return {};
        auto& bytes = decoder.scene.images[0].rgba;
        result.rgba.insert(result.rgba.end(), bytes.begin(), bytes.end());
      }
      return result;
    }
  };

  using CubeMap = std::map<Word, Cube>;

  // TXP5 每个面保存一整条 mip 链，最后两面按 −Z、+Z 存放。
  // 原版 D3D11 的眼睛和舞台抓帧都先上传 +Z。独立的 .ibl 已按 GPU 顺序排列。
  static Cube ReadCube(Reader t, std::size_t entry) {
    Cube result;
    auto info = t.U(entry + 8);
    result.levels = info & 255;
    if (((info >> 8) & 255) != 6 || !result.levels || result.levels > 32 ||
        t.U(entry + 4) != result.levels * 6)
      return {};
    Word level = 0;
    auto at = [&](std::size_t face) {
      auto p = entry + t.U(entry + 12 + 4 * (face * result.levels + level));
      Check(t.U(p) == 0x02505854, "Invalid TXP cube face");
      return p;
    };
    result.original_size = t.U(at(0) + 4);
    while (level + 1 < result.levels && t.U(at(0) + 4) > 512)
      ++level;
    result.size = t.U(at(0) + 4);
    result.format = t.U(at(0) + 12);
    if (!result.size || result.size > 2048)
      return {};
    result.entry = t.data.subspan(entry);
    result.first = level;
    for (std::size_t i = 0; i < result.faces.size(); ++i) {
      auto p = at(Cube::kSourceFace[i]);
      if (t.U(p + 4) != result.size || t.U(p + 8) != result.size ||
          t.U(p + 12) != result.format)
        return {};
      result.faces[i] = t.At(p + 24, t.U(p + 20));
    }
    return result;
  }

  void Textures(std::map<Word, Mip>& out, Word pixel_limit = 512 * 512,
                CubeMap* cubes = nullptr) const {
    if (tex.empty())
      return;
    Reader o{obj}, t{tex};
    Check(t.U(0) == 0x03505854 && o.U(0) == 0x05062500,
          "Invalid stage texture bank");
    auto count = std::min(t.U(4), o.U(32));
    Check(count <= 65536, "Invalid texture count");
    for (std::size_t i = 0; i < count; ++i) {
      Word id = o.U(o.U(28) + i * 4);
      std::size_t entry = t.U(12 + i * 4);
      if (t.U(entry) == 0x05505854 && cubes) {
        auto next = ReadCube(t, entry);
        if (!next.size)
          continue;
        auto& old = (*cubes)[id];
        if (next.original_size > old.original_size ||
            (next.original_size == old.original_size &&
             next.levels > old.levels))
          old = next;
      }
      if (t.U(entry) != 0x04505854)
        continue;
      auto levels = t.U(entry + 4);
      Check(levels > 0 && levels <= 32, "Invalid mip count");
      Mip mip;
      mip.levels = levels;
      mip.entry = t.data.subspan(entry);
      for (Word j = 0; j < levels; ++j) {
        mip.first = j;
        auto p = entry + t.U(entry + 12 + j * 4);
        Check(t.U(p) == 0x02505854, "Invalid TXP image header");
        mip.width = t.U(p + 4);
        mip.height = t.U(p + 8);
        Check(mip.width > 0 && mip.height > 0 && mip.width <= 16384 &&
                  mip.height <= 16384,
              "Invalid TXP dimensions");
        mip.format = t.U(p + 12);
        mip.data = t.At(p + 24, t.U(p + 20));
        if (j == 0)
          mip.area = mip.width * mip.height;
        if (mip.width * mip.height <= pixel_limit)
          break;
      }
      auto& old = out[id];
      if (mip.area > old.area ||
          (mip.area == old.area && old.width <= 8 && old.height <= 8 &&
           old.levels == 1 && mip.levels > 1))
        old = mip;
    }
  }

  std::vector<std::string> Names() const {
    Reader file{obj};
    Check(file.U(0) == 0x05062500 && file.U(4) <= 65536,
          "Invalid object directory");
    std::vector<std::string> names;
    for (size_t i = 0; i < file.U(4); ++i)
      names.push_back(Lower(file.Name(file.U(file.U(20) + 4 * i))));
    return names;
  }

  // Positions, normals and indices have the same layout on stages and
  // performers. Only the latter require per-submesh skin palettes.
  template <class Emit>
  void Meshes(Emit emit, const std::set<size_t>* selected = nullptr,
              const std::map<Word, Mip>* textures = nullptr) const {
    Reader file{obj};
    Check(file.U(0) == 0x05062500 && file.U(4) <= 65536, "Invalid object set");
    for (std::size_t i = 0; i < file.U(4); ++i) {
      if (selected && !selected->contains(i))
        continue;
      auto base = file.U(file.U(12) + 4 * i);
      Check(file.U(base) == 0x10000, "Unsupported stage object version");
      Reader object{View(obj).subspan(base)};
      auto name = file.Name(file.U(file.U(20) + 4 * i));
      auto mesh_count = object.U(24), material_count = object.U(32);
      Check(mesh_count <= 65536 && material_count <= 65536,
            "Invalid mesh count");
      for (std::size_t j = 0; j < mesh_count; ++j) {
        auto m = object.U(28) + 216 * j;
        object.At(m, 216);
        auto count = object.U(m + 36), parts = object.U(m + 20);
        if (!count || !object.U(m + 40))
          continue;
        Check(count <= 4194304 && parts <= 65536, "Invalid mesh dimensions");
        Mesh mesh;
        mesh.name = name;
        object.Copy(object.U(m + 40), count, mesh.pos);
        object.Copy(object.U(m + 44), count, mesh.normal);
        object.Copy(object.U(m + 48), count, mesh.tangent);
        object.Copy(object.U(m + 72), count, mesh.color);
        for (std::size_t k = 0; k < parts; ++k) {
          auto sub = object.U(m + 24) + 92 * k;
          object.At(sub, 92);
          mesh.primitive = object.U(sub + 44);
          if (mesh.primitive < 4 || mesh.primitive > 6)
            continue;
          auto fmt = object.U(sub + 48), length = object.U(sub + 52);
          if (length < 3)
            continue;
          Check(fmt <= 2 && length <= 16777216, "Invalid mesh indices");
          auto stream =
              object.At(object.U(sub + 56), std::size_t(length) << fmt);
          mesh.indices.resize(length);
          for (std::size_t n = 0; n < length; ++n) {
            auto p = stream.data() + (n << fmt);
            auto v = fmt == 0   ? Word(*p)
                     : fmt == 1 ? Word(p[0] | p[1] << 8)
                                : Little(p);
            mesh.indices[n] =
                ((fmt == 0 && v == 255) || (fmt == 1 && v == 65535)) ? kNoImage
                                                                     : v;
          }
          auto mat = object.U(sub + 20);
          mesh.texture = kNoImage;
          const auto sub_flags = object.U(sub + 60);
          mesh.flags = UsesAlphaBlend(0, sub_flags) ? 1 : 0;
          mesh.diffuse = {1, 1, 1, 1};
          int uv = 0;
          if (mat < material_count) {
            std::size_t material = object.U(36) + std::size_t(mat) * 1200;
            auto blend = object.U(material + 980);
            mesh.flags = UsesAlphaBlend(blend, sub_flags) ? 1 : 0;
            if (blend & 4)
              mesh.flags |= 2;
            if (((blend >> 9) & 15) == 1)
              mesh.flags |= 4;
            std::memcpy(mesh.diffuse.data(),
                        object.At(material + 984, 16).data(), 16);
            for (int slot = 0; slot < 8; ++slot) {
              auto offset = material + 20 + 120 * slot;
              if ((object.U(offset + 8) & 15) != 1 ||
                  object.U(offset + 4) == kNoImage)
                continue;
              if (textures && !textures->contains(object.U(offset + 4)))
                continue;
              mesh.texture = object.U(offset + 4);
              auto flags = object.U(offset);
              if (flags & 16)
                mesh.flags |= 8;
              if (!(flags & 5))
                mesh.flags |= 16;
              if (!(flags & 10))
                mesh.flags |= 32;
              auto channel = object.At(sub + 24 + slot, 1)[0];
              if (channel < 4 && object.U(m + 56 + 4 * channel))
                uv = channel;
              break;
            }
          }
          mesh.uv_channel = uv;
          object.Copy(object.U(m + 56 + 4 * uv), count, mesh.uv);
          emit(mesh, i, object, m, sub);
        }
      }
    }
  }
};

inline fs::path BankFor(const fs::path& path) {
  auto stem = Lower(path.stem().string());
  bool loose = stem.ends_with("_obj");
  if (loose)
    stem.resize(stem.size() - 4);
  auto s = stem.find_last_of('s');
  if (s == std::string::npos || s == 0 || stem[s - 1] < '0' ||
      stem[s - 1] > '9' || s + 1 == stem.size() ||
      stem.find_first_not_of("0123456789", s + 1) != std::string::npos)
    return {};
  auto bank =
      path.parent_path() / (stem.substr(0, s) + (loose ? "_obj.bin" : ".farc"));
  return Regular(bank) ? bank : fs::path{};
}
}  // namespace anydiva::object

#endif  // ANYDIVA_SRC_RESOURCES_OBJECT_SET_H_
