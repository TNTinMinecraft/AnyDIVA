#include "effects/weather.h"

#include <chrono>
#include <mutex>

#include "effects/fog_motion.h"
#include "effects/stage_fx_data.h"
#include "resources/dsc.h"

namespace anydiva {
namespace {
using object::Check;
using rig::Vec;
using stagefx::Images;
using stagefx::Table;
using stagefx::Texture;

constexpr float kTau = 6.28318530718f;
constexpr int kRainGroups = 8;
template <class State>
struct History;
struct SnowField;
struct LeafField;

enum Kind { kMist, kRain, kSnow, kLeaf };

constexpr const char* kKeys[]{"fog_ring", "rain", "snow", "leaf"};
constexpr const char* kLabels[]{"环雾", "雨", "雪", "花瓣 / 彩纸"};

// 取非负小数部分，反向风越过零点时仍在 [0,1) 内循环。
float Fract(float x) {
  return x - std::floor(x);
}

float Sat(float x) {
  return std::clamp(x, 0.f, 1.f);
}

Vec Product(Vec a, Vec b) {
  return {a.x * b.x, a.y * b.y, a.z * b.z};
}

// ROM 的 offset 是体积底面中心，转换为 XYZ 下界。
Vec Bottom(Vec range, Vec offset) {
  return offset - Vec{range.x * .5f, 0, range.z * .5f};
}

// 地面参数借用四通道存储，顺序为 X 最小值、最大值，Z 最小值、最大值。
bool Inside(FxColor area, Vec p) {
  return p.x >= area[0] && p.x <= area[1] && p.z >= area[2] && p.z <= area[3];
}

// 舞台表只给出分布。沿用 StageWeather 的固定种子，按粒子和分量寻址，跳转不依赖上一帧。
float RandomUnit(unsigned i, unsigned lane) {
  auto n = i * 0x9e3779b9u + lane * 0x85ebca6bu + 0xa53a9b37u;
  n = (n ^ (n >> 16)) * 0x7feb352du;
  n = (n ^ (n >> 15)) * 0x846ca68bu;
  return float((n ^ (n >> 16)) >> 8) / 16777216.f;
}

struct Seed {
  Vec uvw;
  float w;

  explicit Seed(unsigned i)
      : uvw{RandomUnit(i, 0), RandomUnit(i, 1), RandomUnit(i, 2)},
        w(RandomUnit(i, 3)) {}
};

struct Layer {
  Kind kind;
  Texture image;
  FxColor color{}, ground{};
  int count{}, far_count{};
  float width{}, length{}, plane{}, rate{}, interval{}, density{}, bias{};
  bool split{};
  Vec wind{}, spread{}, range{}, offset{}, far_range{}, far_offset{};
  std::array<Vec, kRainGroups> drift{};
  std::shared_ptr<History<SnowField>> snow;
  std::shared_ptr<History<LeafField>> leaves;

  // 同名字段在各类舞台参数中单位不同，按效果解读，雨雪还需预生成分组漂移速度。
  Layer(Kind k, const Table& t, const std::string& stem, Images& images)
      : kind(k) {
    color = t.Rgba("color");
    if (kind == kMist) {
      count = int(t.Number("num_ptcls"));
      wind = t.ReadVector("wind_dir");
      width = t.Number("ptcl_size");
      length = t.Number("ring_size");
      density = t.Number("density");
      bias = t.Number("density_offset");
      Check(length > 0 && width > 0, "Invalid fog ring");
    } else {
      range = t.ReadVector("range");
      offset = t.ReadVector("offset");
      if (kind == kLeaf) {
        count = int(t.Number("num_initial_ptcls"));
        wind = t.ReadVector("wind");
        width = t.Number("psize");
        ground = t.Rgba("lie_plane_xz");
        split = t.Number("split_tex") > 0;
        rate = t.Number("frame_speed_coef");
        interval = t.Number("emit_interval");
        Check(count <= 2048 && rate > 0 && rate <= 100 && interval >= .001f,
              "Invalid leaf rate");
      } else {
        wind = t.ReadVector("velocity");
        spread = t.ReadVector("vel_range");
        if (kind == kSnow) {
          count = int(t.Number("num_snow"));
          far_count = int(t.Number("num_snow_gpu"));
          far_range = t.ReadVector("range_gpu");
          far_offset = t.ReadVector("offset_gpu");
          ground = t.Rgba("colli_ground");
          plane = t.Number("colli_ground", 4);
        } else {
          count = int(t.Number("num_rain"));
          width = t.Number("psize");
          length = t.Number("psize", 1);
        }
      }
      auto positive = [](Vec v) { return v.x > 0 && v.y > 0 && v.z > 0; };
      Check((!count || positive(range)) && (!far_count || positive(far_range)),
            "Invalid weather volume");
    }
    Check(count >= 0 && count <= 65536 && far_count >= 0 &&
              far_count <= 131072 && count + far_count > 0,
          "Invalid weather count");
    for (int i = 0; i < kRainGroups; ++i)
      drift[i] = wind + Product(spread,
                                {RandomUnit(i, 6) - .5f, RandomUnit(i, 7) - .5f,
                                 RandomUnit(i, 8) - .5f});
    image =
        images.Get(t.Text("tex_name"), stem, kind == kRain || kind == kSnow);
  }
};

struct View {
  const FxCamera& c;
  float y;

