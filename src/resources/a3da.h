#ifndef ANYDIVA_SRC_RESOURCES_A3DA_H_
#define ANYDIVA_SRC_RESOURCES_A3DA_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include "platform/number.h"
#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/scene.h"

namespace anydiva::object {
struct ObjectFiles;
}

namespace anydiva::a3da {
namespace fs = std::filesystem;
using Text = std::string_view;
/// 键和值均引用当前 A3DA 文本。离开解析作用域前，持久数据必须自行复制。
using Props = std::unordered_map<Text, Text>;
constexpr double kForever = std::numeric_limits<double>::infinity();
constexpr SceneMatrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

/// 将 ROM 的 ASCII 标识符统一为大写，保留其他字节。
inline std::string Upper(Text name) {
  std::string out(name);
  for (char& c : out)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  return out;
}

/// 以至少三位十进制数生成 PV 文件编号。
inline std::string Id3(int i) {
  std::string id = std::to_string(i);
  return i < 10 ? "00" + id : i < 100 ? "0" + id : id;
}

/// 纹理序列仅保留选定层级的压缩数据。缺帧时继续使用静态材质。
struct StageTextures {
  struct Frame {
    std::uint32_t width, height, format;
    std::vector<std::uint8_t> bytes;
  };

  std::set<std::string> patterns;
  std::map<std::string, Frame, std::less<>> frames;
  std::size_t compressed_bytes{};
  /// 为舞台追加可复用的流式纹理槽。
  void Reserve(StageScene& scene) const;
  /// 取指定序列帧，同一代仍在使用的槽位不可覆盖。失败返回 −1。
  int Sample(StageScene& scene, std::uint64_t generation,
             const std::string& name, int index) const;
};

/// 仅在本次加载期间保存可选的原始高分辨率 mip。合并外部物件后才能确定最终驻留成本。
struct StageDetail {
  StageFormats formats;
  std::size_t limit{}, compressed_bytes{};
  std::map<std::uint32_t, StageTextures::Frame> frames;
  // 保存已校验的完整 BC 链。舞台合并完成后才按可用预算选择起始层级。
  std::map<std::uint32_t, SceneImage> packed;

  /// 优先保障相邻舞台预取，基础资源超出份额时完全保留当前清晰度。
  explicit StageDetail(std::size_t cache_bytes, StageFormats supported = {})
      : formats(supported),
        limit(std::min<std::size_t>(cache_bytes / 2, 256u << 20)) {}

  /// 在动画槽预留后升级静态图。坏的可选 mip 沿用已成功解码的原图，取消则立即向上传播。
  void Apply(StageScene& scene, const std::atomic_bool* stop) const;
};

/// 同一次舞台构建中，主物件和外部物件可能依赖同一份大型纹理库。
/// 只保留最近一份原始库，构建结束即释放。输出图像和动画帧独立拥有各自的字节。
class StageMeshLoader {
  const std::atomic_bool* stop_;
  StageDetail* extra_;
  fs::path bank_path_;
  std::unique_ptr<const object::ObjectFiles> shared_;

 public:
  /// stop 借用至本次主舞台及外部网格加载结束，独立模型检查可留空。
  /// extra 由场景加载方持有，独立网格检查无需缓存可选层。
  explicit StageMeshLoader(const std::atomic_bool* stop = nullptr,
                           StageDetail* extra = nullptr);
  ~StageMeshLoader();

