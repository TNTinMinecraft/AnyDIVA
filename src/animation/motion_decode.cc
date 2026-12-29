#include <bit>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>

#include "animation/motion_internal.h"
#include "resources/archive.h"
#include "resources/asset_io.h"

namespace anydiva::mot {
namespace {
constexpr int kMaxBank = 192 * 1024 * 1024;

// 解析失败时立即放弃当前片段，避免后续采样引用不完整的偏移表。
void Require(bool condition, const char* message = "Invalid MOT data") {
  if (!condition)
    throw std::runtime_error(message);
}

// 从已验证的范围读取小端值，不要求原地址按四字节对齐。
std::uint32_t Le(const std::uint8_t* p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | (std::uint32_t(p[3]) << 24);
}
}  // namespace

std::string Upper(std::string_view value) {
  std::string result(value);
  for (auto& c : result)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  return result;
}

Bytes LoadFile(const fs::path& file, std::size_t limit) {
  if (!AssetIsFile(file))
    throw std::runtime_error("Missing motion data " + file.filename().string());
  AssetInput input(file, std::ios::binary | std::ios::ate);
  auto size = input.tellg();
  Require(size > 0 && static_cast<std::uint64_t>(size) <= limit,
          "Motion file size");
  Bytes data(static_cast<std::size_t>(size));
  Require(bool(input.seekg(0).read(reinterpret_cast<char*>(data.data()), size)),
          "Short motion file");
  return data;
}

void Reader::Check(int at, int count, int stride) const {
  Require(at >= 0 && count >= 0 && stride > 0 &&
              std::int64_t(at) + std::int64_t(count) * stride <=
                  static_cast<std::int64_t>(bytes.size()),
          "Motion offset outside input");
}

int Reader::Word(int at) const {
  Check(at, 4);
  return std::bit_cast<std::int32_t>(Le(bytes.data() + at));
}

int Reader::Half(int at) const {
  Check(at, 2);
  return bytes[at] | (bytes[at + 1] << 8);
}

float Reader::Number(int at) const {
  return std::bit_cast<float>(Word(at));
}

std::string Reader::Name(int at) const {
  auto ptr = Word(at);
  Check(ptr, 1);
  auto first = reinterpret_cast<const char*>(bytes.data() + ptr);
  auto last = static_cast<const char*>(
      std::memchr(first, 0, std::min<std::size_t>(1024, bytes.size() - ptr)));
  Require(ptr > 0 && last && last > first, "Invalid motion string");
  return {first, last};
}

int Skeleton::Find(std::string_view name) const {
  auto it = lookup.find(Upper(name));
  return it == lookup.end() ? -1 : it->second;
}

Skeleton::Skeleton(const Rom& rom, std::string_view code) {
  auto bytes = LoadFile(rom.Local("bone_data.bin"), 16 * 1024 * 1024);
  Reader b{bytes};
  int count = b.Word(4), table = b.Word(8), labels = b.Word(12), header = -1;
  Require(b.Word(0) == 0x09102720 && count > 0 && count <= 64,
          "Invalid bone_data.bin");
  b.Check(table, count, 4);
  b.Check(labels, count, 4);
  for (int i = 0; i < count; ++i) {
    if (Upper(b.Name(labels + 4 * i)) == Upper(code)) {
      header = b.Word(table + 4 * i);
      break;
    }
  }
  if (header < 0)
    throw std::runtime_error("Unknown skeleton " + std::string(code));
  b.Check(header, 36);
  Require(b.Word(header + 4) == 195 && b.Word(header + 16) == 193 &&
              b.Word(header + 24) == 201,
          "Unsupported bone table dimensions");
  int defs = b.Word(header), points = b.Word(header + 8);
  int compact = b.Word(header + 20), full = b.Word(header + 28);
  b.Check(defs, 186, 12);
  b.Check(points, 195, 12);
  b.Check(compact, 193, 4);
  b.Check(full, 201, 4);
  for (int i = 0; i < 195; ++i) {
    int p = points + 12 * i;
    positions[i] = {b.Number(p), b.Number(p + 4), b.Number(p + 8)};
    Require(std::isfinite(rig::Length2(positions[i])), "Invalid bone position");
  }
  for (int i = 0; i < 201; ++i) {
    names[i] = b.Name(full + i * 4);
    Require(lookup.emplace(Upper(names[i]), i).second, "Duplicate bone");
  }
  std::array<int, 193> nodes;
  for (int i = 0; i < 193; ++i) {
    nodes[i] = Find(b.Name(compact + i * 4));
    Require(nodes[i] >= 0);
  }
  // 三个游标分别遍历完整节点、静态位置和 MOT 标量。指向链、两段链
  // 都有额外端点，父级和肘方向的引用则来自 193 项紧凑表。
  int node = 0, position = 0, offset = 0;
  for (int i = 0; i < 185; ++i) {
    int def = defs + i * 12, type = bytes[def];
    int points_used = type >= 5 ? 3 : type == 4 ? 2 : 1;
    int nodes_used = type >= 4 ? points_used + 1 : 1;
    int values_used = type >= 3 ? 6 : 3;
    Require(type <= 6 && node + nodes_used <= 201 &&
                position + points_used <= 195 && offset + values_used <= 576 &&
                names[node] == b.Name(def + 8),
            "Bad bone control");
    auto reference = [&](int id) {
      Require(id < 193 && nodes[id] < node, "Invalid bone reference");
      return nodes[id];
    };
    int parent = bytes[def + 1] ? reference(bytes[def + 2]) : -1;
    int pole = bytes[def + 3] ? reference(bytes[def + 3]) : -1;
    Require((!i) == (parent < 0) && (type == 5) == (pole >= 0));
    for (int j = 1; j < points_used; ++j)
      Require(positions[position + j].x > 0, "Invalid IK length");
    controls[i] = {
        type, node, offset, parent, pole, position, bytes[def + 5] != 0};
    node += nodes_used;
    position += points_used;
    offset += values_used;
  }
  Require(bytes[defs + 185 * 12] == 255 && node == 201 && position == 195 &&
          offset == 576);
}

namespace {
// 每个片段的关节排列可以不同。映射 192 组三元量到原始标量偏移，
// 根节点占两组，未绑定的数据库关节只消耗源位置。
std::array<int, 192> JointSources(const Reader& b, int end,
                                  std::span<const int> offsets) {
  std::array<int, 192> sources;
  sources.fill(-1);
  sources[1] = 3;
  for (int i = 0; i < 193; ++i) {
    auto bone = b.Half(end + i * 2);
    Require(static_cast<unsigned>(bone) < offsets.size(),
            "Invalid motion joint");
    int dest = offsets[bone];
    if (dest < 0)
      continue;
    Require((i == 0) == (dest == 0) && dest < 576 && dest % 3 == 0 &&
                sources[dest / 3] < 0,
            "Duplicate motion control");
    sources[dest / 3] = i ? 3 + i * 3 : 0;
  }
  Require(std::find(sources.begin(), sources.end(), -1) == sources.end(),
          "Incomplete motion controls");
  return sources;
}
}  // namespace

// 头部记录每个通道的两位类型。类型 2、3 的键时刻为 16 位整数，
// 键值区按四字节对齐，类型 3 每个值还跟随一个每帧变化量。
Clip::Clip(std::string id, std::shared_ptr<const Bytes> bank, int index,
           std::span<const int> offsets)
    : name(std::move(id)), bytes_(std::move(bank)) {
  // 一个键块至多有 65535 个 uint16 时刻和 65535 对 float 值，留出对齐余量再做偏移运算。
  constexpr auto max_curve_bytes = 65536 * (2 + 8);
  Require(bytes_ && bytes_->size() <=
                        std::numeric_limits<int>::max() - max_curve_bytes,
          "Missing or oversized MOT bank");
  Reader b{*bytes_};
  Require(index >= 0 && index < int(bytes_->size() / 16));
  int rec = index * 16;
  int h = b.Word(rec), flags = b.Word(rec + 4), p = b.Word(rec + 8),
      end = b.Word(rec + 12);
  b.Check(h, 4);
  b.Check(flags, 146);
  b.Check(end, 388);
  frames = b.Half(h + 2);
  Require((b.Half(h) & 0x3fff) == 583 && frames > 0 && p >= 0 && p <= end,
          "Unsupported MOT layout");
  auto sources = JointSources(b, end, offsets);
  std::array<Curve, 583> raw;
  for (int i = 0; i < 583; ++i) {
    auto& curve = raw[i];
    int kind = ((*bytes_)[flags + i / 4] >> (2 * (i % 4))) & 3;
    if (kind == 0)
      continue;
    if (kind == 1) {
      Require(p + 4 <= end);
      float value = b.Number(p);
      curve.constant = std::isfinite(value) ? value : 0;
      p += 4;
      continue;
    }
    Require(p + 2 <= end);
    int n = b.Half(p);
    curve.keys = n;
    curve.times = p + 2;
    curve.values = (curve.times + n * 2 + 3) & ~3;
    curve.stride = 4 * (kind - 1);
    p = curve.values + n * curve.stride;
    Require(n > 0 && p <= end);
    auto tick = [&](int key) { return b.Half(curve.times + key * 2); };
    for (int j = 1; j < n; ++j) {
      if (tick(j) >= tick(j - 1))
        continue;
      curve.order.resize(n);
      std::iota(curve.order.begin(), curve.order.end(), 0);
      std::stable_sort(curve.order.begin(), curve.order.end(),
                       [&](int a, int b) { return tick(a) < tick(b); });
      break;
    }
  }
  Require(p == end, "Trailing MOT key data");
  for (int k = 0; k < 583; ++k) {
    auto src = k >= 576 ? k : sources[k / 3] + k % 3;
    // 外层放置通道 576..582 保留原索引，可与已映射骨骼共享数据。
    curves_[k] = raw[src];
  }
  IndexHeadKeys();
}

void Clip::IndexHeadKeys() {
  Reader b{*bytes_};
  // 重排后的 CMN 根位置、胸部目标、颈部旋转、头部基座旋转和 MOT 外层旋转。
  // 仅检查连续整键，不对普通弧线重采样。重复时刻和乱序键沿用 Clip::At 的取值顺序。
  for (int base : {0, 18, 30, 39, 579}) {
    // 舞台远处的演员只要稍微绕原点转动，头部就可能移动半米。外层多收集候选，
    // 仍由实际关节距离和相邻步的变化决定是否需要保持左端。
    const float limit = base < 30 ? .16f : (base == 579 ? .1425f : .285f);
    for (int axis = 0; axis < 3; ++axis) {
      const auto& c = curves_[base + axis];
      if (c.keys < 2)
        continue;
      auto key = [&](int i) { return c.order.empty() ? i : c.order[i]; };
      auto tick = [&](int i) { return b.Half(c.times + 2 * key(i)); };
      int last = -2;
      float previous = 0;
      for (int i = 0; i < c.keys; ++i) {
        const int t = tick(i);
        if (i + 1 < c.keys && tick(i + 1) == t)
          continue;
        const float value = b.Number(c.values + c.stride * key(i));
        if (t == last + 1 && t < frames && std::abs(value - previous) > limit)
          head_keys_.push_back(static_cast<std::uint16_t>(t));
        last = t;
        previous = value;
      }
    }
  }
  std::sort(head_keys_.begin(), head_keys_.end());
  head_keys_.erase(std::unique(head_keys_.begin(), head_keys_.end()),
                   head_keys_.end());
}

bool Clip::MayCutAtHead(double first, double step) const {
  // 只处理与实际整键对齐的固定步。千分之一帧容差覆盖 DSC 的时间量化误差。
  if (head_keys_.empty() ||
      !(first >= 0 && first < frames && std::abs(step - 1.) <= .00001))
    return false;
  const int left = int(std::lround(first));
  return std::abs(first - left) <= .001 &&
         std::binary_search(head_keys_.begin(), head_keys_.end(), left + 1);
}

// 3F3FC0 仅在二分查键时转整数。重复时刻沿原文件顺序取末键，曲线本身用分数帧求值。
// 类型 3 的切线以每帧为单位，保留 3F4204 的运算顺序，避免改变短片段的插值结果。
float Clip::At(const Curve& curve, float frame) const {
  if (!curve.keys)
    return curve.constant;
  const auto* data = bytes_->data();
  auto value = [&](int offset) {
    float x = std::bit_cast<float>(Le(data + offset));
    return std::isfinite(x) ? x : 0.f;
  };
  int whole = int(frame);
  auto key = [&](int k) { return curve.order.empty() ? k : curve.order[k]; };
  auto tick = [&](int k) {
    auto p = data + curve.times + k * 2;
    return int(p[0]) | (int(p[1]) << 8);
  };
  int lo = 0, hi = curve.keys;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (tick(key(mid)) <= whole)
      lo = mid + 1;
    else
      hi = mid;
  }
  int left = key(std::max(0, lo - 1)), p = curve.values + curve.stride * left;
  float a = value(p);
  if (!lo || lo == curve.keys)
    return a;
  int x = tick(left);
  if (frame == x)
    return a;
  int right = key(lo), y = tick(right), q = curve.values + curve.stride * right;
  float b = value(q);
  if (y - frame <= 1e-6f)
    return b;
  float delta = frame - x, t = delta / (y - x);
  if (curve.stride == 4)
    return (a - b) * t * ((t + t - 3) * t) + a;
  float m = t - 1;
  float tangent = (m * value(p + 4) + t * value(q + 4)) * m * delta;
  return tangent + (m + m - 1) * (a - b) * (t * t) + a;
}

