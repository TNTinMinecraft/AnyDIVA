#include "effects/particles.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iostream>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

#include "actors/props.h"
#include "animation/motion.h"
#include "effects/effects.h"
#include "effects/particle_motion.h"
#include "effects/particle_random.h"
#include "platform/number.h"
#include "resources/dsc.h"
#include "resources/object_set.h"
#include "resources/rom.h"

namespace anydiva {
namespace {
using namespace rig;
using object::Check;
using object::Lower;
using object::Reader;
using object::Word;
using Images = std::unordered_map<uint64_t, std::shared_ptr<const SceneImage>>;
constexpr float kFps = 60;
constexpr int kMaxParticles = 65536, kMaxBursts = 2000000;

// PV266 的停止事件沿用了旧镜号。仅容许忽略 eff_pv<编号>_c<镜号>_<效果> 中的镜号。
using CutKey = std::pair<std::string_view, std::string_view>;

// 返回借用原字符串的曲目与效果名，格式不完整时禁用模糊匹配。
std::optional<CutKey> ParseCutKey(std::string_view name) {
  constexpr std::string_view prefix = "eff_pv";
  if (!name.starts_with(prefix))
    return {};
  auto cut = name.find_first_not_of("0123456789", prefix.size());
  if (cut == name.npos || cut == prefix.size() ||
      !name.substr(cut).starts_with("_c"))
    return {};
  auto suffix = name.find_first_not_of("0123456789", cut + 2);
  if (suffix == name.npos || suffix == cut + 2 || name[suffix] != '_' ||
      suffix + 1 == name.size())
    return {};
  return CutKey{name.substr(0, cut), name.substr(suffix + 1)};
}

// Glitter 块长度包含子块，不含本块头。ENRS、POF0、EOFC 等兄弟块可按长度跳过。
struct Chunk {
  std::string tag;
  Reader body{}, nested{};
  Word version{};
  size_t bytes{};

  // 将同一份只读字节切为参数区与子块区，边界由 Reader::At 校验。
  explicit Chunk(Reader r) {
    tag = r.Fixed(0, 4);
    size_t size = r.U(4), offset = r.U(8), section = r.U(20);
    version = r.U(24);
    Check(offset >= 32 && size >= section, "Invalid glitter chunk");
    bytes = offset + size;
    body = {r.At(offset, section)};
    nested = {r.At(offset + section, size - section)};
  }

  // 仅遍历当前层，保证同类型子块的顺序与库内序号一致。
  template <class F>
  void Each(std::string_view type, F f) const {
    Reader rest = nested;
    while (!rest.data.empty()) {
      Chunk c(rest);
      if (c.tag == type)
        f(c);
      rest.data = rest.data.subspan(c.bytes);
    }
  }
};

// 标识符按小端顺序存放两个 32 位字，低位在前。
uint64_t Id(Reader r, size_t p) {
  return r.U(p) | (uint64_t(r.U(p + 4)) << 32);
}

// 对象 UID 按原字节计算 FNV-1a，再把高半字异或到低半字供 EFCT 挂点查表。
uint64_t NameId(std::string_view s) {
  uint64_t h = 14695981039346656037ull;
  for (unsigned char c : s)
    h = (h ^ c) * 1099511628211ull;
  return h ^ (h >> 32);
}

Vec ReadVector(Reader r, size_t p) {
  return {r.Real(p), r.Real(p + 4), r.Real(p + 8)};
}

Vec Product(Vec a, Vec b) {
  return {a.x * b.x, a.y * b.y, a.z * b.z};
}

// 局部欧拉角以弧度表示，对列向量依次施加 X、Y、Z 旋转。
Mat Rotation(Vec r) {
  return Mul(RotZ(r.z), Mul(RotY(r.y), RotX(r.x)));
}

FxColor Color(Word rgba) {
  return {float(rgba & 255) / 255, float((rgba >> 8) & 255) / 255,
          float((rgba >> 16) & 255) / 255, float(rgba >> 24) / 255};
}

// DVEF 的 DVRS 表将独立资源包中 TXPC 的序号映射到 PTCL 使用的 64 位纹理标识。
// 底图和遮罩共用映射，内存预算按解码后的 RGBA 字节数扣减。
Images DecodeTextures(const Chunk& dve, const Chunk& drs,
                      const std::string& bank, size_t& budget) {
  Reader names{}, txp{};
  dve.Each("DVRS", [&](auto& c) { names = c.body; });
  drs.Each("TXPC", [&](auto& c) { txp = c.body; });
  auto n = names.U(0);
  Check(n <= 4096 && txp.U(0) == 0x03505854 && txp.U(4) == n,
        "Bad glitter texture table");
  Images images;
  for (Word i = 0; i < n; ++i) {
    uint64_t key = Id(names, 8 + i * 8);
    size_t p = txp.U(12 + i * 4);
    Check(txp.U(p) == 0x04505854 && txp.U(p + 4) > 0, "Bad glitter texture");
    p += txp.U(p + 12);
    Check(txp.U(p) == 0x02505854, "Bad glitter mip");
    auto w = txp.U(p + 4), h = txp.U(p + 8), format = txp.U(p + 12);
    auto payload = txp.At(p + 24, txp.U(p + 20));
    Check(w && h && w <= 4096 && h <= 4096 && w * h * 4 <= budget,
          "Glitter texture budget");
    object::Builder decoder;
    decoder.Image(i, w, h, format, payload);
    Check(!decoder.scene.images.empty(), "Unsupported glitter texture");
    auto image =
        std::make_shared<SceneImage>(std::move(decoder.scene.images[0]));
    image->name = bank + "/" + std::to_string(i);
    budget -= image->rgba.size();
    images.emplace(key, std::move(image));
  }
  return images;
}

// 按效果、发射器、出生批次和粒子序号派生随机状态，跳转时无需推进全局随机序列。
struct Random {
  Word state;

  float Next() {
    Word x = (state += 0x9e3779b9);
    x = (x ^ (x >> 16)) * 0x7feb352d;
    x = (x ^ (x >> 15)) * 0x846ca68b;
    return float((x ^ (x >> 16)) >> 8) * (1.f / 16777216);
  }

  float SignedUnit() { return Next() * 2 - 1; }

  Vec Jitter(Vec s) {
    return {SignedUnit() * s.x, SignedUnit() * s.y, SignedUnit() * s.z};
  }
};

enum Channel {
  kTx = 0,
  kTy,
  kTz,
  kRx,
  kRy,
  kRz,
  kSx,
  kSy,
  kSz,
  kSize,
  kRed,
  kGreen,
  kBlue,
  kAlpha,
  kIntensity,
  kMaskRed,
  kMaskGreen,
  kMaskBlue,
  kMaskAlpha,
  kMaskIntensity,
  kInterval,
  kCount,
  kScrollU,
  kScrollV
};

// 4189DA 每颗粒子只把共享起点向前移动一格。各粒子随后按需读取
// 连续槽，故相邻两颗共用大部分样本。未找到本地原表时仍按相同规则
// 访问确定性槽位。起点记录在出生批次中，重绘不会改变它。
struct SpawnRandom {
  Word cursor;
  const glitter::ParticleRandomTable* table;
  static constexpr Word kMask = glitter::ParticleRandomTable::kSlots - 1;

  float Next() {
    const Word index = cursor++ & kMask;
    if (table)
      return table->fractions[index];
    Random slot{index};
    return slot.Next();
  }

  float SignedUnit() { return Next() * 2.f - 1.f; }

  Vec Jitter(Vec spread) {
    return {spread.x * SignedUnit(), spread.y * SignedUnit(),
            spread.z * SignedUnit()};
  }

  // 曲线种子与图集编号使用整数表，不能把浮点取样乘以区间长度替代。
  int Index(int count) {
    if (table)
      return int(table->integers[cursor++ & kMask] % Word(count));
    return int(Next() * count);
  }
};

// 41FB30 只在出生成功时递增 birth。41FB10 返回另一个游标 sample，
// 其值还受曲线、碰撞和图集换格影响。两者皆在下次访问时回绕。
struct RandomState {
  Word birth = 0;
  Word sample = 0;
};

// 本次曲线组入口的只读快照。延迟取样或重复绘制不改变播放状态。
struct CurveSlots {
  const glitter::ParticleRandomTable* table = nullptr;
  Word first = 0;
};

struct PoseSlots {
  CurveSlots effect;
  CurveSlots emitter;
  Word emitter_seed = 0;
};

struct Key {
  uint16_t frame{}, kind{};
  float value{}, range{}, in{}, out{};
};

struct Curve {
  std::vector<Key> keys;
  Word channel{}, flags{};
  float start{}, end{}, range{};
  bool repeat{};

  // CURV 给出时间段与通道。KEYS 每项按类型和标志决定是否带入出切线和随机范围。
  explicit Curve(const Chunk& c) {
    auto r = c.body;
    channel = r.U(0);
    repeat = r.U(4) != 0;
    flags = r.U(8);
    range = r.Real(12);
    Word n = r.U(16) & 0xffff;
    start = float(r.U(16) >> 16);
    end = float(r.U(20) & 0xffff);
    Check(c.version == 1 && channel <= kScrollV && n > 0,
          "Invalid glitter curve");
    c.Each("KEYS", [&](const Chunk& block) {
      Check(
          block.version == 2 && keys.empty() && n <= block.body.data.size() / 8,
          "Invalid glitter keys");
      Reader k = block.body;
      size_t p = 0;
      keys.reserve(n);
      for (Word i = 0; i < n; ++i) {
        Key item;
        Word code = k.U(p);
        p += 4;
        item.frame = uint16_t(code >> 16);
        item.kind = uint16_t(code);
        Check(item.kind <= 2 && (!i || item.frame >= keys.back().frame),
              "Invalid glitter key frame");
        if (item.kind == 2) {
          item.in = k.Real(p);
          item.out = k.Real(p + 4);
          p += 8;
        }
        if (flags & 2) {
          item.range = k.Real(p);
          p += 4;
        }
        item.value = k.Real(p);
        p += 4;
        keys.push_back(item);
      }
    });
    Check(keys.size() == n, "Missing glitter key list");
  }

