#include "sprites/sprites_aet.h"

#include <cmath>

namespace anydiva::sprites {

void Curve::Read(const File& f, std::size_t offset, std::size_t& remaining) {
  auto count = f.U32(offset);
  std::size_t start = f.U32(offset + 4);
  CheckAet(count <= remaining);
  remaining -= count;
  if (count == 1)
    keys.push_back({0, f.Real(start), 0});
  if (count < 2)
    return;
  // 多键曲线先存全部帧号，之后每帧交错存放值和每帧切线。
  f.Slice(start, 12 * count);
  keys.reserve(count);
  for (unsigned i = 0; i < count; ++i) {
    auto p = start + count * 4 + i * 8;
    float frame = f.Real(start + i * 4);
    CheckAet(!i || frame >= keys.back().frame);
    keys.push_back({frame, f.Real(p), f.Real(p + 4)});
  }
}

float Curve::At(float frame, float fallback) const {
  if (keys.empty())
    return fallback;
  if (frame <= keys.front().frame)
    return keys.front().value;
  if (frame >= keys.back().frame)
    return keys.back().value;
  auto it = std::upper_bound(keys.begin(), keys.end(), frame,
                             [](float n, const Key& k) { return n < k.frame; });
  if (it == keys.begin() || it == keys.end())
    return fallback;
  auto& a = *(it - 1);
  auto& b = *it;
  // 0x28BD15–0x28BD8E 先算单精度基函数，再分别加权两端的值和斜率。
  // 化简成差值插值会改变舍入，半像素附近会让位置或锚点跳到相邻像素。
  const float span = b.frame - a.frame;
  const float u = (frame - a.frame) / span;
  const float square = u * u, cube = square * u;
  const float slopes =
      (cube - (square + square) + u) * a.tangent + (cube - square) * b.tangent;
  const float values = (3.f * square - (cube + cube)) * b.value +
                       (cube + cube - 3.f * square + 1.f) * a.value;
  return slopes * span + values;
}

std::pair<float, float> Layer::LayoutAnchor(float frame,
                                            const Affine& matrix) const {
  float local = Time(frame);
  float x = curves[0].At(local), y = curves[1].At(local);
  return {matrix.x + matrix.a * x + matrix.c * y,
          matrix.y + matrix.b * x + matrix.d * y};
}

const std::string* Layer::Source(float frame) const {
  if (!video || video->names.empty())
    return nullptr;
  if (video->names.size() == 1)
    return &video->names.front();
  // 0x28F21C–0x28F223 先以 float 乘素材速率，再以 double 加偏差。
  // 进位只用于选取 SPR，不能改变位置、透明度或子合成的采样时刻。
  const float local = Time(frame) * video->rate;
  if (!std::isfinite(local))
    return nullptr;
  const double index = std::trunc(static_cast<double>(local) + .0001);
  return &video->names[std::size_t(
      std::clamp(index, 0., double(video->names.size() - 1)))];
}

namespace {
// 逐层变换三个基点，保留 Z 直至父链遍历结束。菜单及场次仍沿用已验证的布局路径。
Affine ProjectLayer(const Layer* layer, float frame, PixelGrid grid,
                    bool edit_effect) {
  struct Vec {
    float x = 0, y = 0, z = 0;
  };

  Vec axis[] = {{}, {1, 0, 0}, {0, 1, 0}};
  // 28FCA0 在缩放和旋转前分别对位置、锚点的 XY 舍入，负半值同样远离零。
  auto position = [grid, frame](const Curve& curve) {
    float v = curve.At(frame);
    return grid == PixelGrid::kRounded ? std::round(v) : v;
  };
  for (int depth = 0; layer && depth < 32; ++depth, layer = layer->parent) {
    const auto& q = layer->curves;
    axis[0].x -= position(q[0]);
    axis[0].y -= position(q[1]);
    axis[0].z -= edit_effect ? position(q[8]) : q[8].At(frame);
    float sx = q[5].At(frame, 1), sy = q[6].At(frame, 1),
          sz = q[15].At(frame, 1);
    for (auto& p : axis) {
      p.x *= sx;
      p.y *= sy;
      p.z *= sz;
    }
    auto rotate = [&](int k, float Vec::* i, float Vec::* j) {
      float angle = q[k].At(frame) * .01745329252f;
      if (angle == 0)
        return;
      float c = std::cos(angle), s = std::sin(angle);
      for (auto& p : axis) {
        auto a = p.*i, b = p.*j;
        p.*i = a * c - b * s;
        p.*j = a * s + b * c;
      }
    };
    if (layer->three_d && edit_effect) {
      // 29002E–2900DA 依次在矩阵右侧乘入两组 XYZ 旋转。直接作用到点时要反序，
      // X、Y 的角度取负，Z 仍顺时针。若先绕 Y 翻面，随后的 Z 偏转会指向另一侧。
      rotate(4, &Vec::x, &Vec::y);
      rotate(14, &Vec::x, &Vec::z);
      rotate(13, &Vec::z, &Vec::y);
      rotate(12, &Vec::x, &Vec::y);
      rotate(11, &Vec::x, &Vec::z);
      rotate(10, &Vec::z, &Vec::y);
    } else {
      if (layer->three_d) {
        rotate(10, &Vec::y, &Vec::z);
        rotate(11, &Vec::z, &Vec::x);
        rotate(12, &Vec::x, &Vec::y);
        rotate(13, &Vec::y, &Vec::z);
        rotate(14, &Vec::z, &Vec::x);
      }
      rotate(4, &Vec::x, &Vec::y);
    }
    axis[0].x += position(q[2]);
    axis[0].y += position(q[3]);
    // 28FFF3 反转位置 Z，锚点 Z 则与 XY 一起在缩放前扣除。
    axis[0].z += edit_effect ? -position(q[9]) : q[9].At(frame);
  }
  return {axis[1].x, axis[1].y, axis[2].x, axis[2].y, axis[0].x, axis[0].y};
}
}  // namespace

Affine Layer::Project(float frame, PixelGrid grid) const {
  return ProjectLayer(this, frame, grid, false);
}

Affine Layer::ProjectEffect(float frame, PixelGrid grid) const {
  return ProjectLayer(this, frame, grid, true);
}

std::size_t Bank::SceneOffset(const File& f) {
  std::size_t scene = 0;
  for (unsigned i = 0; i < 256; ++i) {
    auto p = f.U32(i * 4);
    if (!p)
      break;
    if (!i)
      scene = p;
    if (f.Name(f.U32(p)) == "MAIN") {
      scene = p;
      break;
    }
  }
  CheckAet(scene != 0);
  return scene;
}

namespace {
constexpr std::size_t kCompositionStride = 8;
constexpr std::size_t kVideoStride = 20;
constexpr std::size_t kLayerStride = 48;

// 单独绑定文件中的对象表，只有对齐且落在表内的偏移才转成指针。
template <class T>
const T* Record(const std::vector<T>& records, std::size_t table,
                std::size_t stride, std::size_t offset) {
  if (offset < table)
    return nullptr;
  const auto relative = offset - table;
  if (relative % stride || relative / stride >= records.size())
    return nullptr;
  return &records[relative / stride];
}

// 视频只索引精灵名。整个场景共用一份源名称预算，避免同一字段重复引用巨型数组。
void ReadVideos(const File& f, std::size_t table, std::vector<Video>& videos) {
  std::size_t remaining = 100000;
  for (std::size_t i = 0; i < videos.size(); ++i) {
    const auto offset = table + i * kVideoStride;
    auto& v = videos[i];
    auto size = f.U32(offset + 4);
    v.width = int(size & 65535);
    v.height = int(size >> 16);
    v.rate = f.Real(offset + 8);
    std::size_t count = f.U32(offset + 12), names = f.U32(offset + 16);
    CheckAet(count <= remaining);
    remaining -= count;
    v.names.reserve(count);
    for (std::size_t j = 0; j < count; ++j)
      v.names.push_back(Lower(f.Name(f.U32(names + 8 * j))));
  }
}

// 混合方式和轨道遮罩存储在同一字的不同字节。通道 0–7 为基本变换，8–15 是可选三维扩展。
void ReadMotion(const File& f, std::size_t motion, Layer& layer,
                std::size_t& keys) {
  auto mode = f.U32(motion);
  layer.blend = int(mode & 255);
  switch ((mode >> 16) & 255) {
    case 1:
      layer.matte = TrackMatte::kAlpha;
      break;
    case 3:
      layer.matte = TrackMatte::kLuma;
      break;
  }
  const std::size_t spatial = f.U32(motion + 68);
  layer.three_d = spatial != 0;
  for (int k = 0; k < 8; ++k) {
    layer.curves[k].Read(f, motion + 4 + 8 * k, keys);
    if (spatial)
      layer.curves[k + 8].Read(f, spatial + 8 * k, keys);
  }
}

// 先固定每个合成的节点地址，再统一处理可能向前引用的父链。隐藏节点也可能被用作锚点或遮罩。
void ReadLayers(const File& f, std::size_t comp_table, std::size_t video_table,
                Bank& bank) {
  std::map<std::size_t, const Layer*> addresses;
  std::size_t remaining = 65536, keys = 4000000;
  for (std::size_t i = 0; i < bank.comps.size(); ++i) {
    const auto header = comp_table + i * kCompositionStride;
    std::size_t n = f.U32(header), table = f.U32(header + 4);
    CheckAet(n <= remaining);
    remaining -= n;
    auto& comp = bank.comps[i];
    comp.resize(n);
    for (std::size_t j = 0; j < n; ++j) {
      const auto p = table + j * kLayerStride;
      auto& layer = comp[j];
      addresses[p] = &layer;
      layer.name = Lower(f.Name(f.U32(p)));
      layer.start = f.Real(p + 4);
      layer.end = f.Real(p + 8);
      layer.offset = f.Real(p + 12);
      layer.scale = f.Real(p + 16);
      auto flags = f.U32(p + 20), type = flags >> 24;
      std::size_t object = f.U32(p + 24), motion = f.U32(p + 40);
      layer.parent_address = f.U32(p + 28);
      if (!motion)
        continue;
      layer.active = (flags & 1) != 0;
      if (type == 1)
        layer.video = Record(bank.videos, video_table, kVideoStride, object);
      if (type == 3)
        layer.children =
            Record(bank.comps, comp_table, kCompositionStride, object);
      ReadMotion(f, motion, layer, keys);
    }
  }
  for (auto& comp : bank.comps) {
    for (auto& layer : comp) {
      auto it = addresses.find(layer.parent_address);
      if (it != addresses.end())
        layer.parent = it->second;
    }
  }
}
}  // namespace

Bank::Bank(const File& f) {
  auto scene = SceneOffset(f);
  fps = f.Real(scene + 12);
  auto w = f.U32(scene + 20), h = f.U32(scene + 24);
  CheckAet(w > 0 && h > 0 && fps > 0 && fps <= 1000);
  viewport = {1280.f / w, 0, 0, 720.f / h};
  std::size_t comp_count = f.U32(scene + 32), comp_table = f.U32(scene + 36);
  std::size_t video_count = f.U32(scene + 40), video_table = f.U32(scene + 44);
  CheckAet(comp_count && comp_count <= 32768 && video_count <= 65536);
  f.Slice(comp_table, kCompositionStride * comp_count);
  f.Slice(video_table, kVideoStride * video_count);
  comps.resize(comp_count);
  videos.resize(video_count);
  ReadVideos(f, video_table, videos);
  ReadLayers(f, comp_table, video_table, *this);
  for (const auto& layer : comps.back())
    roots.try_emplace(layer.name, &layer);
}

}  // namespace anydiva::sprites