  // 垂直视场角为弧度，y 是单位深度处的半屏高度。
  explicit View(const FxCamera& camera)
      : c(camera), y(std::tan(std::clamp(c.fov, .01f, 3.f) * .5f)) {}

  // 用世界空间包围球保守裁剪 16:9 视锥，同时返回沿相机前向的有符号深度。
  bool Visible(Vec p, float radius, float& depth) const {
    Vec d = p - c.eye;
    depth = Dot(d, c.forward);
    return depth + radius > .005f &&
           std::abs(Dot(d, c.up)) <= depth * y + radius * (1 + y) &&
           std::abs(Dot(d, c.right)) <=
               depth * (y * 16 / 9) + radius * (1 + y * 16 / 9);
  }
};

// 在归一化体积内循环，再映射回世界空间，避免每帧保存所有雨雪的位置。
Vec Wrap(Vec x, Vec origin, Vec extent) {
  return origin + Product({Fract(x.x), Fract(x.y), Fract(x.z)}, extent);
}

struct Drift {
  Vec offset;
  float opacity;
};

// 0x3E5E70–0x3E5F28 将八组雨的初始 Y 位移错开 12.5 个单位。
// 位移到 −100 时回绕整组并清零 XZ，首尾各一单位淡出。按场内秒数直接求周期，支持倒放。
Drift RainShift(Vec velocity, int group, float seconds) {
  float y = -5.f - 12.5f * group;
  if (velocity.y < 0 && y + velocity.y * seconds < -100.f) {
    seconds =
        std::fmod(seconds - (100.f + y) / -velocity.y, 100.f / -velocity.y);
    y = 0;
  }
  Vec offset = velocity * seconds;
  offset.y += y;
  return {offset, Sat(std::min(-offset.y, offset.y + 100))};
}

// rain_vs 用 UV.y 沿逆速度方向拉伸一条雨线，UV.x 则沿视线与切向量的叉积展开。
// 0x3E639D 和 0x3E6584–0x3E65AC 按 1/30 秒曝光换算，区别于位置更新的 60 Hz。
void Rain(const Layer& p, float t, const View& view,
          const std::vector<Seed>& seeds, FxBatch& batch) {
  auto base = Bottom(p.range, p.offset);
  for (int g = 0; g < kRainGroups; ++g) {
    auto [delta, alpha] = RainShift(p.drift[g], g, t);
    if (!(alpha > 0))
      continue;
    Vec move{delta.x / p.range.x, delta.y / p.range.y, delta.z / p.range.z};
    Vec tangent = p.drift[g] * (-p.length / 30.f);
    float bound = rig::Length(tangent) + p.width;
    auto color = p.color;
    color[3] *= alpha;
    for (int i = g * p.count / kRainGroups; i < (g + 1) * p.count / kRainGroups;
         ++i) {
      Vec pos = Wrap(seeds[i].uvw + move, base, p.range);
      float depth;
      if (!view.Visible(pos, bound, depth))
        continue;
      Vec side =
          rig::Unit(Cross(pos - view.c.eye, tangent), view.c.right) * p.width;
      batch.Quad(pos + (side + tangent) * .5f, side * .5f, -tangent * .5f,
                 color);
    }
  }
}

// 仅在访问有状态的天气层时推进 60 Hz 模拟。快照以场内时间为键，和相机、取景次数无关。
// 每个预设独立持有缓存。相机预览和后台抽帧若共用 Weather，在此串行访问同一层。
template <class State>
struct History {
  static constexpr int kStride = 1200, kMaxTicks = 360 * 60;
  std::mutex guard;
  std::map<int, State> snapshots;
  std::optional<State> current;
  int tick{};

  // 倒放或跳过已计算的帧时，从最近且不晚于目标的状态继续。异常时间只回放有限的预热段。
  template <class Draw>
  void Sample(const Layer& p, double seconds, Draw draw) {
    std::lock_guard lock(guard);
    int target = int(std::floor(seconds * 60 + .000001));
    if (target > kMaxTicks)
      target = 120 + target % 120;
    if (!current || tick > target || target - tick >= kStride) {
      auto checkpoint = snapshots.upper_bound(target);
      if (checkpoint != snapshots.begin() &&
          (tick > target || std::prev(checkpoint)->first > tick)) {
        --checkpoint;
        tick = checkpoint->first;
        current = checkpoint->second;
      } else if (!current || tick > target) {
        current.emplace(p);
        tick = 0;
      }
    }
    while (tick < target) {
      current->Advance(p, ++tick);
      if (tick % kStride == 0 && tick <= kMaxTicks)
        snapshots.try_emplace(tick, *current);
    }
    draw(*current);
  }
};

// 0x3EB3C4/0x3EB404 和 0x3EBA98/0x3EBAA0 分别构造近、远两组深度衰减。
// snow_particle(_cpu)_vs 先将 720p 像素直径裁到 [1,63]，再按投影反算四边形的世界半径。
struct SnowProjection {
  const View& view;
  float factor;
  bool far;
  FxColor tint;

