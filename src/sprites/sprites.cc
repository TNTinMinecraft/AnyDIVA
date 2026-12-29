#include "sprites/sprites.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <stdexcept>

#include "resources/archive.h"
#include "resources/asset_io.h"
#include "resources/rom.h"
#include "sprites/song_art.h"
#include "sprites/sprite_index.h"

namespace anydiva {
namespace fs = std::filesystem;

namespace sprites {
namespace {
using View = std::span<const std::uint8_t>;
using Byte = std::uint8_t;
// 公用 UI 图集展开后约 169 MiB，限制针对单个解包文件。
constexpr std::size_t kLimit = 192u << 20;

// 将目录、尺寸和读取错误统一交给图集调用方处理，避免半个图块进入缓存。
void Require(bool ok) {
  if (!ok)
    throw std::runtime_error("Invalid sprite data");
}

// 缺失和无法访问都视为不可用，让上层继续查找同名归档。
bool Regular(const fs::path& path) {
  std::error_code ec;
  return AssetIsFile(path, ec);
}

// 资源名按原始字节复制，不通过系统代码页转换。
std::string Text(View b) {
  return {reinterpret_cast<const char*>(b.data()), b.size()};
}

// 返回单平面的存储字节数。块压缩的边缘不足 4×4 也占一个完整块。
std::size_t PlaneSize(int width, int height, int format) {
  if (format == 1 || format == 2)
    return std::size_t(width) * height * (format + 2);
  Require(format == 6 || format == 7 || format == 8 || format == 9 ||
          format == 11);
  return std::size_t((width + 3) / 4) * ((height + 3) / 4) *
         (format < 8 ? 8 : 16);
}

// 校验像素区域和解码分配上限。YUV 的半尺寸色度平面必须至少包含一个像素。
void Validate(const Tile& tile) {
  Require(tile.file && tile.texture_width > 0 && tile.texture_height > 0 &&
          tile.texture_width <= 8192 && tile.texture_height <= 8192 &&
          tile.width > 0 && tile.height > 0 && tile.x >= 0 && tile.y >= 0 &&
          tile.x <= tile.texture_width - tile.width &&
          tile.y <= tile.texture_height - tile.height &&
          tile.width * tile.height <= (32 << 20));
  if (tile.format == 11)
    Require(tile.texture_width >= 2 && tile.texture_height >= 2);
}

// Classic SPR 的条目以文件起点寻址，TXP 内部偏移相对于当前对象。目录遍历只校验，不解码。
Atlas Classic(std::shared_ptr<const File> file, const detail::SpriteSet* set,
              bool aliases_only) {
  Atlas result;
  const auto& f = *file;
  std::size_t tx = f.U32(4), records = f.U32(16), names = f.U32(24);
  auto count = f.U32(12);
  Require(f.U32(tx) == 0x03505854 && count <= 65536);
  for (unsigned i = 0; i < count; ++i) {
    std::size_t s = records + i * 40;
    auto index = f.U32(s);
    if (index >= f.U32(tx + 4) || index > 65535)
      continue;
    auto object = tx + f.U32(tx + 12 + index * 4);
    auto image = object + f.U32(object + 12);
    Require(f.U32(image) == 0x02505854);
    Tile t;
    t.file = file;
    t.texture_width = int(f.U32(image + 4));
    t.texture_height = int(f.U32(image + 8));
    t.format = int(f.U32(image + 12));
    t.size = f.U32(image + 20);
    t.begin = image + 24;
    auto coordinate = [&](int offset) {
      auto v = f.Real(s + offset);
      Require(v >= 0 && v <= 8192);
      return int(v);
    };
    t.x = coordinate(24);
    t.width = coordinate(32);
    t.height = coordinate(36);
    Require(t.texture_width > 0 && t.texture_width <= 8192 &&
            t.texture_height > 0 && t.texture_height <= 8192);
    t.y = t.texture_height - coordinate(28) - t.height;
    // 某些重打包图集的像素宽高沿用整张纹理，边距使矩形越界。仅此时读取记录内
    // 的归一化 UV，仍须满足完整的纹理边界和正面积检查，不以裁切猜测缺失坐标。
    if (t.x > t.texture_width - t.width || t.y < 0) {
      auto edge = [&](int offset, int dimension) {
        const auto uv = f.Real(s + offset);
        Require(uv >= 0 && uv <= 1);
        return int(std::lround(uv * dimension));
      };
      t.x = edge(8, t.texture_width);
      const int bottom = edge(12, t.texture_height);
      t.width = edge(16, t.texture_width) - t.x;
      t.height = edge(20, t.texture_height) - bottom;
      t.y = t.texture_height - bottom - t.height;
    }
    Validate(t);
    Require(t.size == PlaneSize(t.texture_width, t.texture_height, t.format));
    f.Slice(t.begin, t.size);
    if (t.format == 11) {
      Require(f.U32(object + 4) >= 2);
      auto uv = object + f.U32(object + 16);
      Require(f.U32(uv) == 0x02505854 && f.U32(uv + 12) == 11 &&
              f.U32(uv + 4) == unsigned(t.texture_width / 2) &&
              f.U32(uv + 8) == unsigned(t.texture_height / 2));
      t.chroma = uv + 24;
      f.Slice(t.chroma,
              PlaneSize(t.texture_width / 2, t.texture_height / 2, t.format));
    }
    if (set) {
      auto alias = set->aliases.find(i);
      if (alias != set->aliases.end())
        result.insert_or_assign(alias->second, t);
    }
    if (!aliases_only)
      result.try_emplace(Lower(f.Name(f.U32(names + i * 4))), std::move(t));
  }
  return result;
}

// 从 BC4 通道块取出第 pixel 个三位索引。YUV 保留浮点插值精度，DXT5 输出整数 alpha。
template <class T>
T Channel(const Byte* block, int pixel) {
  unsigned bit = pixel * 3;
  unsigned pos = bit / 8 + 2;
  int index =
      ((unsigned(block[pos]) | (pos < 7 ? unsigned(block[pos + 1]) << 8 : 0)) >>
       (bit % 8)) &
      7;
  if (index < 2)
    return T(block[index]);
  int n = block[0] > block[1] ? 7 : 5;
  if (index > n)
    return T(index == 7 ? 255 : 0);
  return T((n - index + 1) * block[0] + (index - 1) * block[1]) / T(n);
}

// 将 DXT1/3/5 的 RGB565 端点及透明度还原成直通 RGBA8。
void Colour(const Byte* block, int pixel, int format, Byte* dst) {
  auto rgb = block + (format >= 8 ? 8 : 0);
  int a = rgb[0] | rgb[1] << 8, b = rgb[2] | rgb[3] << 8;
  int key = rgb[4 + pixel / 4] >> (2 * (pixel % 4)) & 3;
  bool punch = format < 8 && a <= b;
  for (int i = 0; i < 3; ++i) {
    auto extract = [i](int v) {
      if (i == 1) {
        v = v >> 5 & 63;
        return (v << 2) | (v >> 4);
      }
      v = i == 0 ? v >> 11 : v & 31;
      return (v << 3) | (v >> 2);
    };
    auto x = extract(a), y = extract(b);
    dst[i] = Byte(key == 0   ? x
                  : key == 1 ? y
                  : punch    ? (key == 2 ? (x + y) / 2 : 0)
                  : key == 2 ? (2 * x + y) / 3
                             : (x + 2 * y) / 3);
  }
  if (format == 9)
    dst[3] = Channel<int>(block, pixel);
  else if (format == 8)
    dst[3] = Byte((block[pixel / 2] >> (pixel % 2 * 4) & 15) * 17);
  else
    dst[3] = punch && key == 3 ? 0 : 255;
}

// 格式 11 的第一平面保存亮度和原始 alpha，第二平面以一半分辨率保存 Cb/Cr。
void Yuv(const Tile& t, View ya, View uv, Bytes& output, bool flip_y,
         std::stop_token stop) {
  const int cw = t.texture_width / 2, ch = t.texture_height / 2;
  auto read2 = [](View src, int stride, int x, int y) {
    auto block = src.data() + ((y / 4) * stride + x / 4) * 16;
    int i = y % 4 * 4 + x % 4;
    return std::array<float, 2>{Channel<float>(block, i),
                                Channel<float>(block + 8, i)};
  };
  // 在亮度像素中心双线性采样两行色度。用三行环形缓冲兼顾向前与向后查相邻行。
  std::vector<std::array<float, 2>> rows[3];
  for (auto& row : rows)
    row.resize(cw);
  int last = -1;
  for (int j = 0; j < t.height; ++j) {
    if (stop.stop_requested())
      return;
    int y = t.y + j, v = std::min(y / 2, ch - 1);
    int v1 = std::clamp(v + (y % 2 ? 1 : -1), 0, ch - 1);
    while (last < std::max(v, v1)) {
      last = std::max(last + 1, v - 1);
      for (int i = 0; i < cw; ++i)
        rows[last % 3][i] = read2(uv, (cw + 3) / 4, i, last);
    }
    auto& a = rows[v % 3];
    auto& b = rows[v1 % 3];
    for (int i = 0; i < t.width; ++i) {
      int x = t.x + i, u = std::min(x / 2, cw - 1),
          u1 = std::clamp(u + (x % 2 ? 1 : -1), 0, cw - 1);
      auto chroma = [&](int c) {
        return ((9 * a[u][c] + 3 * a[u1][c] + 3 * b[u][c] + b[u1][c]) / 16 -
                128) *
               (255.f / 254);
      };
      auto [l, alpha] = read2(ya, (t.texture_width + 3) / 4, x, y);
      auto cb = chroma(0), cr = chroma(1);
      auto dst =
          output.data() + ((flip_y ? t.height - 1 - j : j) * t.width + i) * 4;
      dst[0] = Byte(std::clamp(l + 1.5748f * cr, 0.f, 255.f));
      dst[1] = Byte(std::clamp(l - .187324f * cb - .468124f * cr, 0.f, 255.f));
      dst[2] = Byte(std::clamp(l + 1.8556f * cb, 0.f, 255.f));
      dst[3] = Byte(alpha);
    }
  }
}
}  // namespace

View File::Slice(std::size_t pos, std::size_t size) const {
  Require(pos <= data.size() && size <= data.size() - pos);
  return View(data).subspan(pos, size);
}

std::uint32_t File::U32(std::size_t off) const {
  auto b = Slice(off, 4);
  return b[0] | b[1] << 8 | b[2] << 16 | std::uint32_t(b[3]) << 24;
}

float File::Real(std::size_t offset) const {
  float value = std::bit_cast<float>(U32(offset));
  Require(std::isfinite(value));
  return value;
}

std::string File::Name(std::size_t offset) const {
  Require(offset < data.size());
  auto tail = Slice(offset, std::min<std::size_t>(4096, data.size() - offset));
  auto end = std::find(tail.begin(), tail.end(), 0);
  Require(end != tail.end());
  return Text(tail.first(std::size_t(end - tail.begin())));
}

File Read(const fs::path& path, std::size_t max) {
  if (!Regular(path))
    return {};
  AssetInput stream(path, std::ios::binary | std::ios::ate);
  auto n = stream.tellg();
  Require(n > 0 && std::uint64_t(n) <= max);
  File file{Bytes(std::size_t(n))};
  stream.seekg(0);
  Require(bool(stream.read(reinterpret_cast<char*>(file.data.data()), n)));
  return file;
}

std::string Lower(std::string key) {
  for (char& c : key)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return key;
}

std::string PvCode(int pv) {
  auto key = std::to_string(pv);
  return key.size() >= 3 ? key : std::string(3 - key.size(), '0') + key;
}

namespace {
// 解包只针对选中的一套图集。数据库中提供的模板别名与内置名共用同一份原始像素。
Atlas LoadSet(const Rom& paths, const std::string& stem,
              const detail::SpriteSet* set, bool aliases_only = false) {
  const auto name = "spr_" + stem + ".bin";
  auto loose = paths.Local("2d/" + name);
  if (Regular(loose))
    return Classic(std::make_shared<File>(Read(loose, kLimit)), set,
                   aliases_only);
  auto path = paths.Local("2d/spr_" + stem + ".farc");
  if (!Regular(path))
    return {};
  auto entry = ArchiveRead(path, name);
  if (entry.empty())
    return {};
  Require(entry.size() <= kLimit);
  return Classic(std::make_shared<File>(File{std::move(entry)}), set,
                 aliases_only);
}
}  // namespace

Atlas Load(const fs::path& root, const std::string& stem) {
  if (!detail::ValidStem(stem))
    return {};
  Rom paths;
  paths.root = root;
  auto index = detail::SpriteIndex::Get(paths);
  auto found = index->sprites.find(stem);
  const auto* set = found == index->sprites.end() ? nullptr : &found->second;
  auto atlas = LoadSet(paths, set ? set->file : stem, set);
  if (atlas.empty() && set && set->file != stem)
    atlas = LoadSet(paths, stem, nullptr);
  if (stem == "sel_pvtmb") {
    // 扩展集只引入数据库明确声明的缩略图，不能把同一集中的其它图块也混入选曲列表。
    for (const auto& [_, extra] : index->extra_thumbnails) {
      try {
        auto added = LoadSet(paths, extra.file, &extra, true);
        for (auto& [id, tile] : added)
          atlas.insert_or_assign(id, std::move(tile));
      } catch (const std::runtime_error&) {
        // 附加包不完整时仍保留原始缩略图。
      }
    }
  }
  return atlas;
}

fs::path AnimationPath(const fs::path& root, const std::string& stem) {
  if (!detail::ValidStem(stem))
    return {};
  Rom paths;
  paths.root = root;
  const auto index = detail::SpriteIndex::Get(paths);
  if (auto it = index->animations.find(stem);
      it != index->animations.end() && it->second != stem) {
    auto path = paths.Local("2d/aet_" + it->second + ".bin");
    if (Regular(path))
      return path;
  }
  return paths.Local("2d/aet_" + stem + ".bin");
}

SceneImage Tile::Decode(bool flip_y) const {
  return Decode(flip_y, {});
}

SceneImage Tile::Decode(bool flip_y, std::stop_token stop) const {
  if (stop.stop_requested())
    return {};
  Validate(*this);
  auto input = file->Slice(begin, size);
  auto plane = PlaneSize(texture_width, texture_height, format);
  Require(input.size() >= plane);
  SceneImage image{width, height, Bytes(std::size_t(width) * height * 4)};
  if (format == 11) {
    auto n = PlaneSize(texture_width / 2, texture_height / 2, 11);
    Require(chroma != 0);
    Yuv(*this, input.first(plane), file->Slice(chroma, n), image.rgba, flip_y,
        stop);
    if (stop.stop_requested())
      return {};
  } else
    for (int row = 0; row < height; ++row) {
      if (stop.stop_requested())
        return {};
      int v = y + (flip_y ? height - 1 - row : row);
      for (int i = 0; i < width; ++i) {
        int u = x + i;
        auto dst = image.rgba.data() + (row * width + i) * 4;
        if (format == 1 || format == 2) {
          auto p = input.data() + (v * texture_width + u) * (format + 2);
          dst[0] = p[0];
          dst[1] = p[1];
          dst[2] = p[2];
          dst[3] = format == 2 ? p[3] : 255;
        } else {
          auto block =
              input.data() + ((v / 4) * ((texture_width + 3) / 4) + u / 4) *
                                 (format < 8 ? 8 : 16);
          Colour(block, v % 4 * 4 + u % 4, format, dst);
        }
      }
    }
  return image;
}

namespace {
// 仅接受完整的 pv_数字 文件主名，不能把歌手、混音等变体后缀解释为其他歌曲。
std::string SharedArtId(const fs::path& audio) {
  const auto name = audio.stem().u8string();
  const auto stem = Lower(std::string(name.begin(), name.end()));
  if (!stem.starts_with("pv_"))
    return {};
  int number{};
  auto end = stem.data() + stem.size();
  auto [p, error] = std::from_chars(stem.data() + 3, end, number);
  return error == std::errc{} && p == end && number >= 0 ? PvCode(number)
                                                         : std::string{};
}

// AET 的封面槽是正方形。用透明边距居中放置宽图，既不裁掉左右内容，也不拉伸纹理。
Tile SquareJacket(const Tile& tile) {
  if (tile.width == tile.height)
    return tile;
  const int edge = std::max(tile.width, tile.height);
  Require(edge > 0 && edge <= 8192 && edge * edge <= (32 << 20));
  const auto image = tile.Decode(false);
  auto file = std::make_shared<File>();
  file->data.resize(std::size_t(edge) * edge * 4);
  int x = (edge - image.width) / 2, y = (edge - image.height) / 2;
  for (int row = 0; row < image.height; ++row)
    std::copy_n(image.rgba.data() + 4 * row * image.width, 4 * image.width,
                file->data.data() + 4 * ((y + row) * edge + x));
  return {0, 0, edge, edge, edge, edge, 2, file, 0, file->data.size()};
}

// 图集损坏只影响对应的可选插图，不应中断选曲、载入或结算。
Atlas OptionalAtlas(const AtlasLookup& load, const std::string& stem) {
  try {
    return load(stem);
  } catch (const std::runtime_error&) {
    return {};
  }
}

// 逐层补缺，保留歌曲自己的标志和背景。仅当两套完整封面均不可用时才访问缩略图。
SongArt GatherArt(int pv, const AtlasLookup& load, const fs::path& audio,
                  const Atlas* thumbnails) {
  SongArt result;
  const auto id = PvCode(pv);
  auto append = [&](const std::string& code, JacketSource source) {
    const auto atlas = OptionalAtlas(load, "sel_pv" + code);
    for (const std::string key : {"song_bg", "song_jk", "song_logo"}) {
      auto tile = atlas.find(key + code);
      if (tile != atlas.end() &&
          result.layers.try_emplace(key, tile->second).second &&
          key == "song_jk")
        result.jacket = source;
    }
  };
  append(id, JacketSource::kOriginal);
  if (result.layers.size() == 3)
    return result;
  const auto other = SharedArtId(audio);
  if (!other.empty() && id != other)
    append(other, JacketSource::kSharedAudio);
  if (result.jacket != JacketSource::kNone)
    return result;
  Atlas local;
  if (!thumbnails) {
    local = OptionalAtlas(load, "sel_pvtmb");
    thumbnails = &local;
  }
  auto thumb = thumbnails->find(id);
  if (thumb == thumbnails->end() && !other.empty())
    thumb = thumbnails->find(other);
  if (thumb != thumbnails->end()) {
    try {
      result.layers.emplace("song_jk", SquareJacket(thumb->second));
      result.jacket = JacketSource::kThumbnail;
    } catch (const std::runtime_error&) {
      // 无有效小图时只显示已有的背景和标志。
    }
  }
  return result;
}
}  // namespace

SongArt ResolveSongArt(const Song& song, const AtlasLookup& load,
                       const Atlas* thumbnails) {
  return GatherArt(song.id, load, song.audio_path, thumbnails);
}
}  // namespace sprites

SceneImage ShirtImage(const fs::path& rom_root, int shirt) {
  if (shirt < 0)
    throw std::invalid_argument("Invalid shirt number");
  auto name = "cus_tshirt" + sprites::PvCode(shirt);
  auto atlas = sprites::Load(rom_root, name);
  auto body = atlas.find("body");
  if (body == atlas.end())
    throw std::runtime_error("Missing shirt BODY in " + name);
  const auto& tile = body->second;
  if (tile.x || tile.y || tile.width != tile.texture_width ||
      tile.height != tile.texture_height)
    throw std::runtime_error("Unexpected shirt atlas in " + name);
  // 4K 预设采用 2×2 盒式滤波，匹配基础服装使用的首级缩略图。
  auto image = tile.Decode(false);
  if (image.width != 4096 || image.height != 2048)
    return image;
  SceneImage mip{image.width / 2, image.height / 2,
                 sprites::Bytes(image.rgba.size() / 4)};
  int stride = image.width * 4;
  for (int y = 0; y < mip.height; ++y)
    for (int x = 0; x < mip.width; ++x) {
      auto p = image.rgba.data() + 2 * y * stride + x * 8;
      auto dst = mip.rgba.data() + (y * mip.width + x) * 4;
      for (int c = 0; c < 4; ++c)
        dst[c] = std::uint8_t(
            (p[c] + p[c + 4] + p[stride + c] + p[stride + 4 + c] + 2) / 4);
    }
  return mip;
}

SceneImage LoadCover(const fs::path& rom, int pv, const fs::path& audio) {
  if (pv < 0)
    return {};
  try {
    auto art = sprites::GatherArt(
        pv, [&](const auto& stem) { return sprites::Load(rom, stem); }, audio,
        nullptr);
    if (auto tile = art.layers.find("song_jk"); tile != art.layers.end())
      return tile->second.Decode();
  } catch (const std::runtime_error&) {
  }
  return {};
}

}  // namespace anydiva