void Clip::Sample(double frame, Values& out) const {
  float f = std::isnan(frame)
                ? 0.f
                : float(std::clamp(frame, 0., double(frames - 1)));
  for (std::size_t k = 0; k < curves_.size(); ++k)
    out[k] = At(curves_[k], f);
}

void Clip::SampleRoot(double frame, Values& out) const {
  const float f = std::isnan(frame)
                      ? 0.f
                      : float(std::clamp(frame, 0., double(frames - 1)));
  for (int i = 0; i < 3; ++i)
    out[i] = At(curves_[i], f);
  for (int i = 576; i < 582; ++i)
    out[i] = At(curves_[i], f);
}

Vec Clip::OuterPosition(double frame) const {
  const float f = std::isnan(frame)
                      ? 0.f
                      : float(std::clamp(frame, 0., double(frames - 1)));
  return {At(curves_[576], f), At(curves_[577], f), At(curves_[578], f)};
}

Vec Clip::OuterRotation(double frame) const {
  const float f = std::isnan(frame)
                      ? 0.f
                      : float(std::clamp(frame, 0., double(frames - 1)));
  return {At(curves_[579], f), At(curves_[580], f), At(curves_[581], f)};
}

Library::Library(const Rom& source, const Skeleton& bank) : rom_(source) {
  auto db = ArchiveRead(rom_.Local("rob/mot_db.farc"), "mot_db.bin");
  Reader b{db};
  int names = b.Word(16), count = b.Word(20);
  Require(count > 0 && count <= 65536);
  b.Check(names, count, 4);
  std::unordered_map<std::string, int> dest;
  for (auto& c : bank.controls) {
    if (c.type >= 4) {
      dest[Upper(bank.names[c.node + (c.type == 4 ? 2 : 3)])] = c.offset;
      dest[Upper(bank.names[c.node])] = c.offset + 3;
    } else
      dest[Upper(bank.names[c.node])] = c.offset;
  }
  offsets_.resize(count, -1);
  for (int i = 0; i < count; ++i) {
    auto it = dest.find(Upper(b.Name(names + 4 * i)));
    if (it != dest.end())
      offsets_[i] = it->second;
  }

  // 公共姿态表存全局 MOT 编号，先用数据库映射到名称，不能直接用库内序号。
  auto file = rom_.Local("rob/rob_mot_tbl.bin");
  if (!AssetIsFile(file))
    return;
  // 姿态表只给出全局 MOT 编号。数据库归属已在挂载期按基础、DLC 与追加表顺序解析。
  auto common = ArchiveRead(file, "rob_cmn_mottbl.bin");
  Reader table{common};
  constexpr const char* chars[] = {"MIK", "RIN", "LEN", "LUK", "NER",
                                   "HAK", "KAI", "MEI", "SAK", "TET"};
  int rows = table.Word(0), width = table.Word(4), pointer = table.Word(8);
  Require(rows >= 1 && rows <= 10 && width >= 1 && width <= 4096);
  table.Check(pointer, rows, 8);
  for (int i = 0; i < rows; ++i) {
    int row = table.Word(pointer + 8 * i);
    if (row < 12 || table.Word(pointer + 8 * i + 4) <= 0)
      continue;
    int at = table.Word(row);
    table.Check(at, width, 4);
    auto& result = poses_[chars[i]];
    result.resize(width);
    for (int j = 0; j < width; ++j) {
      result[j] = rom_.MotionName(table.Word(at + 4 * j));
    }
  }
}