  // 将垂直半视场角和着色器常量合并，每层只求一次开方。
  SnowProjection(const Layer& p, const View& v, bool distant)
      : view(v),
        factor(1.f / (v.y * std::sqrt(distant ? .6936f : 1.156f))),
        far(distant),
        tint(p.color) {}

  // 朝向相机的正方形所有角深度相同。用真实投影半径测试四条边，避免固定世界半径造成边缘误裁。
  void Quad(Vec pos, float pixels, float alpha, FxBatch& batch) const {
    Vec delta = pos - view.c.eye;
    float depth = Dot(delta, view.c.forward);
    if (!(depth > .005f))
      return;
    float scale = factor / depth;
    float half_height = depth * view.y;
    float size = half_height / 720.f * std::clamp(pixels * scale, 1.f, 63.f);
    if (std::abs(Dot(delta, view.c.up)) > half_height + size ||
        std::abs(Dot(delta, view.c.right)) > half_height * (16.f / 9) + size)
      return;
    auto color = tint;
    color[3] *= alpha * Sat(far ? .9f - .2f * scale : 1.05f - .1f * scale);
    if (!(color[3] > 0))
      return;
    batch.Quad(pos, view.c.right * size, view.c.up * size, color, 0, 1, 1, 0);
  }
};

// 成对飞雪和四组远雪共用速度积分。随机扰动每 15–35 帧更新，沿用本地种子便于跳转。
// 0x3EAF30–0x3EAFFF 每步先加风力再乘 0.98 阻尼，最后用新速度更新位置。
struct SnowMotion {
  Vec pos, velocity, accel;
  int timer = 1;

  // 扰动逐粒子、逐帧寻址，地面雪点的数量不会改变空中粒子的随机序列。
  void Advance(const Layer& p, unsigned id, int tick) {
    if (--timer <= 0) {
      auto key = id + unsigned(tick) * 0x9e3779b9u;
      timer = 15 + int(RandomUnit(key, 9) * 21);
      accel = p.wind + Product(p.spread, {RandomUnit(key, 6) - .5f,
                                          RandomUnit(key, 7) - .5f,
                                          RandomUnit(key, 8) - .5f});
    }
    velocity = (velocity + accel * (1.f / 60.f)) * .98f;
    pos += velocity * (1.f / 60.f);
  }
};

struct Flake {
  Vec pos;
  float size, alpha;
};

struct Pair {
  SnowMotion motion;
  Vec offset;
  float size, alpha, other_size, other_alpha;
};

// 远雪在归一化体积里循环。近雪每两颗共用一个中心轨迹，触地会产生最多六颗渐隐雪点。
struct SnowField {
  static constexpr unsigned kFarGroups = 4;
  std::array<SnowMotion, kFarGroups> distant{};
  std::vector<Pair> pairs;
  std::vector<Flake> ground;

  // 0x3EA860–0x3EAA32 按对设置近雪初始高度、直径、透明度和第二颗相对偏移。
  explicit SnowField(const Layer& p) {
    for (unsigned i = 0; i < kFarGroups; ++i) {
      distant[i].pos.y = -5.f - 25.f * i;
      distant[i].velocity = p.drift[i];
    }
    pairs.reserve((p.count + 1) / 2);
    for (int i = 0; i < p.count; i += 2) {
      Seed seed(i);
      float low = std::max(p.offset.y, p.plane);
      Vec start = Bottom(p.range, p.offset) + Product(seed.uvw, p.range);
      start.y = std::lerp(low, p.offset.y + p.range.y, seed.uvw.y);
      float a = .3f + .4f * seed.w, b = a * (.3f + .5f * RandomUnit(i, 5));
      Vec offset = Seed(i + 1).uvw - Vec{.5f, .5f, .5f};
      Vec velocity = p.wind + Product(p.spread, {RandomUnit(i, 6) - .5f,
                                                 RandomUnit(i, 7) - .5f,
                                                 RandomUnit(i, 8) - .5f});
      pairs.push_back({{start, velocity, {}},
                       offset * (.035f * (a + b)),
                       31 * a,
                       .4f + .5f * RandomUnit(i, 4),
                       31 * b,
                       .3f + .3f * RandomUnit(i + 1, 3)});
    }
  }

  // 触地后在局部矩形上方 3 厘米处生成静止雪点。0x3EA650 和 0x3EB227 给出数量和淡出曲线。
  void Scatter(const Pair& pair, unsigned key, float plane) {
    for (int i = 0; i < 6 && ground.size() < 8192; ++i) {
      Vec pos = pair.motion.pos;
      pos.x += .05f * (RandomUnit(key, 3 * i) - .5f);
      pos.z += .05f * (RandomUnit(key, 3 * i + 1) - .5f);
      pos.y = plane;
      ground.push_back({pos,
                        pair.size * (.2f + .5f * RandomUnit(key, 3 * i + 2)),
                        pair.alpha * .6f});
    }
  }