  // t 为局部帧数。同一次采样的两端键共享随机偏移，再按左键类型选择保持、线性或 Hermite。
  // 切线单位是每帧变化量，插值时乘两键间隔 d。
  float At(float t, Word seed, CurveSlots slots = {}) const {
    if (repeat && (t >= end || t < start) && end > start) {
      const float duration = end - start;
      t -= std::floor((t - start) / duration) * duration;
    }
    Random r{seed + channel * 0xa24baed5u};
    // 412511 保存共享游标。0x08 使随机量改读保存值的下一槽，
    // 与曲线内部为键和范围取了几次随机数无关。
    SpawnRandom sample{seed, slots.table};
    float sign = 1;
    if (slots.table) {
      if ((flags & 16) && sample.Index(65535) > 32767)
        sign = -1;
      if (flags & 8)
        sample.cursor = slots.first + 1;
    }
    auto draw = [&] {
      if (slots.table)
        return (flags & 4) ? sample.SignedUnit() : sample.Next();
      return (flags & 4) ? r.SignedUnit() : r.Next();
    };
    const float jitter = draw();
    auto value = [&](const Key& k) {
      float v = k.value;
      if (flags & 2)
        v += jitter * k.range * ((flags & 32) ? v : 1.f);
      if (flags & 1)
        v += ((slots.table && (flags & 2)) ? draw() : jitter) * range *
             ((flags & 32) ? v : 1.f);
      return sign * v;
    };
    // 4125CF 的密集烘焙曲线以区间起点为零，按下标直接查表。
    // 同一帧内保持，不用稀疏键的插值模式。
    if ((flags & 64) && end > start) {
      const float index = std::clamp(t - start, 0.f, float(keys.size() - 1));
      return value(t >= end ? keys.back() : keys[std::size_t(index)]);
    }
    if (t <= keys.front().frame)
      return value(keys.front());
    if (t >= keys.back().frame)
      return value(keys.back());
    auto next = std::upper_bound(
        keys.begin(), keys.end(), t,
        [](float frame, const Key& k) { return frame < k.frame; });
    const Key& a = next[-1];
    const Key& b = *next;
    float va = value(a);
    if (a.kind == 0)
      return va;
    float vb = value(b), d = b.frame - a.frame, f = (t - a.frame) / d;
    if (a.kind != 2)
      return std::lerp(va, vb, f);
    float g = 1 - f;
    return va * (1 + 2 * f) * g * g + vb * (1 + 2 * g) * f * f +
           d * (a.out * g - b.in * f) * f * g;
  }
};

struct Animated {
  std::vector<Curve> curves;
  Vec offset{}, angle{}, stretch{1, 1, 1};
  float size = 1;
  FxColor tint{1, 1, 1, 1};

  // 效果、发射器与粒子共用 ANIM 通道布局，保留曲线覆盖顺序。
  void Read(const Chunk& c, Particles::Stats& stats) {
    c.Each("ANIM", [&](const Chunk& anim) {
      anim.Each("CURV", [&](const Chunk& curve) {
        curves.emplace_back(curve);
        ++stats.curves;
      });
    });
  }

  struct Values {
    Vec offset, angle, stretch;
    float size;
    FxColor tint;
    float intensity = 1, mask_alpha = 1, u = 0, v = 0;

    // 局部缩放先乘整体尺寸，再旋转和平移到父空间。
    Mat Matrix() const {
      return Mul(Translate(offset),
                 Mul(Rotation(angle), Scale(stretch * size)));
    }
  };

  // 在相应层的局部帧覆盖默认参数。发射间隔与数量通道单独由 Cue::Schedule 处理。
  Values At(float frame, Word seed, Word effect_frame = 0,
            CurveSlots slots = {}) const {
    Values v{offset, angle, stretch, size, tint};
    for (auto& c : curves) {
      const Word frame_seed = (c.flags & 8) ? effect_frame * 0x9e3779b9u : 0;
      const Word local = slots.table ? seed++ : seed + frame_seed;
      float x = c.At(frame, local, slots);
      ++slots.first;
      switch (c.channel) {
        case kTx:
          v.offset.x = x;
          break;
        case kTy:
          v.offset.y = x;
          break;
        case kTz:
          v.offset.z = x;
          break;
        case kRx:
          v.angle.x = x;
          break;
        case kRy:
          v.angle.y = x;
          break;
        case kRz:
          v.angle.z = x;
          break;
        case kSx:
          v.stretch.x = x;
          break;
        case kSy:
          v.stretch.y = x;
          break;
        case kSz:
          v.stretch.z = x;
          break;
        case kSize:
          v.size = x;
          break;
        case kRed:
        case kGreen:
        case kBlue:
        case kAlpha:
          v.tint[c.channel - kRed] = x;
          break;
        case kIntensity:
          v.intensity = x;
          break;
        case kMaskAlpha:
          v.mask_alpha = x;
          break;
        case kScrollU:
          v.u = x;
          break;
        case kScrollV:
          v.v = x;
          break;
      }
    }
    return v;
  }
};

struct Particle : Animated {
  int life{}, kind{}, orientation{}, pivot{}, flags{}, blend{}, combine{},
      history{}, capacity{};
  int cols{}, rows{}, mode{}, cell{}, step{}, first{}, last{};
  Vec initial_angle{}, initial_size{}, angle_range{}, spin{}, spin_range{},
      scale_range{}, direction{}, direction_range{}, gravity{}, accel{},
      accel_range{};
  float z_offset{}, speed{}, speed_range{}, drag{}, drag_range{}, bounce{},
      bounce_range{}, floor{}, scroll_u{}, scroll_v{}, scroll_scale{},
      emission{};
  std::shared_ptr<const SceneImage> image, mask;

  // 按 PTCL v3 读取粒子模板。图集格号和步长共享一个 32 位字，遮罩按标志追加。
  Particle(const Chunk& c, const Images& images, Particles::Stats& stats) {
    Reader p = c.body;
    life = int(p.U(0));
    kind = int(p.U(4));
    orientation = int(p.U(8));
    Check(
        c.version == 3 && life > 0 && life <= 100000 && kind >= 0 && kind <= 2,
        "Invalid glitter particle");
    // 出生角与尺寸是模板初值，后续动画分别叠加角度、乘以缩放。
    initial_angle = ReadVector(p, 12);
    angle_range = ReadVector(p, 24);
    spin = ReadVector(p, 36);
    spin_range = ReadVector(p, 48);
    initial_size = ReadVector(p, 60);
    scale_range = ReadVector(p, 72);
    z_offset = p.Real(84);
    pivot = int(p.U(88));
    flags = int(p.U(92));
    speed = p.Real(96);
    speed_range = p.Real(100);
    drag = p.Real(104);
    drag_range = p.Real(108);
    direction = ReadVector(p, 112);
    direction_range = ReadVector(p, 124);
    gravity = ReadVector(p, 136);
    accel = ReadVector(p, 148);
    accel_range = ReadVector(p, 160);
    bounce = p.Real(172);
    bounce_range = p.Real(176);
    floor = p.Real(180);
    scroll_u = p.Real(184);
    scroll_v = p.Real(188);
    scroll_scale = p.Real(192);
    capacity = int(p.U(200));
    emission = p.Real(208);
    // 轨迹粒子在纹理字段前多一项历史长度，单位为帧。
    if (kind == 2)
      history = std::clamp(int(p.U(212) & 65535), 1, 1024);
    size_t t = kind == 2 ? 216 : 212;
    auto texture = [&](uint64_t key) -> std::shared_ptr<const SceneImage> {
      auto it = images.find(key);
      if (it != images.end())
        return it->second;
      if (key && key != NameId(""))
        ++stats.missing_textures;
      return {};
    };
    image = texture(Id(p, t));
    tint = Color(p.U(t + 8));
    blend = int(p.U(t + 12));
    cols = int(p.U(t + 20));
    rows = int(p.U(t + 24));
    Check(cols >= 1 && cols <= 256 && rows >= 1 && rows <= 256,
          "Invalid glitter atlas");
    mode = int(p.U(t + 28));
    cell = int16_t(p.U(t + 32));
    step = int16_t(p.U(t + 32) >> 16);
    first = std::clamp(int(p.U(t + 36)), 0, cols * rows - 1);
    last = std::clamp(int(p.U(t + 40)), first, cols * rows - 1);
    if (flags & 256) {
      mask = texture(Id(p, t + 48));
      int op = int(p.U(t + 56));
      combine = op == 2 ? 1 : op == 3 ? 2 : op == 4 ? 3 : 0;
    }
    Read(c, stats);
    ++stats.particles;
  }

  // 在闭区间 [first,last] 内选择图集格。正负双取模支持倒放跨越首格。
  int SpriteIndex(float t, Word seed) const {
    int count = last - first + 1;
    if (count <= 1)
      return first;
    int tick = step > 0 ? int(t / step) : 0;
    Random random{seed};
    int start = int(random.Next() * count);
    int index = std::max(0, cell) - first;
    switch (mode) {
      case 1:
        index = start;
        break;
      case 2:
        random.state += Word(tick);
        index = int(random.Next() * count);
        break;
      case 3:
        index += tick;
        break;
      case 4:
        index -= tick;
        break;
      case 5:
        index = start + tick;
        break;
      case 6:
        index = start - tick;
        break;
    }
    return first + (index % count + count) % count;
  }
};

// 只为实际采样到的批次分配轨迹。挂点隐藏或中途关闭特效后再次显示，
// 缺少的呈现间隔由本场次的 steps 原样重放，不补整数步。
struct Spawn {
  std::size_t tick = 0;
  Word cursor = 0;
  int count = 0;
  std::vector<glitter::Motion> motion;
  std::vector<Word> curve_slots{};
  std::vector<int> atlas{};
};

struct Emitter : Animated {
  int start{}, life{}, flags{}, shape{}, shape_flags{};
  float interval{}, count{}, arc_end{};
  Vec spin{}, spin_range{}, volume{};
  std::vector<Particle> particles;