ClipPtr Library::Get(std::string_view name) {
  if (name.empty())
    return {};
  auto key = Upper(name);
  if (auto clip = clips_.find(key); clip != clips_.end())
    return clip->second;
  auto entry = rom_.Motion(key);
  if (!entry)
    return {};
  auto bank = banks_.find(entry->set);
  if (bank == banks_.end()) {
    auto path = rom_.MotionPath(key);
    if (path.empty())
      return {};
    auto raw = path.extension() == ".farc"
                   ? ArchiveRead(path, "mot_" + entry->set + ".bin")
                   : LoadFile(path, kMaxBank);
    // 完成校验后再发布缓存。损坏的库若提前放入，下次请求将跳过头部检查。
    Require(Reader{raw}.Word(0) == 16LL * (entry->count + 1LL),
            "MOT bank count mismatch");
    bank =
        banks_
            .emplace(entry->set, std::make_shared<const Bytes>(std::move(raw)))
            .first;
  }
  auto clip = std::make_shared<Clip>(key, bank->second, entry->index, offsets_);
  clip->set = entry->set;
  clip->motion_id = entry->id;
  return clips_[key] = std::move(clip);
}

ClipPtr Library::Common(std::string_view character, int slot,
                        std::string_view fallback) {
  auto it = poses_.find(Upper(character));
  if (it != poses_.end() && static_cast<unsigned>(slot) < it->second.size()) {
    if (auto pose = Get(it->second[slot]))
      return pose;
  }
  return Get(fallback);
}

}  // namespace anydiva::mot