  // 近雪离开底界或进入接触矩形后回到顶端，X、Z 和初速从新种子独立取样。
  void Advance(const Layer& p, int tick) {
    for (unsigned i = 0; i < kFarGroups; ++i) {
      auto& group = distant[i];
      group.Advance(p, i + 100000, tick);
      if (group.pos.y < -100)
        group.pos = {};
    }
    for (unsigned i = 0; i < pairs.size(); ++i) {
      auto& pair = pairs[i];
      auto& m = pair.motion;
      m.Advance(p, i * 2, tick);
      bool contact = m.pos.y >= p.offset.y && m.pos.y < p.plane + .03f &&
                     Inside(p.ground, m.pos);
      if (!contact && m.pos.y >= p.offset.y)
        continue;
      unsigned key = i + unsigned(tick) * 0x85ebca6bu;
      if (contact)
        Scatter(pair, key, p.plane + .03f);
      m.pos = p.offset + Product(p.range, {RandomUnit(key, 18) - .5f, 1,
                                           RandomUnit(key, 19) - .5f});
      m.velocity = p.wind + Product(p.spread, {RandomUnit(key, 20) - .5f,
                                               RandomUnit(key, 21) - .5f,
                                               RandomUnit(key, 22) - .5f});
      m.timer = 1;
    }
    for (auto& flake : ground)
      flake.alpha *= .95f;
    std::erase_if(ground,
                  [](const Flake& flake) { return flake.alpha < .02f; });
  }

  // 0x3EAC04–0x3EAC19 为远雪选取 31×[0.4,0.9) 的基准直径。远雪仍以原种子在体积内循环。
  void Draw(const Layer& p, const View& view, const std::vector<Seed>& seeds,
            FxBatch& batch) const {
    SnowProjection far(p, view, true), near(p, view, false);
    auto base = Bottom(p.far_range, p.far_offset);
    for (unsigned g = 0; p.far_count && g < kFarGroups; ++g) {
      auto d = distant[g].pos;
      Vec move{d.x / p.far_range.x, d.y / p.far_range.y, d.z / p.far_range.z};
      float alpha = Sat(std::min(-d.y, d.y + 100));
      if (!alpha)
        continue;
      for (unsigned i = g * p.far_count / kFarGroups;
           i < (g + 1) * p.far_count / kFarGroups; ++i) {
        const auto& seed = seeds[i];
        Vec pos = Wrap(seed.uvw + move, base, p.far_range);
        far.Quad(pos, 31 * (.4f + .5f * seed.w), alpha, batch);
      }
    }
    for (const auto& pair : pairs) {
      near.Quad(pair.motion.pos, pair.size, pair.alpha, batch);
      near.Quad(pair.motion.pos + pair.offset, pair.other_size,
                pair.other_alpha, batch);
    }
    for (const auto& f : ground)
      near.Quad(f.pos, f.size, f.alpha, batch);
  }
};

// 叶片的 UV2 用于八面体编码，fs_fx.sc 在插值后恢复世界空间法线。
std::array<float, 2> LeafNormal(Vec normal) {
  normal *=
      1.f / (std::abs(normal.x) + std::abs(normal.y) + std::abs(normal.z));
  float nx =
      normal.z < 0 ? std::copysign(1 - std::abs(normal.y), normal.x) : normal.x;
  float ny =
      normal.z < 0 ? std::copysign(1 - std::abs(normal.x), normal.y) : normal.y;
  return {nx, ny};
}

// 0x3E23C7–0x3E24BE 的旋转顺序为 Rx·Ry·Rz。模拟只需法线，绘制时再求其余两轴。
struct LeafAxes {
  Vec right, up, normal;

  // 输入为弧度，三个列向量依次对应叶片局部 X、Y 和法线。
  explicit LeafAxes(Vec a) {
    float cx = std::cos(a.x), sx = std::sin(a.x), cy = std::cos(a.y),
          sy = std::sin(a.y);
    float cz = std::cos(a.z), sz = std::sin(a.z);
    Vec x{cy, sx * sy, -cx * sy}, y{0, cx, sx};
    right = x * cz + y * sz;
    up = y * cz - x * sz;
    normal = {sy, -sx * cy, cx * cy};
  }
};

struct Petal {
  Vec pos, velocity, angle, spin;
  bool landed{}, fresh{};

  // 0x3E1B65 和 0x3E1CA0 的 XZ 范围是半宽。初始叶片已向下运动，之后从体积顶面静止发射。
  Petal(const Layer& p, unsigned id, bool initial) : fresh(!initial) {
    Seed s(id);
    pos = p.offset + Product(p.range, {2 * s.uvw.x - 1, initial ? s.uvw.y : 1,
                                       2 * s.uvw.z - 1});
    velocity.y = initial ? -1.f : 0;
    angle = {6.28f * s.w, 6.28f * RandomUnit(id, 4), 0};
    spin = {3.f * (1 + RandomUnit(id, 5)), 1.5f * (1 + RandomUnit(id, 6)), 10};
  }