  // EMIT v2 中不同形状共用 volume 三个分量，圆柱和球体各有附加标志。
  Emitter(const Chunk& c, const Images& images, Particles::Stats& stats) {
    Reader p = c.body;
    start = int(p.U(0));
    life = std::max(1, int(p.U(4)));
    flags = int(p.U(16));
    shape = p.U(20) & 0xffff;
    Check(c.version == 2 && start >= 0 && start <= 100000 && life <= 100000 &&
              shape <= 2,
          "Invalid glitter emitter");
    interval = p.Real(24);
    count = p.Real(28);
    offset = ReadVector(p, 36);
    angle = ReadVector(p, 48);
    stretch = ReadVector(p, 60);
    spin = ReadVector(p, 72);
    spin_range = ReadVector(p, 84);
    volume = ReadVector(p, 96);
    if (shape == 1) {
      arc_end = p.Real(108);
      shape_flags = int(p.U(112));
    } else if (shape == 2)
      shape_flags = int(p.U(108));
    Read(c, stats);
    c.Each("PTCL", [&](const Chunk& node) {
      particles.emplace_back(node, images, stats);
    });
    ++stats.emitters;
  }

  // 4184B0 按体积类型确定取样顺序。圆柱和球体内部使用均匀半径；
  // 朝外/朝内标志直接重设初始径向方向，再叠加 PTCL 的随机扰动。
  Vec LivePosition(SpawnRandom& r, Vec& direction, Vec scale) const {
    if (!shape)
      return r.Jitter(Product(volume, scale) * .5f);
    float radius = volume.x * scale.x;
    if (!(shape_flags & 1))
      radius *= r.Next();
    const float azimuth = shape == 1 ? std::lerp(volume.z, arc_end, r.Next())
                                     : r.SignedUnit() * .5f * volume.z;
    const float polar = shape == 1 ? 1.57079632679f : r.Next() * volume.y;
    Vec radial{std::sin(azimuth) * std::sin(polar), std::cos(polar),
               std::cos(azimuth) * std::sin(polar)};
    Vec offset = radial * radius;
    if (shape == 1)
      offset.y = r.SignedUnit() * .5f * volume.y * scale.y;
    if (shape_flags & 6) {
      float y = direction.y;
      direction = (shape_flags & 4) ? -radial : radial;
      if (shape == 1)
        direction.y = y;
    }
    return offset;
  }

  // 静态排程沿用原来的独立采样器。出生点与方向由同一粒子种子决定。
  // 体积发射按圆面积或球体积开方采半径，角度按文件区间线性采样。
  Vec Position(Random& r, Vec& dir) const {
    if (!shape)
      return r.Jitter(volume * .5f);
    Vec normal;
    if (shape == 1) {
      float angle = std::lerp(volume.z, arc_end, r.Next());
      normal = {std::sin(angle), 0, std::cos(angle)};
    } else {
      float azimuth = r.Next() * volume.y, polar = r.Next() * volume.z;
      normal = {std::sin(azimuth) * std::sin(polar), std::cos(polar),
                std::cos(azimuth) * std::sin(polar)};
    }
    if (shape_flags & 6)
      dir += (shape_flags & 4) ? -normal : normal;
    float radius = volume.x;
    if (!(shape_flags & 1))
      radius *= shape == 1 ? std::sqrt(r.Next()) : std::cbrt(r.Next());
    Vec v = normal * radius;
    if (shape == 1)
      v.y = r.SignedUnit() * .5f * volume.y;
    return v;
  }
};

struct Effect : Animated {
  int life{}, pre_roll{}, space{}, slot{}, bone{}, attach_flags{}, fog{};
  bool loop{};
  uint64_t object_id{};
  std::string node;
  Word seed{};
  float gain = 1;
  std::vector<Emitter> emitters;

  // EFCT v7 的空间类型决定后续字段。2 指向角色槽位与骨骼，3 指向道具 UID 与节点。
  Effect(const Chunk& c, const Images& images, float gain,
         Particles::Stats& stats)
      : gain(gain) {
    Reader p = c.body;
    seed = p.U(0);
    // 偏移 8 是编辑器时间标记。实际起点取场次的 play_eff_list，同一模板可以反复触发。
    life = int(p.U(12));
    pre_roll = int(p.U(16));
    loop = p.U(24) != 0;
    Check(c.version == 7 && life > 0 && life <= 100000 && pre_roll >= 0 &&
              pre_roll <= 100000,
          "Invalid glitter effect");
    tint = Color(p.U(20));
    offset = ReadVector(p, 28);
    angle = ReadVector(p, 40);
    Word flags = p.U(52);
    fog = (flags & 2) ? 2 : (flags & 1) ? 1 : 0;
    space = int(p.U(60));
    if (space == 2) {
      slot = int(p.U(64));
      attach_flags = int(p.U(68));
      bone = int(p.U(72));
    }
    if (space == 3) {
      object_id = Id(p, 64);
      attach_flags = int(p.U(72));
      node = p.Fixed(76, 128);
      for (char& ch : node)
        if (ch >= 'a' && ch <= 'z')
          ch -= 32;
    }
    Read(c, stats);
    c.Each("EMIT", [&](const Chunk& node) {
      emitters.emplace_back(node, images, stats);
    });
    ++stats.effects;
  }

  // 普通动画按效果寿命循环，随机序列按开演后的整帧前进。使用绝对效果帧可独立重建任意一次循环。
  Values Sample(float frame, CurveSlots slots = {}) const {
    const float phase =
        loop ? std::fmod(frame, float(life)) : std::min(frame, float(life));
    return At(phase, seed, Word(std::clamp(frame, 0.f, 200000.f)), slots);
  }
};

// 出生帧和发射器局部帧允许非整数。静态排程没有实际派发时刻，挂点按偏移求值。
struct Burst {
  float birth, local;
  int count;
  Word seed;
  double dispatched_s = -1.;
  PoseSlots slots{};
};

struct Run {
  const Emitter* emitter;
  std::vector<Burst> births;
  bool repeats = false;  // 实播循环时只回绕局部时钟，静态排程按轮重建。
};

// 每个未退出场次只保留仍有粒子存活的发射批次。静态排程继续用于定位与预取。
struct LiveEmitter {
  // 对应 4189B0 与 418590 的采样数。零振幅也会采样，满池不进入此函数。
  static Word LaunchSlots(const Particle& p, const Emitter& emitter) {
    const bool atlas = p.cols * p.rows > 2 && p.last > p.first &&
                       (p.mode == 1 || p.mode == 5 || p.mode == 6);
    const int shape = (emitter.shape && (emitter.shape_flags & 1)) ? 2 : 3;
    // 种子、角速度、尺寸、图集、体积、方向、速度、阻力、加速度和尾增量。
    return 1 + (p.orientation == 11 ? 6 : 2) + ((p.flags & 16) ? 1 : 2) +
           int(atlas) + shape + 3 + 1 + 1 + 3 + 1 + int(p.kind == 2);
  }

  Run run;
  std::vector<Spawn> spawns;

  struct Pool {
    std::size_t head = 0;
    int used = 0;
  };

  std::vector<Pool> pools;
  Word sequence;
  PoseSlots slots{};
  float remaining = 0.f;
  int retention = 0;
  bool stopped = false;

  explicit LiveEmitter(const Emitter& emitter, Word seed)
      : run{&emitter, {}, (emitter.flags & 1) != 0},
        pools(emitter.particles.size()),
        sequence(seed) {
    for (const auto& p : emitter.particles) {
      // 循环粒子只在发射器结束时回收，发射器自身回绕不代表结束。
      const int limit =
          run.repeats ? std::numeric_limits<int>::max() : emitter.life;
      retention = std::max(retention, (p.flags & 1) ? limit : p.life);
    }
  }

  // 411770 每次派发先扣除本次步长，最多发射一批，再判断发射器是否结束。
  // 负间隔在退出时发射，零间隔只在入场时发射。4120F0 每批分别截断粒子数。
  void Dispatch(float frame, float step, double seconds, std::size_t tick,
                RandomState& random, float expired_at) {
    const auto& emitter = *run.emitter;
    if (stopped || frame < emitter.start)
      return;
    float local = frame - emitter.start;
    if (run.repeats)
      local = std::fmod(local, float(emitter.life));
    const bool ending = local >= emitter.life;
    stopped = ending;
    float interval = emitter.interval;
    float count = emitter.count;
    auto sample = slots.emitter;
    Word seed = slots.emitter_seed;
    for (const auto& curve : emitter.curves) {
      if (curve.channel == kInterval)
        interval = curve.At(local, sample.table ? seed : sequence, sample);
      if (curve.channel == kCount)
        count = curve.At(local, sample.table ? seed : sequence, sample);
      ++seed;
      ++sample.first;
    }
    if (emitter.interval < -1.e-6f) {
      if (!ending)
        return;
    } else {
      remaining -= step;
      if (remaining > 0.f)
        return;
      remaining += interval;
      if (emitter.interval <= 1.e-6f || !std::isfinite(interval))
        stopped = true;
    }
    if (!std::isfinite(count) || count < 1.f)
      return;
    auto& births = run.births;
    // 按块回收，避免高频大批量发射时每帧搬移整个向量。
    // 419498 的寿命检查在分配之后。本拍才达到寿命的槽仍由旧粒子占用。
    if (!births.empty() && births.front().birth + retention <= expired_at) {
      auto end = std::upper_bound(
          births.begin(), births.end(), expired_at - retention,
          [](float age, const Burst& b) { return age < b.birth; });
      if (end - births.begin() >= 64 || end == births.end()) {
        const std::size_t removed = end - births.begin();
        for (auto& pool : pools) {
          if (pool.head < removed) {
            for (; pool.head < removed; ++pool.head)
              pool.used -=
                  spawns[pool.head * pools.size() + (&pool - pools.data())]
                      .count;
          }
          pool.head -= removed;
        }
        spawns.erase(spawns.begin(), spawns.begin() + removed * pools.size());
        births.erase(births.begin(), end);
      }
    }
    if (births.size() < kMaxParticles) {
      const int total = int(std::min(count, 4096.f));
      births.push_back(
          {frame, local, total, sequence += 0x9e3779b9, seconds, slots});
      // 419826 先从模板自己的池取空槽。只有实际分配的粒子进入
      // 4189B0，满池请求不消耗后面模板的随机游标。
      for (std::size_t j = 0; j < pools.size(); ++j) {
        auto& pool = pools[j];
        const auto& p = emitter.particles[j];
        const int limit = p.capacity > 0 ? p.capacity : kMaxParticles;
        while (pool.head + 1 < births.size() && !(p.flags & 1) &&
               births[pool.head].birth + p.life <= expired_at) {
          pool.used -= spawns[pool.head * pools.size() + j].count;
          ++pool.head;
        }
        const int actual = std::min(total, limit - pool.used);
        spawns.push_back({tick, random.birth + 1, actual, {}});
        pool.used += actual;
        if (actual) {
          random.birth += Word(actual);
          // 4189DA 每次出生用新 birth 重置 sample，因此只有该模板最后
          // 一颗的尾游标可能传给 41ED50。418CCC 在属性之后再前进一槽。
          random.sample = random.birth + LaunchSlots(p, emitter);
        }
      }
    }
  }
};

// 原版 417610 先更新效果和发射器，再求粒子。新生粒子的第一次曲线
// 采样用年龄零，41970F 在求值末尾才加步长。相同显示帧的重复取景只读。
struct LiveEffect {
  std::vector<LiveEmitter> emitters;
  std::vector<float> steps;
  double elapsed = 0;
  float frame = 0;
  CurveSlots slots{};