  /// 从原始物件集读取几何及纹理。跨场景加载时可只选择指定 UID 和形变前缀。
  StageScene Load(const fs::path& path, const Rom* rom, StageTextures* textures,
                  const Stage* stage = nullptr,
                  const std::set<std::string>* selected = nullptr,
                  const std::set<std::string>* shape_prefixes = nullptr);
};

/// 完整解析整数，空值或尾部含杂项时使用给定回退值。
inline int Integer(Text text, int fallback = -1) {
  if (text.empty())
    return fallback;
  int n;
  auto [last, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
  return ec == std::errc{} && last == text.data() + text.size() ? n : fallback;
}

/// 严格解析有限浮点数，格式错误时抛出 invalid_argument。
inline float Number(Text text) {
  if (text.starts_with('+'))
    text.remove_prefix(1);
  float x;
  if (!text.empty()) {
    auto [last, ec] =
        platform::FromChars(text.data(), text.data() + text.size(), x);
    if (ec == std::errc{} && last == text.data() + text.size() &&
        std::isfinite(x))
      return x;
  }
  throw std::invalid_argument("Invalid A3DA number");
}

/// 在临时属性表中查找字段，返回对原文本或缺省值的引用。
inline Text Get(const Props& p, Text key, Text fallback = {}) {
  auto it = p.find(key);
  return it == p.end() ? fallback : it->second;
}

/// 按行读取键值对，只在首个等号处分割，并兼容 CRLF。
template <class Fn>
void Lines(Text text, Fn each) {
  while (!text.empty()) {
    auto end = text.find('\n');
    auto line = text.substr(0, end);
    if (line.ends_with('\r'))
      line.remove_suffix(1);
    auto eq = line.find('=');
    if (eq != Text::npos)
      each(line.substr(0, eq), line.substr(eq + 1));
    if (end == Text::npos)
      break;
    text.remove_prefix(end + 1);
  }
}

/// 将 A3DC 的属性段和二进制曲线还原为同一份内存属性表。损坏的成员返回空串。
std::string ReadBinaryClip(Text bytes);

/// 只读 A3DA 所用的两种未压缩 FARC 目录。仅按请求将单个成员读入内存。
struct Clips {
  struct Entry {
    std::uint32_t offset, size;
  };

  std::map<std::string, Entry> entries;
  AssetInput file;

  /// 检查目录大小、成员边界及链接。不可用的可选归档保持空目录。
  explicit Clips(const fs::path& path) {
    std::error_code error;
    if (!AssetIsFile(path, error))
      return;
    file.open(path, std::ios::binary | std::ios::ate);
    auto size = file.tellg();
    if (size < 12)
      return;
    auto big = [](const char* bytes) {
      auto b = reinterpret_cast<const std::uint8_t*>(bytes);
      return std::uint32_t(b[0]) << 24 | std::uint32_t(b[1]) << 16 |
             std::uint32_t(b[2]) << 8 | b[3];
    };
    char header[8];
    file.seekg(0);
    if (!file.read(header, sizeof header))
      return;
    auto count = big(header + 4);
    bool extended = Text(header, 4) == "FARC";
    if ((!extended && Text(header, 4) != "FArc") || count < 4 ||
        count > 4194304 || count + 8 > size)
      return;
    std::string table(count, '\0');
    if (!file.read(table.data(), count) || (extended && big(table.data())))
      return;
    std::size_t stride = extended ? 16 : 8;
    for (std::size_t pos = extended ? 24 : 4; pos < count;) {
      auto end = table.find('\0', pos);
      if (end == Text::npos || end <= pos || end + 1 + stride > count)
        break;
      auto ptr = table.data() + end + 1;
      Entry entry{big(ptr), big(ptr + 4)};
      if (end - pos <= 255 && (!extended || !big(ptr + 12)) &&
          entry.size >= 16 && entry.size <= 64 * 1024 * 1024 &&
          entry.offset >= count + 8 &&
          std::int64_t(entry.offset) + entry.size <= size)
        entries.emplace(Upper(Text(table).substr(pos, end - pos)), entry);
      pos = end + 1 + stride;
    }
  }

  /// 归档成员名决定身份，不使用转换工具残留的内部文件名。纯文本成员原样返回。
  std::string Read(Text name) {
    auto it = entries.find(Upper(name));
    if (it == entries.end())
      return {};
    auto [offset, size] = it->second;
    std::string result(size, '\0');
    file.seekg(offset);
    if (!file.read(result.data(), size))
      return {};
    if (result.starts_with("#A3DC"))
      return ReadBinaryClip(result);
    if (!result.starts_with("#A3DA"))
      return {};
    return result;
  }
};

/// 标量关键帧曲线。帧号可重复，入切线与出切线以每帧变化量表示。
struct Curve {
  struct Key {
    float frame, value, in, out;
  };

  int type{}, pre{}, post{};
  float constant{};
  std::vector<Key> keys;

  /// 未赋值的通道默认为常量零。
  Curve() = default;

  /// 读取常量、紧凑数组或逐键数据。仅缺少 type 时采用 fallback，显式 type=0 保持零。
  Curve(const Props& p, const std::string& name, float fallback = 0,
        bool extrapolate = false) {
    auto interpolation = Get(p, name + ".type");
    if (interpolation.empty()) {
      constant = fallback;
      return;
    }
    type = Integer(interpolation);
    if (type == 0)
      return;
    if (type == 1) {
      constant = Number(Get(p, name + ".value"));
      return;
    }
    if (extrapolate) {
      pre = Integer(Get(p, name + ".ep_type_pre"), 0);
      post = Integer(Get(p, name + ".ep_type_post"), 0);
    }
    auto append = [&](Text& list, int width) {
      Key key{};
      int n = 0;
      while (!list.empty() && n < width) {
        auto comma = list.find(',');
        float value = Number(list.substr(0, comma));
        if (n == 0)
          key.frame = value;
        if (n == 1)
          key.value = value;
        if (n == 2)
          key.in = key.out = value;
        if (n == 3)
          key.out = value;
        ++n;
        list.remove_prefix(comma == Text::npos ? list.size() : comma + 1);
      }
      if (n == 0 || (!keys.empty() && keys.back().frame > key.frame))
        throw std::invalid_argument("Invalid A3DA key order");
      keys.push_back(key);
      return n;
    };
    auto raw = Get(p, name + ".raw_data.value_list");
    if (!raw.empty()) {
      int kind = Integer(Get(p, name + ".raw_data_key_type"));
      int size = Integer(Get(p, name + ".raw_data.value_list_size"));
      if (kind < 0 || kind > 3 || size < 1 || size > 2000000 ||
          size % (kind + 1))
        throw std::invalid_argument("Invalid A3DA raw key stride");
      for (int i = 0; i < size; i += kind + 1)
        if (append(raw, kind + 1) != kind + 1)
          throw std::invalid_argument("Truncated A3DA raw keys");
      if (!raw.empty())
        throw std::invalid_argument("Extra A3DA raw keys");
    } else {
      int count = Integer(Get(p, name + ".key.length"));
      if (count < 1 || count > 500000 || std::size_t(count) > p.size())
        throw std::invalid_argument("Invalid A3DA key count");
      keys.reserve(count);
      for (int i = 0; i < count; ++i) {
        auto row = Get(p, name + ".key." + std::to_string(i) + ".data");
        if (row.starts_with('('))
          row.remove_prefix(1);
        if (row.ends_with(')'))
          row.remove_suffix(1);
        append(row, 4);
        if (!row.empty())
          throw std::invalid_argument("Extra A3DA key columns");
      }
    }
  }

  /// 按局部帧号采样，支持循环和外推。cut 与 f 同为局部帧，缺省无切镜。
  float At(double f, double cut = kForever) const {
    if (keys.empty())
      return constant;
    auto& first = keys.front();
    auto& last = keys.back();
    double offset = 0;
    if (f < first.frame || f > last.frame) {
      bool before = f < first.frame;
      int mode = before ? pre : post;
      auto& edge = before ? first : last;
      double span = last.frame - first.frame;
      if (mode <= 0 || mode > 4 || span <= 0)
        return edge.value;
      if (mode == 1) {
        double slope = before ? first.in : last.out;
        if (type == 2) {
          auto& other = before ? keys[1] : keys[keys.size() - 2];
          slope = other.frame == edge.frame
                      ? 0
                      : (other.value - edge.value) / (other.frame - edge.frame);
        }
        return float(edge.value + slope * (f - edge.frame));
      }
      double cycle = std::floor((f - first.frame) / span);
      f -= cycle * span;
      if (mode == 3)
        offset = cycle * (last.value - first.value);
      if (mode == 4 && std::fmod(cycle, 2.0) != 0)
        f = last.frame - (f - first.frame);
    }
    auto hi = std::upper_bound(
        keys.begin(), keys.end(), f,
        [](double frame, const Key& k) { return frame < k.frame; });
    if (hi == keys.begin())
      return first.value;
    if (hi == keys.end())
      return float(last.value + offset);
    auto& a = hi[-1];
    auto& b = *hi;
    double dt = b.frame - a.frame;
    // 切镜前不足一帧时保持旧值，避免插向下一套场景。重复时间戳由右端关键帧决定。
    if (dt <= 1.0001 && std::abs(b.frame - cut) < .0011 &&
        (hi + 1 == keys.end() || hi[1].frame != b.frame))
      return a.value;
    double t = (f - a.frame) / dt;
    if (type == 2)
      return float(offset + a.value + t * (b.value - a.value));
    if (type != 3)
      return float(offset + a.value);
    return float(offset + a.value + (b.value - a.value) * t * t * (3 - 2 * t) +
                 dt * t * (1 - t) * ((1 - t) * a.out - t * b.in));
  }
};

/// 按列主序组合父矩阵和局部矩阵，返回世界变换。
inline SceneMatrix Compose(const SceneMatrix& parent,
                           const SceneMatrix& local) {
  SceneMatrix world{};
  for (int col = 0; col < 4; ++col)
    for (int row = 0; row < 4; ++row)
      for (int k = 0; k < 4; ++k)
        world[4 * col + row] += parent[4 * k + row] * local[4 * col + k];
  return world;
}

/// 模型节点与 camera_root 共用的 A3DA 变换，矩阵顺序为 T × Rz × Ry × Rx × S。
struct TransformTrack {
  std::array<Curve, 3> scale, rotation, translation;

  /// 按字段前缀读取三个轴。缺失缩放默认为 1，缺失平移或旋转为 0。
  void Read(const Props& p, const std::string& prefix,
            bool extrapolate = false) {
    for (int i = 0; i < 3; ++i) {
      char c = "xyz"[i];
      scale[i] = Curve(p, prefix + "scale." + c, 1, extrapolate);
      rotation[i] = Curve(p, prefix + "rot." + c, 0, extrapolate);
      translation[i] = Curve(p, prefix + "trans." + c, 0, extrapolate);
    }
  }

  /// 以同一帧和切镜边界求各轴变换，角度为弧度。
  SceneMatrix Transform(double frame, double cut = kForever) const {
    const float x = rotation[0].At(frame, cut), y = rotation[1].At(frame, cut),
                z = rotation[2].At(frame, cut);
    const float cx = std::cos(x), cy = std::cos(y), cz = std::cos(z);
    const float sx = std::sin(x), sy = std::sin(y), sz = std::sin(z);
    const float a = scale[0].At(frame, cut), b = scale[1].At(frame, cut),
                c = scale[2].At(frame, cut);
    return {a * cz * cy,
            a * sz * cy,
            -a * sy,
            0,
            b * (cz * sy * sx - sz * cx),
            b * (sz * sy * sx + cz * cx),
            b * cy * sx,
            0,
            c * (cz * sy * cx + sz * sx),
            c * (sz * sy * cx - cz * sx),
            c * cy * cx,
            0,
            translation[0].At(frame, cut),
            translation[1].At(frame, cut),
            translation[2].At(frame, cut),
            1};
  }
};

/// 舞台或道具层级的节点。parent 为父节点下标，负值表示根节点。
struct Node : TransformTrack {
  std::string uid;
  Curve visibility;
  int parent = -1, shape = -1, offset = 0;
  std::vector<std::size_t> batches;
  std::map<int, std::vector<std::size_t>> shapes;
};

/// 将眼点或兴趣点从相机局部空间变换到世界空间。景深也使用同一眼点。
inline std::array<float, 3> CameraPoint(const SceneMatrix& root,
                                        const std::array<Curve, 3>& local,
                                        double frame, double cut) {
  const float x = local[0].At(frame, cut), y = local[1].At(frame, cut),
              z = local[2].At(frame, cut);
  std::array<float, 3> result;
  for (int i = 0; i < 3; ++i)
    result[i] = root[i] * x + root[4 + i] * y + root[8 + i] * z + root[12 + i];
  return result;
}

/// 返回镜头局部帧和下次切镜边界。场次或镜头任一切换都截断插值。
/// DSC 时刻量化至十万分之一秒，接近整数帧时校正误差，但不提前进入下一镜。
inline std::pair<double, double> CameraTime(const ChartTimeline& tl,
                                            const CameraCue& cue, double t) {
  auto boundary = [t](const auto& events) {
    auto next = std::upper_bound(
        events.begin(), events.end(), t,
        [](double seconds, const auto& event) { return seconds < event.time; });
    return next == events.end() ? kForever : next->time;
  };
  double next = std::min(boundary(tl.fields), boundary(tl.cameras));
  double cut = cue.frame + (next - cue.time) * 60;
  double frame = cue.frame + (t - cue.time) * 60;
  double nearest = std::round(frame);
  if (std::abs(frame - nearest) < .0011 && std::abs(nearest - cut) > .0011)
    frame = nearest;
  return {frame, cut};
}

}  // namespace anydiva::a3da

#endif  // ANYDIVA_SRC_RESOURCES_A3DA_H_