  // 0x3E1FCB–0x3E20F6 将相对风分解为法向压力和二次阻力。先更新速度，再用新速度推进位置。
  // 原程序绘制后回写法线。初始叶片已在第零帧绘制，后续新发射的叶片在第一次积分前尚未绘制，
  // 此时使用 0x3E1D14 的默认 +Z 轴。之后从角度重算法线，跳转时不依赖中间帧是否渲染。
  void Advance(const Layer& p, float dt) {
    if (landed)
      return;
    Vec normal = fresh ? Vec{0, 0, 1} : LeafAxes(angle).normal;
    fresh = false;
    Vec relative = p.wind - velocity;
    Vec acceleration = normal * (35 * Dot(relative, normal)) +
                       Vec{0, -9.8f, 0} +
                       relative * (5 * rig::Length(relative));
    angle += spin * (rig::Length(velocity) * dt);
    velocity += acceleration * dt;
    pos += velocity * dt;
    if (pos.y < p.offset.y)
      landed = true;
    else if (pos.y < .01f && pos.y > -.09f && Inside(p.ground, pos)) {
      pos.y = .01f;
      angle.x = -kTau * .25f;
      angle.y = 0;
      landed = true;
    }
  }

  // 0x3E2206–0x3E22C5 的两个对角抬高 0.2 倍宽度。原版飞行时绘制正反面，
  // 这里按相机选择一组顶点法线。顺序与 FxBatch::Quad 的左上、右上、左下、右下一致。
  void Draw(const Layer& p, unsigned id, const View& view,
            FxBatch& batch) const {
    float depth;
    if (!view.Visible(pos, p.width, depth))
      return;
    auto [right, up, normal] = LeafAxes(angle);
    float sign = Dot(normal, view.c.eye - pos) < 0 ? -1.f : 1.f;
    if (landed && sign < 0)
      return;
    float step = p.split ? .5f : 1.f;
    float u = p.split ? .5f * (id & 1) : 0,
          v = p.split ? .5f * ((id >> 1) & 1) : 0;
    auto first = batch.vertices.size();
    batch.Quad(pos, right * (p.width * .5f), up * (p.width * .5f), p.color, u,
               v + step, u + step, v);
    Vec bend = normal * (.2f * p.width);
    batch.vertices[first].pos += bend;
    batch.vertices[first + 3].pos += bend;
    constexpr float x[] = {.4f, -.2f, 0, -.4f}, y[] = {-.4f, -.2f, 0, .4f};
    for (size_t i = 0; i < 4; ++i) {
      auto [nx, ny] = LeafNormal((normal + right * x[i] + up * y[i]) * sign);
      auto& vertex = batch.vertices[first + i];
      vertex.u2 = nx;
      vertex.v2 = ny;
    }
  }
};

struct LeafField {
  static constexpr size_t kCapacity = 2048;
  std::vector<Petal> petals;
  float elapsed{}, next{};

  // 0x3E1B06–0x3E1B35 共 2048 个槽，包括初始叶片和后续发射，不循环复用落地粒子。
  explicit LeafField(const Layer& p) : next(p.interval) {
    petals.reserve(kCapacity);
    for (int i = 0; i < p.count; ++i)
      petals.emplace_back(p, i, true);
  }

  // frame_speed_coef 缩放模拟步长和后续发射间隔。ROM 预设均为 1，更高倍率用子步保持积分稳定。
  void Advance(const Layer& p, int) {
    int steps = int(std::ceil(p.rate));
    float dt = p.rate / (60 * steps);
    elapsed += dt * steps;
    while (elapsed > next && petals.size() < kCapacity) {
      petals.emplace_back(p, unsigned(petals.size()), false);
      next += p.interval * p.rate;
    }
    for (int i = 0; i < steps; ++i)
      for (auto& petal : petals)
        petal.Advance(p, dt);
  }