  explicit LiveEffect(const Effect& effect) {
    Word seed = effect.seed;
    emitters.reserve(effect.emitters.size());
    for (const auto& m : effect.emitters)
      emitters.emplace_back(m, seed += 0x9e3779b9);
  }

  // 41ECA0 在任何新生粒子重设 sample 前先确定全部 EFCT、EMIT 曲线起点。
  void ReserveCurves(const Effect& effect, RandomState& random,
                     const glitter::ParticleRandomTable* table) {
    slots = {table, random.sample};
    random.sample += Word(effect.curves.size());
    Word seed = effect.seed;
    for (auto& emitter : emitters) {
      emitter.slots = {slots, {table, random.sample}, seed++};
      const auto& m = *emitter.run.emitter;
      if (float(elapsed) >= m.start)
        random.sample += Word(m.curves.size());
    }
  }

  void Advance(const Effect& effect, float step, double seconds,
               RandomState& random) {
    const float expired_at = frame;
    frame = float(elapsed);
    if (effect.loop || frame < effect.life)
      for (auto& emitter : emitters)
        emitter.Dispatch(frame, step, seconds, steps.size(), random,
                         expired_at);
    steps.push_back(step);
    elapsed += step;
  }
};

// 静态定位仍按整帧历史求值。实播轨迹在当前批次内缓存，避免每次绘制
// 重新从出生迭代。重复采样的 consumed 与终点相同，不再推进。
struct LiveSample {
  LiveEffect* effect{};
  LiveEmitter* emitter{};
  const glitter::ParticleRandomTable* random_table{};

  Spawn* Current(const Burst& birth, const Particle& particle) const {
    if (!emitter)
      return nullptr;
    const std::size_t group = &birth - emitter->run.births.data();
    const auto& templates = emitter->run.emitter->particles;
    return &emitter->spawns[group * templates.size() +
                            (&particle - templates.data())];
  }
};

struct Cue {
  std::string name;
  double begin{}, end{};
  const Effect* effect{};
  std::vector<Run> runs;

  // 按 60 Hz 依次展开效果循环和发射器循环。发射间隔和数量保留小数余量，避免逐次取整漂移。
  // 非正间隔表示本轮只发射一次。budget 限制全曲的发射批次数，不限制单批粒子数。
  void Schedule(int& budget) {
    auto& e = *effect;
    int duration =
        int(std::ceil(std::clamp((end - begin) * kFps, 0., 100000.))) +
        e.pre_roll;
    Word sequence = e.seed;
    for (auto& m : e.emitters) {
      auto& run = runs.emplace_back();
      run.emitter = &m;
      sequence += 0x9e3779b9;
      int active = std::min(duration, e.loop ? duration : e.life);
      for (int cycle = 0; cycle < active; cycle += e.life) {
        int stop = std::min(cycle + e.life, active);
        for (int initial = cycle + m.start; initial < stop; initial += m.life) {
          int frames = std::min(m.life, stop - initial);
          float until = 0, particles = 0;
          for (int local = 0; local < frames; ++local) {
            if (until > 0) {
              until -= 1;
              continue;
            }
            float interval = m.interval, count = m.count;
            for (auto& curve : m.curves) {
              if (curve.channel == kInterval)
                interval = curve.At(float(local), sequence);
              if (curve.channel == kCount)
                count = curve.At(float(local), sequence);
            }
            if (std::isfinite(count))
              particles += std::clamp(count, 0.f, 4096.f);
            int n = int(particles);
            particles -= n;
            if (n) {
              Check(--budget >= 0, "Too many glitter emissions");
              run.births.push_back({float(initial + local), float(local), n,
                                    sequence += 0x9e3779b9});
            }
            if (!(interval > 0))
              break;
            until += std::max(1.f, interval) - 1;
          }
          if (!(m.flags & 1))
            break;
        }
        if (!e.loop)
          break;
      }
    }
  }
};

// EFCT 使用独立的短骨骼表。按头、嘴、腹、胸、左右臂和左右腿映射至 MOT 的 201 节点。
constexpr std::array<int, 18> kJoints{13,  36,  4,   9,   107, 108,
                                      110, 124, 143, 144, 146, 160,
                                      179, 180, 182, 186, 187, 189};

struct AttachmentState {
  std::unique_ptr<MotionPlayer> player;

  struct Pose {
    std::array<Mat, kJoints.size()> matrices;
    bool visible;
  };

  // 以绝对歌曲帧为键缓存挂点，前跳与倒退使用同一套 60 Hz 时间坐标。
  std::map<int, Pose> frames;

  // 将角色模型矩阵乘骨骼世界矩阵。角色不可见时返回空值，避免在原点生成效果。
  std::optional<Mat> Sample(int frame, int bone) {
    if (!player || bone >= int(kJoints.size()))
      return {};
    if (frames.size() > 2048)
      frames.clear();
    auto [it, inserted] = frames.try_emplace(frame);
    auto& pose = it->second;
    if (inserted) {
      pose.visible = player->Sample(frame / double(kFps));
      if (pose.visible)
        for (size_t i = 0; i < kJoints.size(); ++i)
          pose.matrices[i] = Mul(player->model, player->world[kJoints[i]]);
    }
    if (!pose.visible)
      return {};
    return pose.matrices[std::max(bone, 0)];
  }
};

struct Basis {
  Mat matrix;
  Vec scale;
  Mat rotation;
};

// 按挂点、效果、发射器次序合成。frame 是效果帧，local 是发射器帧，另存缩放以计算精灵尺寸。
Basis BuildBasis(const Effect& effect, const Emitter& emitter, const Mat& root,
                 float frame, float local, Word seed, PoseSlots slots = {}) {
  auto parent = effect.Sample(frame, slots.effect);
  auto emitter_pose = emitter.At(
      local, slots.emitter.table ? slots.emitter_seed : seed, 0, slots.emitter);
  Random random{seed};
  emitter_pose.angle +=
      (emitter.spin + random.Jitter(emitter.spin_range)) * local;
  return {Mul(root, Mul(parent.Matrix(), emitter_pose.Matrix())),
          Product(parent.stretch, emitter_pose.stretch) *
              (parent.size * emitter_pose.size),
          Mul(root, Mul(Rotation(parent.angle), Rotation(emitter_pose.angle)))};
}

struct Flight {
  Vec origin{}, velocity{}, acceleration{}, rotation{}, spin{}, size{};
  float speed{}, drag{};
  Word contact_seed{}, curve_seed{};
  const glitter::ParticleRandomTable* random_table{};
  int atlas = -1;

  // 给定出生种子一次确定运动和外观。重力为世界向量，额外加速度从发射器空间变换。
  Flight(const Particle& p, const Emitter& e, const Basis& basis, Word seed,
         const Word* cursor = nullptr,
         const glitter::ParticleRandomTable* table = nullptr)
      : random_table(table) {
    if (cursor) {
      Launch(p, e, basis, *cursor);
      return;
    }
    Random r{seed};
    Vec direction = p.direction + r.Jitter(p.direction_range);
    origin = TransformPoint(basis.matrix, e.Position(r, direction));
    velocity = Unit(TransformVector(basis.matrix, direction));
    speed = p.speed + r.SignedUnit() * p.speed_range;
    drag = p.drag + r.SignedUnit() * p.drag_range;
    acceleration =
        p.gravity +
        TransformVector(basis.matrix, p.accel + r.Jitter(p.accel_range));
    rotation = p.initial_angle + r.Jitter(p.angle_range);
    spin = p.spin + r.Jitter(p.spin_range);
    size = p.initial_size + r.Jitter(p.scale_range);
    if (p.flags & 16)
      size.y = size.x;
    // 418B12 先独立确定粒子尺寸。41AC8D/41AD28 仅在局部附着且显式
    // 继承尺度时乘发射器缩放。扁平发射体积不应令世界粒子退化成直线。
    if ((p.flags & 0x84) == 0x84)
      size = Product(size, basis.scale);
    contact_seed = r.state;
  }

  // 4189B0 先确定外观与图集，再由 418590 采样出生体积和方向。
  // 只将方向绕发射器旋转；零厚度发射面不能抹去法向速度。
  void Launch(const Particle& p, const Emitter& e, const Basis& basis,
              Word cursor) {
    SpawnRandom r{cursor, random_table};
    curve_seed = Word(r.Index(4096));
    rotation = p.initial_angle;
    spin = p.spin;
    if (p.orientation == 11) {
      rotation.x += r.SignedUnit() * p.angle_range.x;
      spin.x += r.SignedUnit() * p.spin_range.x;
      rotation.y += r.SignedUnit() * p.angle_range.y;
      spin.y += r.SignedUnit() * p.spin_range.y;
    }
    rotation.z += r.SignedUnit() * p.angle_range.z;
    spin.z += r.SignedUnit() * p.spin_range.z;
    size = p.initial_size;
    size.x += r.SignedUnit() * p.scale_range.x;
    size.y = p.flags & 16 ? size.x : size.y + r.SignedUnit() * p.scale_range.y;
    if ((p.flags & 0x84) == 0x84)
      size = Product(size, basis.scale);
    if (p.cols * p.rows > 2 && p.last > p.first &&
        (p.mode == 1 || p.mode == 5 || p.mode == 6))
      atlas = p.first + r.Index(p.last - p.first + 1);

    Vec direction = p.direction;
    const bool local = p.flags & 4;
    Vec point =
        e.LivePosition(r, direction, local ? Vec{1, 1, 1} : basis.scale);
    origin = local ? point
                   : Pos(basis.matrix) + TransformVector(basis.rotation, point);
    direction = Unit(direction + r.Jitter(p.direction_range));
    velocity = local ? direction : TransformVector(basis.rotation, direction);
    speed = p.speed + r.SignedUnit() * p.speed_range;
    drag = std::max(0.f, p.drag + r.SignedUnit() * p.drag_range);
    acceleration = p.gravity + p.accel + r.Jitter(p.accel_range);
    contact_seed = r.cursor;
  }

  // 曲线年龄不含本拍。坐标和转角在 419360、4193AC 已包含本拍，
  // 即使本次派发刚出生也要推进。轨迹只缓存于该实际派发的批次。
  const glitter::Motion& Integrate(const Particle& p, const LiveEffect& live,
                                   Spawn& spawn, std::size_t slot,
                                   Word* sample = nullptr) const {
    if (spawn.motion.size() <= slot)
      spawn.motion.resize(slot + 1);
    auto& motion = spawn.motion[slot];
    if (!motion.consumed) {
      motion.position = origin;
      motion.direction = velocity;
    }
    const glitter::MotionForces forces{acceleration, speed * kFps, drag * kFps,
                                       p.floor, bool(p.flags & 32)};
    while (spawn.tick + motion.consumed < live.steps.size()) {
      motion.Advance(forces, live.steps[spawn.tick + motion.consumed],
                     [&](unsigned hit) {
                       SpawnRandom r{sample ? (*sample)++ : contact_seed + hit,
                                     random_table};
                       return p.bounce + r.SignedUnit() * p.bounce_range;
                     });
    }
    return motion;
  }

  // 年龄按帧、初速按单位每帧记录，加速度和阻力按单位每秒平方记录。阻力只作用到前进速度为零。
  Vec Position(float age) const {
    float v = speed * kFps, t = age / kFps;
    float travel = drag > 0 && v > 0 ? std::min(t, v / drag) : t;
    return origin + velocity * ((v - .5f * drag * travel) * travel) +
           acceleration * (.5f * t * t);
  }

  // 找到首次从平面上方降到平面或其下的整帧。出生点可能在地面以下（PV266），
  // 因此只有曾在平面上方出现过的粒子才能反弹。
  int FirstContact(float floor, int end) const {
    if (end < 1)
      return 0;
    int lo = 0, hi = end;
    auto above = [&](int frame) { return Position(float(frame)).y > floor; };
    bool start_above = origin.y > floor, end_above = above(end);
    if (!start_above && end_above)
      return 0;
    if (start_above == end_above) {
      // 阻力耗尽前是抛物线，其后只剩加速度项。两端同侧时检查极值相邻的整帧。
      float vertical = velocity.y * speed * kFps;
      float rate = acceleration.y - velocity.y * drag;
      if (rate == 0 || (start_above ? rate < 0 : rate > 0))
        return 0;
      float extremum = -vertical / rate;  // 秒
      if (!(extremum > 0 && extremum * kFps < end))
        return 0;
      if (speed > 0 && drag > 0 && extremum > speed * kFps / drag)
        return 0;
      int frame = int(extremum * kFps);
      if (above(frame) == start_above)
        ++frame;
      if (above(frame) == start_above)
        return 0;
      if (start_above)
        hi = frame;
      else
        lo = frame;
    }
    // 此区间一定从上方开始且只下穿一次，按整帧二分，避免长寿粒子逐帧重算。
    while (hi - lo > 1) {
      int mid = lo + (hi - lo) / 2;
      if (above(mid))
        lo = mid;
      else
        hi = mid;
    }
    return hi;
  }

  // 原版 0x417E72–0x417EF4 在每次下穿时保留上一帧高度，翻转本帧位移的 Y 并重启重力。
  // 本实现用世界单位/帧近似反射速度，反弹后只积分加速度，未复现原版方向缩放和阻力。
  Vec Rebound(const Particle& p, Vec before, Vec hit, float left) const {
    Random random{
        contact_seed};  // 按本粒子接触次数取样，与跳转和其他粒子的采样顺序无关。
    const Vec half_accel = acceleration * (.5f / (kFps * kFps));
    // 长寿异常模板可能连续微跳。限制单粒子重算次数，超过上限后按落定处理。
    constexpr int max_contacts = 256;
    for (int i = 0; i < max_contacts; ++i) {
      Vec step = hit - before;
      hit.y = before.y;
      if (left <= 0)
        return hit;
      float factor =
          std::clamp(p.bounce + random.SignedUnit() * p.bounce_range, 0.f, 1.f);
      step.y = -step.y;
      step *= factor;
      // 连一帧都升不起来时停止水平滑动，仅保留离地余量的自由落体。
      if (!(factor > 0) || step.y + half_accel.y <= 0) {
        hit.y = half_accel.y < 0
                    ? std::max(p.floor, hit.y + half_accel.y * left * left)
                    : p.floor;
        return hit;
      }
      auto arc = [&](float frames) {
        return hit + step * frames + half_accel * (frames * frames);
      };
      Vec pos = arc(left);
      if (pos.y > p.floor || !(half_accel.y < 0))
        return pos;

      // 正根给出下一次下穿时刻。用实际单精度轨迹检查相邻帧，消除恰好落在整帧的舍入误差。
      double v = step.y, g = -half_accel.y, h = double(hit.y) - p.floor;
      float frame =
          float(std::ceil((v + std::sqrt(v * v + 4 * g * h)) / (2 * g)));
      if (frame >= 1 && frame <= left + 1) {
        if (frame > 1 && arc(frame - 1).y <= p.floor)
          --frame;
        if (arc(frame).y > p.floor)
          ++frame;
      }
      if (!(frame >= 1 && frame <= left)) {
        pos.y = p.floor;
        return pos;
      }
      before = arc(frame - 1);
      hit = arc(frame);
      left -= frame;
    }
    hit.y = p.floor;
    return hit;
  }

  // 首次整帧触地前沿用原飞行公式。分数帧提前碰到平面时只截高度，整帧才反射。
  Vec At(const Particle& p, float age) const {
    if (!std::isfinite(age))
      return origin;
    Vec pos = Position(age);
    if (!(p.flags & 0x20) || age <= 0 || age > p.life)
      return pos;
    int frame = FirstContact(p.floor, int(age));
    if (!frame) {
      if (pos.y < p.floor && Position(std::floor(age)).y > p.floor)
        pos.y = p.floor;
      return pos;
    }
    return Rebound(p, Position(float(frame - 1)), Position(float(frame)),
                   age - frame);
  }
};

struct Sprite {
  const FxCamera& camera;
  const Effect& effect;
  const Particle& particle;
  FxColor tint;
  FxBatch batch;
  // 局部拖尾逐帧回查发射器，世界粒子仅使用出生时的变换。
  std::vector<Basis> history;

  // 按模板建立绘制批次，视空间效果关闭深度测试，裁剪型粒子仅在启用深度测试时写深度。
  Sprite(const FxCamera& camera, const Effect& e, const Particle& p,
         FxColor color)
      : camera(camera), effect(e), particle(p), tint(color) {
    batch.image = p.image;
    batch.second = p.mask;
    batch.combine = p.combine;
    batch.fog = e.fog;
    batch.depth_test = e.space != 1;
    batch.blend = p.blend == 2   ? FxBlend::kAdd
                  : p.blend == 3 ? FxBlend::kSubtract
                  : p.blend == 4 ? FxBlend::kMultiply
                                 : FxBlend::kAlpha;
    // GLITTER_ALPHA_TEST 通过阈值后写入不透明颜色。空间粒子还要写入场景深度。
    if (p.blend == 5) {
      batch.cutoff = .5f;
      batch.blend = FxBlend::kOpaque;
      batch.depth_write = batch.depth_test;
    }
  }

  // 自发光仅影响 RGB，遮罩曲线仅影响覆盖率，保留线性 HDR 亮度。
  FxColor Shade(const Animated::Values& values) const {
    const float emission =
        particle.emission > 0 ? particle.emission : effect.gain;
    // 原版两种 GLITTER PS 的 NPR 分支只缩放自发光与单位亮度的差值。
    const float gain = 1.f + (emission - 1.f) * camera.emission_scale;
    FxColor color = values.tint;
    for (int i = 0; i < 3; ++i)
      color[i] *= tint[i] * gain * values.intensity;
    color[3] = std::clamp(color[3] * tint[3] * values.mask_alpha, 0.f, 1.f);
    return color;
  }

  // 视空间以 −Z 为前方，沿相机正交基还原为世界位置。
  Vec World(Vec p) const {
    if (effect.space != 1)
      return p;
    return camera.eye + camera.right * p.x + camera.up * p.y -
           camera.forward * p.z;
  }