  // 自身序号决定分图索引，可见性变化不影响其他叶片的纹理格。
  void Draw(const Layer& p, const View& view, FxBatch& batch) const {
    batch.leaf = true;
    batch.cutoff = .5f;
    for (unsigned i = 0; i < petals.size(); ++i)
      petals[i].Draw(p, i, view, batch);
  }
};

// 参照 fog_ptcl.vert 和 0x3E0870。世界 XZ 落在专用 256×256 密度图上，
// 投影固定覆盖 ±8 单位。ring_size 只决定初始分布和回绕边界，PV241 的值为 60。
// 复用 vs_fx 的 1280×720 逻辑坐标，ptcl_size 表示目标图上的完整像素宽度。
void FogPoints(const Layer& p, double start, double seconds,
               const std::vector<Seed>& seeds,
               weather_detail::FogTrack* contacts, FogRingFrame& ring,
               int& skipped) {
  ring.bias = Sat(p.bias);
  auto& frame = ring.points;
  frame.active = 1;
  auto& batch = frame.batches.emplace_back();
  batch.screen = true;
  batch.depth_test = false;
  batch.image = p.image;
  const int count = std::min(p.count, 2000);
  batch.vertices.reserve(size_t(count) * 4);
  const float scale = p.width / FogRingFrame::kSide;
  const float limit = p.length * .5f + 1;
  const float radius = 8 * scale;
  const Vec dx{640 * scale, 0, 0}, dy{0, -360 * scale, 0};
  auto color = p.color;
  // 原始 RGB 乘纹理，alpha 单独来自 density 和点的透明度。PV241 用黑色在白底上减密。
  auto draw = [&](weather_detail::FogSample point) {
    if (std::abs(point.x) > 8 + radius || std::abs(point.z) > 8 + radius)
      return;
    color[3] = Sat(p.density * point.opacity);
    batch.Quad({640 + 80 * point.x, 360 - 45 * point.z, 0}, dx, dy, color);
  };
  auto seed = [&](int i) {
    const auto& s = seeds[i];
    // 0x3DFEF0 的风速逐点逐轴叠加 ±0.5 世界单位/秒。固定种子只复现分布。
    return weather_detail::FogParticle{(s.uvw.x - .5f) * p.length,
                                       (s.uvw.z - .5f) * p.length,
                                       p.wind.x + (RandomUnit(i, 4) - .5f),
                                       p.wind.z + (RandomUnit(i, 5) - .5f)};
  };
  if (!contacts ||
      !contacts->Sample(start, seconds * 60, count, limit, skipped, seed, draw))
    for (int i = 0; i < count; ++i)
      draw(seed(i).At(0, seconds * 60, limit));
  frame.emitted = int(batch.vertices.size() / 4);
}

// MM 保留原先的地面精灵，在舞台 XZ 平面近似其覆盖范围，
// ptcl_size 是宽 512 像素的场中单个精灵的完整宽度。
void Mist(const Layer& p, float t, const View& view,
          const std::vector<Seed>& seeds, FxBatch& batch) {
  if (p.color[3] <= 0)
    return;
  auto wind = p.wind * (t / p.length);
  for (int i = 0; i < p.count; ++i) {
    auto s = seeds[i];
    Vec q = s.uvw + wind;
    float x = Fract(q.x) - .5f, z = Fract(q.z) - .5f;
    float edge = Sat((.25f - x * x - z * z) * 16);
    if (edge == 0)
      continue;
    float width = .5f * p.length * p.width / 512.f;
    Vec pos{x * p.length, .035f + .12f * s.uvw.y, z * p.length};
    float depth;
    if (!view.Visible(pos, 1.415f * width, depth) || depth <= 0)
      continue;
    auto color = p.color;
    color[3] *=
        edge * Sat(depth / (2 * width)) * Sat(p.bias + p.density * s.w) * .45f;
    batch.Quad(pos, {width, 0, 0}, {0, 0, -width}, color);
  }
}

// 星表按赤经排序，单位方向为 (sin赤经 cos赤纬, sin赤纬, cos赤经 cos赤纬)，颜色为线性 RGB。
struct Star {
  Vec direction;
  float size;
  std::array<float, 3> rgb;
};

// megastar2.bin 以四字节记录数开头，每星 32 字节，剔除非有限颜色和异常方向。
std::vector<Star> LoadCatalog(const Rom& rom) {
  auto bytes =
      ArchiveRead(rom.Local("star_catalog_megastar2.farc"), "megastar2.bin");
  object::Reader db{bytes};
  auto n = db.U(0);
  Check(n > 0 && n <= 500000 && bytes.size() == 4 + 32 * n,
        "Invalid star catalog");
  std::vector<Star> points;
  for (size_t i = 0; i < n; ++i) {
    auto at = 4 + i * 32;
    auto word = [&](size_t offset) {
      return std::bit_cast<float>(db.U(at + offset));
    };
    auto size = word(12);
    if (!std::isfinite(size) || size <= 0)
      continue;
    Star s{{word(0), word(4), word(8)}, size, {word(16), word(20), word(24)}};
    if (std::abs(rig::Length2(s.direction) - 1) < .01f &&
        std::all_of(s.rgb.begin(), s.rgb.end(),
                    [](float x) { return std::isfinite(x); }))
      points.push_back(s);
  }
  Check(!points.empty(), "Empty star catalog");
  return points;
}

struct Sky {
  Texture milky;
  std::array<Texture, 2> sprites;

  struct Modifier {
    float color_scale, size_scale, color_offset, size_offset, limit;
  };

  std::array<Modifier, 2> modifiers{};
  float latitude, yaw;
  double sidereal;