  // 从当前年龄向过去逐帧采样轨迹，宽度随缩放曲线变化，V 坐标覆盖整段可用历史。
  bool Trail(const Flight& f, const Emitter& emitter, const Basis& basis,
             float age, Word seed) {
    auto& p = particle;
    int steps = std::min(p.history, int(age));
    bool local = (p.flags & 4) != 0;
    if (local)
      steps = std::min(steps, int(history.size()));
    if (!steps)
      return false;

    // 静止的局部粒子也能随发射器移动。每个中心只在对应历史时刻求一次。
    struct Point {
      Vec pos;
      float width;
      FxColor color;
    };

    auto point_at = [&](int k) {
      float t = age - k;
      auto v = p.At(t, seed);
      auto& transform = local && k ? history[k - 1] : basis;
      auto sample = [&](const Flight& flight) {
        return Point{World(flight.At(p, t) +
                           TransformVector(transform.matrix, v.offset)),
                     flight.size.x * v.stretch.x * v.size * .5f, Shade(v)};
      };
      return local && k ? sample(Flight(p, emitter, transform, seed))
                        : sample(f);
    };
    auto next = point_at(0);
    Vec previous{}, old_side{};
    float old_width = 0;
    FxColor old_color{};
    auto base = batch.vertices.size();
    for (int k = 0; k <= steps; k++) {
      auto [current, width, color] = next;
      if (k < steps)
        next = point_at(k + 1);
      if (k) {
        // 相邻四边形共用接缝两端，转弯处由前后中心确定切向，避免拖尾开裂。
        Vec dir =
            Unit(Cross(previous - current, camera.eye - current), camera.right);
        if (k == 1)
          old_side = dir * old_width;
        if (k < steps)
          dir = Unit(Cross(previous - next.pos, camera.eye - current), dir);
        Vec a = old_side, b = dir * width;
        float t0 = float(k - 1) / steps, t1 = float(k) / steps;
        batch.vertices.insert(batch.vertices.end(),
                              {{previous - a, 0, t0, old_color, 0, t0},
                               {previous + a, 1, t0, old_color, 1, t0},
                               {current - b, 0, t1, color, 0, t1},
                               {current + b, 1, t1, color, 1, t1}});
        old_side = b;
      }
      previous = current;
      old_color = color;
      old_width = width;
    }
    return batch.vertices.size() != base;
  }

  // 朝向可沿速度、径向、地面或发射器局部轴，未知类型近似为朝向相机。pivot 为九宫格锚点。
  bool Draw(const Emitter& emitter, const Basis& basis, float age, Word seed,
            LiveSample live, const Burst& birth, int n) {
    auto& p = particle;
    // 轨迹、循环及独立模型空间粒子仍由历史轨迹采样器求值。
    Spawn* spawn =
        p.kind == 2 || (p.flags & 0x41) ? nullptr : live.Current(birth, p);
    const std::size_t slot = n;
    Word cursor = spawn ? spawn->cursor + Word(slot) : 0;
    Flight f(p, emitter, basis, seed, spawn ? &cursor : nullptr,
             live.random_table);
    if (p.kind == 2)
      return Trail(f, emitter, basis, age, seed);
    const auto* motion =
        spawn ? &f.Integrate(p, *live.effect, *spawn, slot) : nullptr;
    if (motion)
      seed = f.curve_seed;
    CurveSlots curve;
    if (spawn && slot < spawn->curve_slots.size())
      curve = {live.random_table, spawn->curve_slots[slot]};
    const auto values = p.At(age, seed, 0, curve);
    auto color = Shade(values);
    if (!(color[3] > .0001f) || (live.random_table && values.tint[3] < .01f))
      return false;
    // 局部批次的 GPU 顶点尚未乘 VS 槽 3 的发射器变换。这里在 CPU 端
    // 补同一变换，且只在显示时使用本拍挂点，不累乘到积分状态。
    auto position = [&](Vec v) {
      return (p.flags & 4) ? TransformPoint(basis.matrix, v) : v;
    };
    Vec center = World((motion ? position(motion->position) : f.At(p, age)) +
                       TransformVector(basis.matrix, values.offset));
    center += Unit(camera.eye - center) * p.z_offset;
    Vec angle =
        f.rotation + f.spin * (motion ? motion->elapsed : age) + values.angle;
    Vec right = camera.right, up = camera.up;
    switch (p.orientation) {
      case 8: {
        // 41A8F1 → 41A410 用本拍的三维位移旋转拖尾。将 +Y 轴转到
        // 速度方向，再反向放置精灵两轴，底边锚点留在粒子当前位置。
        const Vec last = motion ? position(motion->previous) : f.At(p, age - 1);
        Vec delta =
            motion ? motion->position - motion->previous : f.At(p, age) - last;
        if (Length2(delta) < 1.e-6f)
          delta = motion ? motion->position : f.At(p, age);
        const Vec dir = Unit(delta, {0, 0, 0});
        right = {-1, 0, 0};
        up = {0, -1, 0};
        if (std::abs(dir.y) >= 1.e-6f) {
          up = -dir;
          const float den = 1.f + dir.y;
          if (den > 1.e-6f) {
            const float x = dir.x / den;
            right = {x * dir.x - 1.f, dir.x, x * dir.z};
          } else {
            right = {1, 0, 0};
          }
        }
        break;
      }
      case 1: {
        Vec move =
            center -
            World((motion ? position(motion->previous) : f.At(p, age - 1)) +
                  TransformVector(basis.matrix,
                                  p.At(std::max(age - 1, 0.f), seed).offset));
        right = Unit(Cross(move, -camera.forward), camera.right);
        up = Unit(Cross(-camera.forward, right), camera.up);
        break;
      }
      case 2:
      case 9: {
        Vec move = center - World(Pos(basis.matrix));
        right = Unit(Cross(move, -camera.forward), camera.right);
        up = Unit(Cross(-camera.forward, right), camera.up);
        break;
      }
      case 5:
        right = {1, 0, 0};
        up = {0, 0, -1};
        break;
      case 7:
      case 11: {
        Mat axes = Mul(basis.matrix, Rotation(angle));
        right = Unit(TransformVector(axes, {1, 0, 0}), camera.right);
        up = Unit(TransformVector(axes, {0, 1, 0}), camera.up);
        angle.z = 0;
        break;
      }
    }
    float c = std::cos(angle.z), s = std::sin(angle.z);
    Vec size = Product(f.size, values.stretch) * (.5f * values.size);
    Vec x = (right * c + up * s) * size.x, y = (up * c - right * s) * size.y;
    if (!(Length2(x) > 1.e-14f && Length2(y) > 1.e-14f))
      return false;
    center += x * float(1 - p.pivot % 3) + y * float(p.pivot / 3 - 1);
    if (!std::isfinite(Length2(center) + Length2(x) + Length2(y)))
      return false;
    int cell = p.SpriteIndex(age, seed);
    // 419422 使用出生时选定的起始格，只有模式 2 在换格时继续消耗共享游标。
    if (spawn && live.random_table) {
      const int initial = f.atlas >= 0 ? f.atlas : std::max(0, p.cell);
      const int tick = p.step > 0 ? int(age / p.step) : 0;
      const int mask = p.cols * p.rows - 1;
      if (p.mode == 1 || p.mode == 2)
        cell = initial;
      else if (p.mode == 3 || p.mode == 5)
        cell = (initial + tick) & mask;
      else if (p.mode == 4 || p.mode == 6)
        cell = (initial - tick) & mask;
    } else if (f.atlas >= 0 && p.mode == 1) {
      cell = f.atlas;
    }
    if (spawn && slot < spawn->atlas.size())
      cell = spawn->atlas[slot];
    float du = 1.f / p.cols, dv = 1.f / p.rows;
    float u = cell % p.cols * du + p.scroll_u * p.scroll_scale * age + values.u;
    float v = cell / p.cols * dv + p.scroll_v * p.scroll_scale * age + values.v;
    batch.Quad(center, x, y, color, u, v, u + du, v + dv);
    return true;
  }
};
}  // namespace

struct Particles::Data {
  Stats stats;
  std::map<std::string, std::vector<Effect>> banks;
  std::vector<Cue> cues;
  std::unique_ptr<const glitter::ParticleRandomTable> random_table;
  std::map<const Effect*, LiveEffect> pre_roll;
  std::map<const Cue*, LiveEffect> playing;
  RandomState random;
  std::optional<double> previous;

  std::map<int, AttachmentState> attachments;
  std::map<uint64_t, PropTrack> props;
  const Rom* rom{};
  std::optional<Song> song;
  std::optional<ChartTimeline> timeline;
  std::map<int, std::string> cast;

  // 先完成资源装载，再建立只读引用。仅带挂点的效果需要保留曲目及动作时间轴。
  Data(const Rom& r, const Song& s, const ChartTimeline& tl,
       const ShowEffects& fx, const std::map<int, std::string>& outfits)
      : rom(&r) {
    if (fx.particles.empty() && !fx.particle_banks)
      return;
    random_table = glitter::ParticleRandomTable::Find(r.root);
    LoadBanks(s, fx);
    BuildCues(tl, fx);
    int remaining = kMaxBursts;
    for (auto& cue : cues) {
      auto& e = *cue.effect;
      if (e.space >= 2 && !song) {
        song = s;
        timeline = tl;
      }
      cue.Schedule(remaining);
    }
    PrepareBanks(s);
    stats.cues = int(cues.size());
    SetCast(outfits);
  }

  // 412BAC 逐库按文件内 EFCT 顺序构建预演场景，未被脚本点名的兄弟模板也会
  // 占用出生槽。10808BD5 在正式播放前清空出生计数，不应把预演计数累加两遍。
  void PrepareBanks(const Song& source) {
    std::set<const Effect*> requested;
    for (const auto& cue : cues)
      requested.insert(cue.effect);
    std::set<std::string> loaded;
    RandomState warm;
    auto prepare = [&](const std::string& name) {
      const auto bank = banks.find(name);
      if (bank == banks.end() || !loaded.insert(name).second)
        return;
      for (const auto& effect : bank->second) {
        if (!effect.pre_roll)
          continue;
        LiveEffect initial(effect);
        warm.sample = effect.seed + Word(effect.emitters.size());
        // 410633 每次最多推进两帧，每步只有一次发射机会。负时间表示尚无
        // 演员挂点，不能在加载线程提前采样实播骨骼。
        for (int left = effect.pre_roll; left > 0; left -= 2) {
          initial.ReserveCurves(effect, warm, random_table.get());
          initial.Advance(effect, float(std::min(left, 2)), -1., warm);
          AdvanceParticles(effect, initial, warm);
        }
        if (requested.contains(&effect))
          pre_roll.emplace(&effect, std::move(initial));
      }
    };
    // 先取场次表声明的库，缺省引用按实际使用补全。仅因同名文件前缀被
    // 索引、又未被脚本或场次表使用的库不参与本次预演。
    for (const auto& [_, values] : source.field_data) {
      std::map<int, std::string> slots;
      for (const auto& [key, value] : values) {
        constexpr std::string_view prefix = "effect_rs_list.";
        if (!key.starts_with(prefix))
          continue;
        int slot{};
        const auto* end = key.data() + key.size();
        const auto [last, error] =
            std::from_chars(key.data() + prefix.size(), end, slot);
        if (error == std::errc{} && last == end && slot >= 0)
          slots.emplace(slot, Lower(value));
      }
      for (const auto& entry : slots)
        prepare(entry.second);
    }
    for (const auto& [name, bank] : banks)
      if (std::any_of(bank.begin(), bank.end(), [&](const auto& effect) {
            return requested.contains(&effect);
          }))
        prepare(name);
  }

  // DVE 与 DRS 按库名配对，解码纹理的内存预算按曲目共享。整库解析成功后才提交统计。
  void LoadBanks(const Song& s, const ShowEffects& fx) {
    std::map<std::string, float> gains;
    for (auto& [_, values] : s.field_data)
      for (auto& [key, value] : values) {
        constexpr std::string_view prefix = "effect_rs_list.";
        if (!key.starts_with(prefix) || key.ends_with(".length"))
          continue;
        auto it =
            values.find("effect_emision_rs_list." + key.substr(prefix.size()));
        if (it == values.end())
          continue;
        auto& text = it->second;
        float f{};
        auto [last, ec] =
            platform::FromChars(text.data(), text.data() + text.size(), f);
        if (ec == std::errc{} && last == text.data() + text.size() && f > 0 &&
            f <= 128)
          gains[Lower(value)] = f;
      }

    struct Files {
      Reader dve{}, drs{};
    };

    std::map<std::string, Files> files;
    for (auto& item : fx.index) {
      auto name = Lower(item.name);
      if (name.ends_with(".dve"))
        files[Lower(item.bank)].dve = {item.data};
      if (name.ends_with(".drs"))
        files[Lower(item.bank)].drs = {item.data};
    }
    size_t budget = 256u << 20;
    for (auto& [name, file] : files) {
      try {
        Chunk dve(file.dve), drs(file.drs);
        Check(dve.tag == "DVEF" && dve.version == 9 && drs.tag == "DVRS",
              "Bad glitter bank");
        auto images = DecodeTextures(dve, drs, name, budget);
        auto& bank = banks[name];
        float gain = gains.contains(name) ? gains.at(name) : 1.f;
        Stats pending = stats;
        dve.Each("EFCT", [&](const Chunk& c) {
          bank.emplace_back(c, images, gain, pending);
        });
        stats = pending;
        stats.images += int(images.size());
        ++stats.banks;
      } catch (const std::runtime_error& e) {
        banks.erase(name);
        ++stats.errors;
        std::cerr << name << " / " << e.what() << '\n';
      }
    }
  }

  // 依照场次表提供的顺序取首个有效库和 EFCT 序号。此后不再改动库内向量，指针随库存活。
  const Effect* FindEffect(const ShowEffects& fx,
                           const std::string& name) const {
    auto entries = fx.particles.find(name);
    if (entries == fx.particles.end())
      return nullptr;
    for (const auto& ref : entries->second) {
      auto it = banks.find(Lower(ref.bank));
      if (it != banks.end() && size_t(ref.ordinal) < it->second.size())
        return &it->second[ref.ordinal];
    }
    return nullptr;
  }

  // 将每次 FIELD 出现分别展开为半开区间。同名效果再次触发时先结束原区间。
  void BuildCues(const ChartTimeline& tl, const ShowEffects& fx) {
    std::map<std::string, size_t> current;
    std::set<std::string> exact_stops;
    for (auto& ev : fx.events)
      if (!ev.play)
        exact_stops.insert(Lower(ev.name));
    // 同一场次允许同时列出播放和停止。播放在场次入口生效，停止在出口生效。
    for (size_t i = 0; i < tl.fields.size(); ++i) {
      auto& field = tl.fields[i];
      double leave =
          i + 1 < tl.fields.size() ? tl.fields[i + 1].time : tl.end_time;
      for (bool start : {true, false})
        for (auto& ev : fx.events) {
          if (ev.play != start || ev.field != field.index)
            continue;
          auto name = Lower(ev.name);
          auto opened = current.find(name);
          // PV740 有重复停止。仅在缺少同名资源且候选唯一时回退，不能占用其他精确停止事件。
          if (!start && opened == current.end() &&
              !fx.particles.contains(name)) {
            if (auto key = ParseCutKey(name)) {
              for (auto it = current.begin(); it != current.end(); ++it) {
                if (exact_stops.contains(it->first) ||
                    ParseCutKey(it->first) != key)
                  continue;
                if (opened != current.end()) {
                  opened = current.end();
                  break;
                }
                opened = it;
              }
              if (opened != current.end())
                ++stats.remapped_stops;
            }
          }
          if (opened != current.end()) {
            cues[opened->second].end = start ? field.time : leave;
            current.erase(opened);
          }
          if (!start)
            continue;
          const Effect* effect = FindEffect(fx, name);
          if (!effect) {
            ++stats.unresolved;
            continue;
          }
          current[name] = cues.size();
          cues.push_back({name, field.time, tl.end_time, effect, {}});
        }
    }
  }

  // 按角色代号复用挂点，阵容变化后同时清空角色姿态与依赖角色的道具轨迹。
  void SetCast(const std::map<int, std::string>& outfits) {
    if (!song)
      return;
    auto codes = song->cast;
    for (auto& [slot, code] : outfits)
      codes[slot] = code.substr(0, 3);
    if (codes == cast)
      return;
    cast = std::move(codes);
    attachments.clear();
    props.clear();
    bool needs_props = false;
    for (auto& cue : cues) {
      auto& e = *cue.effect;
      if (e.space == 2 && !attachments.contains(e.slot) &&
          cast.contains(e.slot)) {
        auto& actor = attachments[e.slot];
        try {
          actor.player = std::make_unique<MotionPlayer>(
              *rom, *song, *timeline, e.slot, cast.at(e.slot));
        } catch (const std::runtime_error& ex) {
          std::cerr << cue.name << " / " << ex.what() << '\n';
        }
      }
      if (e.space == 3)
        needs_props = true;
    }
    if (needs_props) {
      for (auto& track : PropTracks(*rom, *song, *timeline, cast))
        props.emplace(NameId(track.uid), std::move(track));
    }
  }

  // 角色按绝对帧取样，道具按歌曲秒数取样。标志位 2 表示只继承位移。
  std::optional<Mat> Attachment(const Effect& e, double time) {
    if (e.space < 2)
      return Identity();
    std::optional<Mat> result;
    if (e.space == 2) {
      auto it = attachments.find(e.slot);
      if (it != attachments.end())
        result = it->second.Sample(int(std::round(time * kFps)), e.bone);
    }
    if (e.space == 3) {
      auto it = props.find(e.object_id);
      PropTrack::Nodes nodes;
      Mat main;
      if (it != props.end() && it->second.Sample(time, nodes, main)) {
        auto node = nodes.find(e.node);
        result = node != nodes.end() ? node->second : main;
      }
    }
    if (result && (e.attach_flags & 2))
      result = Translate(Pos(*result));
    return result;
  }

  // 以模板寿命二分定位仍存活的发射批次，按出生顺序扣减模板容量和整帧四边形预算。
  // 返回本模板是否贡献了可见几何。即使没有可见粒子，效果本身也可能仍在播放。
  bool SampleTemplate(const Cue& cue, const Run& run, const Particle& p,
                      LiveSample live, double seconds, float frame,
                      FxColor tint, const FxCamera& camera, FxFrame& output,
                      int& remaining) {
    auto& e = *cue.effect;
    auto& m = *run.emitter;
    bool looping = (p.flags & 1) != 0;
    // 41931D、419729 的粒子回绕独立于 41142A 的发射器回绕。
    // 循环发射器仍然存活时，跨越其局部周期不能删除未退出的粒子。
    if (run.repeats && !e.loop && frame >= e.life && ((m.flags & 2) || looping))
      return false;
    const float earliest =
        looping && run.repeats ? -1.f : frame - (looping ? m.life : p.life);
    auto it = std::upper_bound(run.births.begin(), run.births.end(), earliest,
                               [](float t, auto& b) { return t < b.birth; });
    if (it == run.births.end() || it->birth > frame)
      return false;
    bool emitted = false;
    Sprite sprite(camera, e, p, tint);
    int free_count = p.capacity > 0 ? p.capacity : kMaxParticles;
    for (; it != run.births.end() && it->birth <= frame; ++it) {
      float age = frame - it->birth;
      if (!run.repeats && ((m.flags & 2) || looping) &&
          it->local + age >= m.life)
        continue;
      bool local = (p.flags & 4) != 0;
      double time =
          local ? seconds : cue.begin + (it->birth - e.pre_roll) / double(kFps);
      if (!local && it->dispatched_s >= 0)
        time = it->dispatched_s;
      auto root = Attachment(e, time);
      // 隐藏道具没有有效挂点，跳过本批，避免粒子在原点出现。
      if (!root)
        continue;
      // 世界粒子保留出生批次的随机变换，局部粒子和拖尾跟随各自采样时刻。
      float et = local ? frame : float(it->birth);
      float mt = local ? it->local + age : float(it->local);
      auto transform =
          BuildBasis(e, m, *root, et, mt, it->seed,
                     local && live.emitter ? live.emitter->slots : it->slots);
      if (looping)
        age = std::fmod(age, float(p.life));
      if (p.kind == 2 && local) {
        sprite.history.clear();
        for (int k = 1; k <= std::min(p.history, int(age)); ++k) {
          auto previous = Attachment(e, seconds - k / double(kFps));
          if (!previous)
            break;  // 挂点不可见时截断尾迹，不跨越隐藏区间连线。
          sprite.history.push_back(
              BuildBasis(e, m, *previous, frame - k, mt - k, it->seed));
        }
      }
      const auto* allocation = live.Current(*it, p);
      int count =
          std::min(free_count, allocation ? allocation->count : it->count);
      free_count -= count;
      int quads = p.kind == 2 ? std::max(1, std::min(p.history, int(age))) : 1;
      for (int n = 0; n < count; ++n) {
        if (remaining < quads) {
          output.skipped += count - n;
          break;
        }
        remaining -= quads;
        Word seed = it->seed + Word(n) * 0xd1b54a35u;
        if (sprite.Draw(m, transform, age, seed, live, *it, n)) {
          ++output.emitted;
          emitted = true;
        }
      }
      if (!free_count)
        break;
    }
    if (!sprite.batch.vertices.empty())
      output.batches.push_back(std::move(sprite.batch));
    return emitted;
  }