  // 读取银河纹理和两层星点，依据 UTC 和观测经度近似计算当地恒星时，角度统一转弧度。
  Sky(const Table& table, const std::string& stem, Images& images) {
    milky = images.Get(table.Text("milky_way_texture_name"), stem);
    for (int j = 0; j < 2; ++j) {
      sprites[j] = images.Get(
          j ? "F_DIVA_EFF00_HR_STAR_B" : "F_DIVA_EFF00_HR_STAR", stem, true);
      auto val = [&](int i) {
        auto value = table.Number("modifiers", j * 6 + i);
        Check(std::abs(value) < 1000, "Invalid star modifiers");
        return value;
      };
      Check(val(0) == j && val(5) > 0, "Invalid star layer");
      modifiers[j] = {val(1), val(2), val(3), val(4), val(5)};
    }
    // 先将溢出的月份折入年份，例如 PV622 的月份为 129。日期基准为 2000 年元旦正午。
    using namespace std::chrono;
    int y = int(table.Number("utc")), m = int(table.Number("utc", 1)),
        d = int(table.Number("utc", 2));
    Check(y >= 1600 && y <= 3000 && m > 0 && m < 1000 && d >= 1 && d <= 31,
          "Invalid star date");
    auto day0 =
        sys_days{year{y + (m - 1) / 12} / unsigned((m - 1) % 12 + 1) / 1};
    double hours = table.Number("utc", 3) + table.Number("utc", 4) / 60. +
                   table.Number("utc", 5) / 3600.;
    double days = (day0 - sys_days{year{2000} / 1 / 1}).count() + d - 1 +
                  (hours - 12.) / 24.;
    double angle = 280.46061837 + 360.98564736629 * days +
                   table.Number("observer_east_longitude_deg");
    sidereal = std::remainder(angle, 360.) * (kTau / 360.);
    latitude = table.Number("observer_north_latitude_deg") * (kTau / 360);
    yaw = table.Number("rotation_y_deg") * (kTau / 360);
  }

  // 天球跟随相机平移，按每恒星日 86164.09 秒转动。银河和星表共用赤道坐标到世界坐标的变换。
  void Draw(const std::vector<Star>& points, float elapsed, const View& view,
            FxFrame& frame) const {
    auto horizontal =
        rig::Mul(rig::RotY(yaw), rig::RotX(latitude - kTau * .25f));
    auto basis = rig::Mul(
        horizontal, rig::RotY(-float(sidereal + elapsed * kTau / 86164.09)));
    auto& cam = view.c;
    constexpr float radius = 4000;
    auto world = [&](Vec v) {
      return cam.eye + rig::TransformVector(basis, v) * radius;
    };
    auto& dome = frame.batches.emplace_back();
    dome.image = milky;
    dome.blend = FxBlend::kAdd;
    constexpr int slices = 48, rings = 24;
    dome.vertices.reserve((slices + 1) * (rings + 1));
    dome.indices.reserve(6 * slices * rings);
    for (int j = 0; j <= rings; ++j) {
      float v = float(j) / rings, dec = (.5f - v) * kTau * .5f;
      for (int i = 0; i <= slices; ++i) {
        float u = float(i) / slices, ra = kTau * u;
        Vec dir{std::sin(ra) * std::cos(dec), std::sin(dec),
                std::cos(ra) * std::cos(dec)};
        dome.vertices.push_back({world(dir), u, v});
        if (i == slices || j == rings)
          continue;
        auto a = std::uint32_t(j * (slices + 1) + i), b = a + slices + 1;
        dome.indices.insert(dome.indices.end(), {a, a + 1, b, b, a + 1, b + 1});
      }
    }
    for (int j = 0; j < 2; ++j) {
      auto& batch = frame.batches.emplace_back();
      batch.blend = FxBlend::kAdd;
      batch.image = sprites[j];
      auto m = modifiers[j];
      for (const auto& star : points) {
        float size =
            std::min(m.limit, star.size * m.size_scale + m.size_offset);
        if (size < .5f)
          continue;
        auto pos = world(star.direction);
        float half_width = size * view.y / 720.f;
        float depth;
        if (!view.Visible(pos, radius * half_width, depth) || depth <= 0)
          continue;
        FxColor color{0, 0, 0, 1};
        for (int k = 0; k < 3; ++k)
          color[k] =
              std::max(0.f, star.rgb[k] * m.color_scale + m.color_offset);
        float width = depth * half_width;
        batch.Quad(pos, cam.right * width, cam.up * width, color);
      }
      frame.emitted += int(batch.vertices.size() / 4);
      if (batch.vertices.empty())
        frame.batches.pop_back();
    }
  }
};

struct Preset {
  std::string stage;
  std::optional<Sky> sky;
  std::vector<Layer> layers;
  int missing{};
};
}  // namespace

struct Weather::Data {
  struct Cut {
    double time;
    const Preset* preset;
  };

  std::map<std::string, Preset> presets;
  std::vector<Cut> cuts;
  std::vector<Seed> near_seeds, far_seeds;
  std::vector<Star> stars;
  bool has_ring{};

  // 每种效果单独加载，某层资源损坏时保留其他层，并统计全曲共用种子数组所需的最大容量。
  void LoadPreset(const Rom& rom, const std::string& stem, Images& images,
                  Preset& p, int& near_count, int& far_count) {
    auto sky = rom.Local("stage_param/star_" + stem + ".txt");
    if (object::Regular(sky)) {
      try {
        if (stars.empty())
          stars = LoadCatalog(rom);
        p.sky.emplace(Table(sky), stem, images);
      } catch (const std::runtime_error&) {
        ++p.missing;
      }
    }
    for (auto k : {kMist, kRain, kSnow, kLeaf}) {
      auto path = rom.Local(std::string("stage_param/") + kKeys[k] + "_" +
                            stem + ".txt");
      if (!object::Regular(path))
        continue;
      try {
        auto& layer = p.layers.emplace_back(k, Table(path), stem, images);
        if (k == kMist)
          has_ring = true;
        if (k == kLeaf)
          layer.leaves = std::make_shared<History<LeafField>>();
        if (k == kSnow)
          layer.snow = std::make_shared<History<SnowField>>();
        if (k == kMist || k == kRain)
          near_count = std::max(near_count, layer.count);
        far_count = std::max(far_count, layer.far_count);
      } catch (const std::runtime_error&) {
        ++p.missing;
      }
    }
  }

  // 舞台切换时间供二分查找使用，允许负时间预滚和同帧多次切换，忽略逆序记录。
  Data(const Rom& rom, const Song& song, const ChartTimeline& timeline) {
    Images images(rom);
    int near_count = 0, far_count = 0;
    for (const auto& cue : timeline.fields) {
      if (!std::isfinite(cue.time) ||
          (!cuts.empty() && cue.time < cuts.back().time))
        continue;
      auto stage = stagefx::EffectStage(song, cue.index);
      if (!stage)
        continue;
      // 空预设同样占一个切换点，直接跳入二维场时也能终止上一场的雨雪。
      auto name = stagefx::PresetKey(*stage);
      auto [where, fresh] = presets.try_emplace(name);
      auto& p = where->second;
      if (fresh && !name.empty()) {
        p.stage = *stage;
        auto stem = name.substr(3);
        LoadPreset(rom, stem, images, p, near_count, far_count);
      }
      if (cuts.empty() || cuts.back().preset != &p)
        cuts.push_back({cue.time, &p});
    }
    near_seeds.reserve(near_count);
    far_seeds.reserve(far_count);
    for (int i = 0; i < near_count; ++i)
      near_seeds.emplace_back(i);
    for (int i = 0; i < far_count; ++i)
      far_seeds.emplace_back(i + 100000);
  }
};

Weather::Weather(const Rom& r, const Song& s, const ChartTimeline& t)
    : data_(std::make_shared<Data>(r, s, t)) {
}

Weather::Weather(const Rom& rom, const Song& song,
                 const ChartTimeline& timeline,
                 const std::map<int, std::string>& cast)
    : Weather(rom, song, timeline) {
  if (data_->has_ring)
    contacts_ =
        std::make_shared<weather_detail::FogTrack>(rom, song, timeline, cast);
}

void Weather::SetCast(const std::map<int, std::string>& cast) {
  if (contacts_)
    contacts_ = contacts_->Recast(cast);
}

void Weather::Sample(double seconds, const FxCamera& camera, FxFrame& frame,
                     FogRingFrame* ring) const {
  if (ring)
    ring->Clear();
  if (!std::isfinite(seconds))
    return;
  const auto& data = *data_;
  auto next = std::upper_bound(
      data.cuts.begin(), data.cuts.end(), seconds,
      [](double t, const Data::Cut& cut) { return t < cut.time; });
  if (next == data.cuts.begin())
    return;
  auto& cut = *std::prev(next);
  auto& p = *cut.preset;
  double elapsed = std::min(1.e6, seconds - cut.time);
  auto t = float(elapsed);
  frame.skipped += p.missing;
  if (p.layers.empty() && !p.sky && !p.missing)
    return;
  frame.label = p.stage;
  View view(camera);
  if (p.sky) {
    frame.label += "  星空";
    ++frame.active;
    p.sky->Draw(data.stars, t, view, frame);
  }
  for (const auto& layer : p.layers) {
    ++frame.active;
    frame.label += "  ";
    frame.label += kLabels[layer.kind];
    if (layer.kind == kMist && ring) {
      auto* track =
          camera.show_actors && camera.actors ? contacts_.get() : nullptr;
      FogPoints(layer, cut.time, elapsed, data.near_seeds, track, *ring,
                frame.skipped);
      continue;
    }
    auto& batch = frame.batches.emplace_back();
    batch.image = layer.image;
    if (layer.kind == kSnow)
      batch.vertices.reserve(4 * (layer.count + layer.far_count + 64));
    else
      batch.vertices.reserve(4 * std::min(16384, layer.count / 8 + 64));
    switch (layer.kind) {
      case kMist:
        Mist(layer, t, view, data.near_seeds, batch);
        break;
      case kRain:
        Rain(layer, t, view, data.near_seeds, batch);
        break;
      case kSnow:
        // 原雪花 RGB 接近单位白。在色调映射前按透明度加光，避免遮住 HDR 高亮形成暗斑。
        batch.blend = FxBlend::kAdd;
        layer.snow->Sample(layer, elapsed, [&](const SnowField& state) {
          state.Draw(layer, view, data.far_seeds, batch);
        });
        break;
      case kLeaf:
        layer.leaves->Sample(layer, elapsed, [&](const LeafField& state) {
          state.Draw(layer, view, batch);
        });
        break;
    }
    frame.emitted += int(batch.vertices.size() / 4);
    if (batch.vertices.empty())
      frame.batches.pop_back();
  }
}
}  // namespace anydiva