  // 歌曲秒数转效果帧，预滚可使第一个画面已有粒子。仅吸附浮点舍入造成的亚帧误差。
  void SampleCue(const Cue& cue, double seconds, const FxCamera& camera,
                 FxFrame& output, int& remaining) {
    auto& e = *cue.effect;
    if (!camera.show_actors && (e.space == 2 || e.space == 3))
      return;
    const auto state = previous == seconds ? playing.find(&cue) : playing.end();
    const bool live = state != playing.end();
    float frame = live ? state->second.frame
                       : float((seconds - cue.begin) * kFps) + e.pre_roll;
    if (!live && std::abs(frame - std::round(frame)) < .001f)
      frame = std::round(frame);
    auto tint = e.Sample(frame, live ? state->second.slots : CurveSlots{}).tint;
    bool active = frame < e.life || e.loop;
    for (std::size_t i = 0; i < cue.runs.size(); ++i) {
      const Run& run = live ? state->second.emitters[i].run : cue.runs[i];
      auto& m = *run.emitter;
      if (run.births.empty() || frame < run.births.front().birth)
        continue;
      for (const auto& p : m.particles) {
        LiveSample playback;
        if (live)
          playback = {&state->second, &state->second.emitters[i],
                      random_table.get()};
        if (SampleTemplate(cue, run, p, playback, seconds, frame, tint, camera,
                           output, remaining))
          active = true;
      }
    }
    if (active) {
      if (output.active < 3) {
        if (!output.label.empty())
          output.label += " + ";
        output.label += cue.name;
      }
      ++output.active;
    }
  }

  // 41ED50 在全部出生后依次更新仍然活跃的粒子。碰撞和随机切图消耗
  // 的槽位会改变下次 EFCT 的相位，因此不能推迟到 Draw 时才运行。
  void AdvanceParticles(const Effect& effect, LiveEffect& live,
                        RandomState& state) {
    if (!random_table)
      return;
    for (auto& run : live.emitters) {
      const auto& m = *run.run.emitter;
      const auto& births = run.run.births;
      for (size_t j = 0; j < m.particles.size(); ++j) {
        const auto& p = m.particles[j];
        const bool collide = (p.flags & 32) && !(p.flags & 0x41) && p.kind != 2;
        const auto alpha = std::find_if(
            p.curves.begin(), p.curves.end(),
            [](const Curve& curve) { return curve.channel == kAlpha; });
        const bool can_hide =
            alpha != p.curves.end() && alpha + 1 != p.curves.end();
        const bool variable =
            std::any_of(p.curves.begin(), p.curves.end(),
                        [](const auto& c) { return (c.flags & 8) != 0; });
        for (size_t k = run.pools[j].head; k < births.size(); ++k) {
          const auto& birth = births[k];
          const float age = live.frame - birth.birth;
          auto& spawn = run.spawns[k * m.particles.size() + j];
          if (!spawn.count || (!(p.flags & 1) && age >= p.life))
            continue;
          const bool born = spawn.tick + 1 == live.steps.size();
          const float before =
              born ? 0.f
                   : std::max(0.f, age - live.steps[live.steps.size() - 2]);
          const int shifts = (p.mode == 2 && p.step > 0 && p.last > p.first)
                                 ? int(age / p.step) - int(before / p.step)
                                 : 0;
          // 不发生逐粒随机事件时整批推进。空曲线已被解析器拒绝。
          if (!collide && !variable && !shifts && !can_hide) {
            state.sample += Word(spawn.count * p.curves.size());
            continue;
          }
          std::optional<Basis> basis;
          // 未安装角色和道具时只预热独立世界粒子。动态挂点等首次取样再求。
          if (collide && (birth.dispatched_s >= 0 || effect.space < 2)) {
            auto root = Attachment(effect, birth.dispatched_s);
            if (root)
              basis = BuildBasis(effect, m, *root, birth.birth, birth.local,
                                 birth.seed, birth.slots);
          }
          if (variable)
            spawn.curve_slots.resize(spawn.count);
          if (shifts)
            spawn.atlas.resize(spawn.count);
          for (int i = 0; i < spawn.count; ++i) {
            if (basis) {
              Word cursor = spawn.cursor + Word(i);
              Flight flight(p, m, *basis, birth.seed, &cursor,
                            random_table.get());
              flight.Integrate(p, live, spawn, i, &state.sample);
            }
            if (shifts) {
              state.sample += Word(shifts);
              SpawnRandom rng{state.sample - 1, random_table.get()};
              spawn.atlas[i] = p.first + rng.Index(p.last - p.first + 1);
            }
            if (variable)
              spawn.curve_slots[i] = state.sample;
            // 4180A1 透明度不足时跳过其后的曲线，但保留透明度自身的一槽。
            if (can_hide) {
              Word index = Word(alpha - p.curves.begin());
              SpawnRandom rng{spawn.cursor + Word(i), random_table.get()};
              if (alpha->At(age, Word(rng.Index(4096)) + index,
                            {random_table.get(), state.sample + index}) <
                  .01f) {
                state.sample += index + 1;
                continue;
              }
            }
            state.sample += Word(p.curves.size());
          }
        }
      }
    }
  }

  // 只有实际跨过入口，才能确定哪个画面播了首拍。直接进入中段继续
  // 查静态排程，避免把整首歌的历史误作一次超长派发。
  void AdvancePlayback(double seconds, float measured_step) {
    if (!std::isfinite(seconds) || previous == seconds)
      return;
    if (previous && seconds < *previous)
      ResetPlayback();
    const float step = std::isfinite(measured_step) && measured_step > 0
                           ? measured_step
                       : previous ? float((seconds - *previous) * kFps)
                                  : 1.f;
    std::vector<std::pair<const Effect*, LiveEffect*>> active;
    for (const auto& cue : cues) {
      if (seconds < cue.begin || seconds >= cue.end) {
        playing.erase(&cue);
        continue;
      }
      auto it = playing.find(&cue);
      if (it == playing.end()) {
        if ((!previous && seconds != cue.begin) ||
            (previous && *previous >= cue.begin))
          continue;
        const auto warm = pre_roll.find(cue.effect);
        // 40F7C2 按效果标识设定临时游标，4110E0 每构造一个发射器递增一次。
        // 此处不改动出生序号，也不重复计入已有的预演。
        if (warm == pre_roll.end())
          random.sample = cue.effect->seed + Word(cue.effect->emitters.size());
        it = warm == pre_roll.end()
                 ? playing.try_emplace(&cue, *cue.effect).first
                 : playing.emplace(&cue, warm->second).first;
      }
      active.emplace_back(cue.effect, &it->second);
    }
    for (auto [effect, live] : active)
      live->ReserveCurves(*effect, random, random_table.get());
    for (auto [effect, live] : active)
      live->Advance(*effect, step, seconds, random);
    for (auto [effect, live] : active)
      AdvanceParticles(*effect, *live, random);
    previous = seconds;
  }

  void ResetPlayback() noexcept {
    playing.clear();
    random = {};
    previous.reset();
  }

  // 逐事件按原表顺序追加批次，保持半透明粒子的绘制次序以及跨事件共享的预算。
  void Sample(double seconds, const FxCamera& camera, FxFrame& output) {
    if (!std::isfinite(seconds))
      return;
    int remaining = kMaxParticles;
    for (auto& cue : cues) {
      if (seconds < cue.begin || seconds >= cue.end)
        continue;
      SampleCue(cue, seconds, camera, output, remaining);
    }
  }
};

Particles::Particles(const Rom& rom, const Song& song, const ChartTimeline& tl,
                     const ShowEffects& effects,
                     const std::map<int, std::string>& cast)
    : data_(std::make_unique<Data>(rom, song, tl, effects, cast)) {
}

Particles::~Particles() = default;
Particles::Particles(Particles&&) noexcept = default;
Particles& Particles::operator=(Particles&&) noexcept = default;

std::vector<Particles::TextureCue> Particles::TextureSchedule() const {
  std::vector<TextureCue> uses;
  for (const auto& cue : data_->cues) {
    // 预滚可让较早的发射已经发生，但该事件的图像不能早于场次入口显示。
    // 同一遮罩常被多个模板共用，只记录本次事件内它最早可能被绘制的时间。
    std::unordered_map<const SceneImage*, std::size_t> seen;
    for (const auto& run : cue.runs) {
      if (run.births.empty())
        continue;
      const float delay =
          std::max(0.f, run.births.front().birth - cue.effect->pre_roll);
      const double time = cue.begin + delay / double(kFps);
      if (time >= cue.end)
        continue;
      for (const auto& p : run.emitter->particles) {
        for (const auto& image : {p.image, p.mask}) {
          if (!image || image->cube || image->rgba.empty())
            continue;
          const auto [it, added] = seen.emplace(image.get(), uses.size());
          if (added)
            uses.push_back({time, image});
          else
            uses[it->second].time = std::min(uses[it->second].time, time);
        }
      }
    }
  }
  std::stable_sort(uses.begin(), uses.end(), [](const auto& a, const auto& b) {
    return a.time < b.time;
  });
  return uses;
}

void Particles::AdvancePlayback(double seconds, float measured_step) {
  data_->AdvancePlayback(seconds, measured_step);
}

void Particles::ResetPlayback() noexcept {
  data_->ResetPlayback();
}

void Particles::Sample(double seconds, const FxCamera& camera,
                       FxFrame& output) {
  data_->Sample(seconds, camera, output);
}

void Particles::SetCast(const std::map<int, std::string>& cast) {
  data_->SetCast(cast);
}

const Particles::Stats& Particles::GetStats() const {
  return data_->stats;
}
}  // namespace anydiva
