#include "effects/water.h"

#include "animation/motion.h"
#include "effects/stage_fx_data.h"
#include "resources/dsc.h"

namespace anydiva {
namespace {
using rig::Vec;
using stagefx::Table;
// CPU 用 320×320 网格近似 ripple 着色器。原始谱面最长连续水面约 209 秒。
// 240 秒覆盖该时长，并限制异常时间戳触发的单次重算。超限保留原有两秒近似预热。
constexpr int kSide = 320, kFps = 60, kHistory = 2 * kFps,
              kMaxReplay = 240 * kFps;
constexpr int kMaxSnapshots = 24;
constexpr size_t kDropCapacity = 5000;

// emitter_list 最后一项是世界 XZ 的抖动宽度，与波高无关。
struct Source {
  float x, z, spread;
};

struct Preset {
  std::string label;
  int rain{}, missing{}, emission{};
  float low{}, high{}, ground{}, scale{}, x{}, z{}, attenuation{}, speed{},
      contact_size{}, source_size{};
  float size{}, decay{}, velocity{}, secondary{};
  FxColor color{};
  bool blink{}, immersed{};
  std::vector<Source> sources;
  stagefx::Texture splash;

  // ripple 参数中的水面为世界 Y，发射直径按网格像素计，固定发射源按 X、Z、抖动宽度读取。
  void Read(const Table& t) {
    rain = std::clamp(int(t.Number("rain_ripple_num")), 0, 128);
    low = std::clamp(t.Number("rain_ripple_min_value"), 0.f, 1.f);
    high = std::clamp(t.Number("rain_ripple_max_value"), low, 1.f);
    ground = t.Number("ground_y");
    x = t.Number("emit_pos_ofs_x");
    z = t.Number("emit_pos_ofs_z");
    attenuation = 1.f - std::clamp(t.Number("wake_attn"), .5f, 1.f);
    speed = std::clamp(t.Number("speed"), 0.f, 1.f);
    contact_size = std::clamp(t.Number("rob_emitter_size"), 1.f, 16.f);
    source_size = std::clamp(t.Number("emitter_size"), 0.f, 16.f);
    int count = std::clamp(int(t.Number("emitter_num")), 0, 64);
    for (int i = 0; i < count; ++i)
      sources.push_back({t.Number("emitter_list", 4 * i + 1),
                         t.Number("emitter_list", 4 * i + 2),
                         t.Number("emitter_list", 4 * i + 3)});
    scale = std::clamp(t.Number("emit_pos_scale"), .001f, 1.f);
  }

  // splash 是可选的二次飞溅参数。缺失时只保留基础波纹。
  void Spray(const Table& t, stagefx::Images& images, const std::string& stem) {
    size = std::clamp(t.Number("particle_size"), .1f, 64.f);
    emission = std::clamp(int(t.Number("emit_num")), 0, 2048);
    decay = std::clamp(t.Number("emission_ratio_attn"), 0.f, 1.f);
    velocity = std::clamp(t.Number("emission_velocity_scale"), 0.f, 1.f);
    secondary = std::clamp(t.Number("ripple_emission"), 0.f, 1.f);
    color = t.Rgba("color");
    blink = t.Number("blink") != 0;
    immersed = t.Number("in_water") != 0;
    splash = images.Get(t.Text("splash_tex_name"), stem, true);
  }
};

// 每滴水保存出生位置和速度。size 是 720p 参照下的像素直径，birth 是场内 60 Hz 帧号。
struct Drop {
  Vec pos, vel;
  float size;
  uint32_t seed;
  int birth;
  bool secondary;

  // 0x3ED378–0x3ED430 先用重力更新竖直速度，再累加位移。
  // 该闭式解在整帧等于半隐式欧拉积分，分数帧沿同一抛物线采样。
  Vec At(float t) const {
    return pos + vel * t - Vec{0, 4.9f * t * (t + 1.f / kFps), 0};
  }
};

// 0xBFC7E0 的顺序决定 16 个水波发射槽耗尽时谁优先。偏移和半径来自 0xC12B30 / 0xC12DC0，
// 以世界长度单位描述，乘角色变换时一并缩放。bone_data.bin 的 193 项骨名表与 201 个节点编号不同。
struct Contact {
  std::string_view bone;
  Vec local;
  float radius;
};

constexpr std::array<Contact, 18> kContactTable{
    {{"kl_kosi_etc_wj", {.020f, -.005f, 0}, .090f},
     {"j_mune_wj", {.170f, -.020f, .030f}, .090f},
     {"j_mune_wj", {.170f, -.020f, -.030f}, .090f},
     {"j_kao_wj", {.005f, 0, .080f}, .120f},
     {"j_kata_l_wj_cu", {.030f, 0, -.015f}, .055f},
     {"j_kata_r_wj_cu", {.030f, 0, .015f}, .055f},
     {"j_ude_l_wj", {.050f, 0, -.010f}, .050f},
     {"j_ude_r_wj", {.050f, 0, .010f}, .050f},
     {"kl_te_l_wj", {.080f, 0, 0}, .070f},
     {"kl_te_r_wj", {.080f, 0, 0}, .070f},
     {"j_momo_l_wj", {.040f, -.020f, .020f}, .130f},
     {"j_momo_r_wj", {.040f, -.020f, -.020f}, .130f},
     {"j_sune_l_wj", {.080f, 0, .020f}, .090f},
     {"j_sune_r_wj", {.080f, 0, -.020f}, .090f},
     {"kl_asi_l_wj_co", {.030f, -.020f, .010f}, .070f},
     {"kl_asi_r_wj_co", {.030f, -.020f, -.010f}, .070f},
     {"kl_toe_l_wj", {.020f, -.020f, .020f}, .035f},
     {"kl_toe_r_wj", {.020f, -.020f, -.020f}, .035f}}};
// 0xBFC830 的原始挂点 26、20、14、9、0 映射到上表的左右脚趾、左右手和腰。
constexpr std::array<size_t, 5> kSprayPoints{16, 17, 8, 9, 0};

struct Jet {
  Vec pos, velocity;
  float wet{};
  bool valid{};
};

using Jets = std::array<Jet, kSprayPoints.size()>;

// 缓存某个角色的一帧世界坐标及半径。每个挂点只做一次骨骼变换，波纹和飞溅共用。
struct Sphere {
  Vec center;
  float radius;
};

using Pose = std::array<Sphere, kContactTable.size()>;

struct Dancer {
  MotionPlayer player;
  std::array<Contact, kContactTable.size()> points = kContactTable;
  std::array<int, kContactTable.size()> nodes{};
  Jets jets{};

  // 只在阵容变动时解析骨名。第二套碰撞表仅左右胸部触点不同。
  explicit Dancer(const Rom& rom, const Song& song,
                  const ChartTimeline& timeline, int slot,
                  const std::string& outfit)
      : player(rom, song, timeline, slot, outfit.substr(0, 3)) {
    auto code = outfit.substr(0, 3);
    if (code == "LUK" || code == "KAI" || code == "MEI" || code == "SAK") {
      points[1] = {"j_mune_wj", {.165f, -.02f, .015f}, .105f};
      points[2] = {"j_mune_wj", {.165f, -.02f, -.015f}, .105f};
    }
    for (size_t i = 0; i < points.size(); ++i) {
      nodes[i] = player.Find(points[i].bone);
      if (nodes[i] < 0)
        throw std::runtime_error("Missing water contact bone");
    }
  }

  // 0x4DE6C0 按角色身高同时缩放中心和半径。独立采样历史 MOT，避免改动演出帧。
  // PV233 开场用地下约十米的姿态暂存角色。非水下模式中，所有球都完全沉没时按离场处理，
  // 避免登场时腰部带出旧挂点的水花。这项离场判断用于补偿不可见角色状态的差异。
  bool Sample(double seconds, const Preset& p, Pose& pose) {
    if (!player.Sample(seconds) || player.opacity <= 0)
      return false;
    float scale = rig::Length(rig::TransformVector(player.model, {1, 0, 0}));
    bool above = false;
    for (size_t i = 0; i < points.size(); ++i) {
      auto local = rig::TransformPoint(player.world[nodes[i]], points[i].local);
      auto& sphere = pose[i];
      sphere = {rig::TransformPoint(player.model, local),
                points[i].radius * scale};
      above |= sphere.center.y + sphere.radius >= p.ground;
    }
    return above || p.immersed;
  }
};

struct Random {
  uint32_t seed;

  // 每个固定步独立播种，取高 24 位生成 [0,1) 内的单精度值。
  float Next() {
    seed = 1664525u * seed + 1013904223u;
    return float(seed >> 8) / 16777216.f;
  }
};
}  // namespace

struct Water::Data {
  const Rom& rom;
  const Song& song;
  const ChartTimeline& timeline;

  struct Cut {
    double time;
    const Preset* preset;
  };

  std::map<std::string, Preset> presets;
  std::vector<Cut> cuts;
  std::vector<Dancer> dancers;
  std::vector<Drop> drops;
  std::vector<float> previous, current;
  const Cut* cut{};
  WaterSurface surface;

  // 两层波高是递推的完整状态，量化后的 RGBA 不能用于恢复。随机数由 step 独立播种。
  struct Snapshot {
    std::vector<float> previous, current;
    std::vector<Drop> drops;
    std::vector<Jets> jets;
    int contacts{};
  };

  std::map<int, Snapshot> snapshots;
  int stride = kHistory;
  int step = -1, errors{};
  bool actors{};

  // 同名舞台只读一次参数。无水面的舞台也保留切换点，以停止前一场的波纹。
  Data(const Rom& r, const Song& s, const ChartTimeline& tl)
      : rom(r), song(s), timeline(tl) {
    stagefx::Images images(r);
    for (auto cue : tl.fields) {
      if (!std::isfinite(cue.time) ||
          (!cuts.empty() && cue.time < cuts.back().time))
        continue;
      auto stage = stagefx::EffectStage(s, cue.index);
      if (!stage)
        continue;
      auto name = stagefx::PresetKey(*stage);
      auto [at, fresh] = presets.try_emplace(name);
      auto& p = at->second;
      if (fresh && !name.empty()) {
        auto stem = name.substr(3);
        auto path = r.Local("stage_param/ripple_" + stem + ".txt");
        if (object::Regular(path)) {
          p.label = *stage;
          try {
            p.Read(Table(path));
          } catch (const std::runtime_error&) {
            ++p.missing;
          }
          auto splash = r.Local("stage_param/splash_" + stem + ".txt");
          if (object::Regular(splash))
            try {
              p.Spray(Table(splash), images, stem);
            } catch (const std::runtime_error&) {
              ++p.missing;
            }
        }
      }
      if (cuts.empty() || cuts.back().preset != &p)
        cuts.push_back({cue.time, &p});
    }
  }

  // 快照仅对同一场次和阵容有效。离场后释放历史缓冲，保留可重复使用的当前双缓冲。
  void LeaveCut() {
    if (!cut)
      return;
    cut = nullptr;
    step = -1;
    snapshots.clear();
    drops.clear();
  }

  // step 为最后完成的场内帧。场次、阵容或可见性改变时，旧脚步不再适用于当前波场。
  void BeginCut(const Cut* next, bool visible) {
    LeaveCut();
    cut = next;
    actors = visible;
    // 每个快照的双缓冲占 800 KiB，按场次时长均分，最多保留 24 份。
    double end = cut == &cuts.back() ? timeline.end_time : std::next(cut)->time;
    double length = std::clamp(std::isfinite(end) ? end - cut->time : 0., 0.,
                               double(kMaxReplay) / kFps);
    stride = std::max(kHistory, int(std::ceil(length * kFps / kMaxSnapshots)));
    auto& p = *cut->preset;
    surface.scale = p.scale;
    surface.x = p.x;
    surface.z = p.z;
    auto& image = surface.map;
    image.width = image.height = kSide;
    image.rgba.resize(4 * kSide * kSide);
  }

  // 保存完整步末状态。速度用前一帧挂点位置求差，恢复时必须连同飞溅、接触数一起还原。
  void Remember() {
    if (step <= 0 || step % stride || step > kMaxReplay ||
        snapshots.size() >= kMaxSnapshots)
      return;
    auto [it, fresh] = snapshots.try_emplace(step);
    if (!fresh)
      return;
    auto& state = it->second;
    state.previous = previous;
    state.current = current;
    state.drops = drops;
    state.contacts = surface.contacts;
    state.jets.reserve(dancers.size());
    for (const auto& d : dancers)
      state.jets.push_back(d.jets);
  }

  // 从不晚于目标的最近状态继续。倒退时不得使用目标之后的挂点位置和飞溅。
  void Restore(int tick) {
    int limit = tick > kMaxReplay ? kHistory : kMaxReplay;
    auto it = snapshots.upper_bound(tick);
    if (it != snapshots.begin()) {
      --it;
      if (tick >= step && step >= it->first && tick - step <= limit)
        return;
      if (tick - it->first <= limit) {
        step = it->first;
        const auto& state = it->second;
        previous = state.previous;
        current = state.current;
        drops = state.drops;
        surface.contacts = state.contacts;
        for (size_t i = 0; i < dancers.size(); ++i)
          dancers[i].jets = state.jets[i];
        return;
      }
    }
    if (step >= 0 && tick >= step && tick - step <= limit)
      return;
    step = tick <= kMaxReplay ? -1 : tick - kHistory;
    previous.assign(kSide * kSide, 0);
    current.assign(kSide * kSide, 0);
    drops.clear();
    for (auto& d : dancers)
      d.jets = {};
  }

  // 二次飞溅仍近似为平滑圆形脉冲。留出一圈固定边界供后续四邻域差分读取。
  void Stamp(float x, float y, float radius, float strength) {
    if (!(x > 0 && x < kSide && y > 0 && y < kSide && std::isfinite(strength)))
      return;
    int r = int(std::ceil(radius));
    for (int v = std::max(1, int(y) - r); v <= std::min(kSide - 2, int(y) + r);
         ++v)
      for (int u = std::max(1, int(x) - r);
           u <= std::min(kSide - 2, int(x) + r); ++u) {
        float dx = u - x, dy = v - y;
        float weight = 1 - (dx * dx + dy * dy) / (radius * radius);
        if (weight <= 0)
          continue;
        float& h = current[v * kSide + u];
        h = std::clamp(h + strength * weight * weight, -1.f, 1.f);
      }
  }

  // 世界 XZ 转网格列和行，须与 lighting.sh 中 s_ripple 的采样坐标一致。
  void Wake(Vec pos, float radius, float strength) {
    const auto& p = *cut->preset;
    Stamp(((pos.x - p.x) * p.scale + 1) * kSide * .5f,
          ((pos.z - p.z) * p.scale + 1) * kSide * .5f, radius, strength);
  }

  // 0x3EE5B2–0x3EE6ED 用浸水余量和速度平方算发射数。emit_num 表示每步强度，
  // 与 0x3ED27E 分配的 5000 个水滴槽位分开。速度按世界单位/秒计。
  void Spray(const Jet& before, const Jet& now, float speed, const Preset& p,
             Random& rng) {
    if (!p.splash || !before.valid || speed < 1.f || !(now.wet > 0))
      return;
    float ratio = std::min(.05f * speed, 1.f);
    int count = int(p.emission * ratio * ratio * now.wet);
    for (int i = 0; i < count && drops.size() < kDropCapacity; ++i) {
      // 保留挂点前后帧的插值关系。原版的共享随机表用逐步种子近似，便于跳转复现。
      float u = rng.Next();
      Vec dir{2 * rng.Next() - 1, 2 * rng.Next() - 1, 2 * rng.Next() - 1};
      Vec center = rig::Lerp(before.pos, now.pos, u);
      Vec v =
          rig::Lerp(before.velocity, now.velocity, u) * p.velocity + dir * .65f;
      float r = rng.Next();
      float size = std::max(1.f, r * r * p.size);
      bool lift = p.immersed && center.y < .3f;
      if (lift) {
        v.y += .8f;
        size += 2;
      }
      drops.push_back({center + dir * .05f, v, size, rng.seed, step, !lift});
    }
  }

  // 0x3EE595 过滤超过 100 单位/秒的位移。切镜跳变后以当前位置重新起算，不带入异常速度。
  void UpdateJet(Jet& jet, Vec pos, const Preset& p, Random& rng) {
    auto before = jet;
    Vec velocity = before.valid ? (pos - before.pos) * kFps : Vec{};
    float speed = rig::Length(velocity);
    if (!(speed <= 100.f)) {
      jet = {pos, {}, 0, true};
      return;
    }
    float wet = pos.y < .3f ? 1.f : std::max(0.f, before.wet - p.decay / kFps);
    jet = {pos, velocity, wet, true};
    Spray(before, jet, speed, p, rng);
  }

  // 0x3E8FBE–0x3E90A1。ROM 八位水面按球底与 ground_y 的高度差判断接触。
  // 用 lighting.sh 的世界 XZ 原点换算到纹理。浮点水面专用的速度尾迹未在舞台表中出现。
  void ContactWaves(const Pose& pose, const Preset& p, Random& rng,
                    int& remaining) {
    for (size_t i = 0; i < pose.size(); ++i) {
      auto [pos, radius] = pose[i];
      if (!(pos.y - p.ground < radius))
        continue;
      // ImGui 的足底统计仍单独计左右脚趾，不受每步最多 16 个发射槽的限制。
      if (i == kSprayPoints[0] || i == kSprayPoints[1])
        ++surface.contacts;
      if (!remaining)
        continue;
      --remaining;
      float x = pos.x + (rng.Next() - .5f) * .02f;
      float z = pos.z + (rng.Next() - .5f) * .02f;
      Emitter(((x - p.x) * p.scale + 1) * kSide * .5f,
              ((z - p.z) * p.scale + 1) * kSide * .5f,
              int(std::round(p.contact_size)), 0);
    }
  }

  // 每步先计算接触球，再驱动带记忆的喷溅。丢失有效姿态时清空速度和湿度，避免隔空连线。
  void SampleActors(const Preset& p, Random& rng) {
    surface.contacts = 0;
    if (!actors || !(p.ground > -1000.f))
      return;
    Random spray_random{uint32_t(step) * 0x9e3779b9u + 0x51ed270bu};
    int remaining = 16;
    for (auto& d : dancers) {
      Pose pose;
      if (!d.Sample(cut->time + step / double(kFps), p, pose)) {
        d.jets = {};
        continue;
      }
      ContactWaves(pose, p, rng, remaining);
      if (!p.splash)
        continue;
      for (size_t i = 0; i < d.jets.size(); ++i)
        UpdateJet(d.jets[i], pose[kSprayPoints[i]].center, p, spray_random);
    }
  }

  // 0x3EDF75 采用世界 Y=0 作为水滴的退场线，和水纹接触的 ground_y 无关。寿命最多 100 帧。
  void SettleDrops(const Preset& p) {
    std::erase_if(drops, [&](const Drop& d) {
      int age = step - d.birth;
      Vec pos = d.At(float(age) / kFps);
      if (pos.y >= 0)
        return age >= 100;
      if (d.secondary && p.secondary > 0)
        Wake(pos, 1.2f, p.secondary);
      return true;
    });
  }

  // 参考 ripple.frag 的四邻域阻尼波方程。用 speed² 混合中心差分，近似小于一格的传播速度。
  // 源、目标为两块独立数组，单次遍历只读源场。
  // 连续处理整行以便编译器向量化，所有采样都落在网格内，末尾恢复两列静水边界。
  static void PropagateRows(const float* __restrict src, float* __restrict dst,
                            float speed, float attenuation) {
    for (int i = kSide; i < kSide * (kSide - 1); ++i) {
      float sum = src[i - 1] + src[i + 1] + src[i - kSide] + src[i + kSide];
      float center = 4 * src[i];
      dst[i] = std::clamp(
          (center + (sum - center) * speed * speed - 2 * dst[i]) * attenuation,
          -1.f, 1.f);
    }
    for (int y = 1; y < kSide - 1; ++y) {
      dst[y * kSide] = dst[(y + 1) * kSide - 1] = 0;
    }
  }

  // ripple_emit_vs/ps 把八位发射值写入正方形。按整像素边长覆盖，只改波高，不写边界。
  void Emitter(float x, float z, int size, int value) {
    if (size <= 0 ||
        !(x >= -size && x <= kSide + size && z >= -size && z <= kSide + size))
      return;
    int left = int(std::round(x - size * .5f)),
        top = int(std::round(z - size * .5f));
    float height = 2.f * value / 255.f - 1.f;
    for (int v = std::max(1, top); v < std::min(kSide - 1, top + size); ++v)
      for (int u = std::max(1, left); u < std::min(kSide - 1, left + size); ++u)
        current[v * kSide + u] = height;
  }

  // 0x3E91AF–0x3E92C7 用 127 减去雨滴强度，写入低于静水的波高。
  // 0x3E9300–0x3E938E 将固定源第三分量分别用于 XZ 随机抖动，波高随机取两极。
  void EmitSources(const Preset& p, Random& rng) {
    int size = int(std::round(p.source_size));
    int low = int(p.low * 127),
        range = std::max(1, int(p.high * 127 - p.low * 127));
    for (int i = 0; i < p.rain; ++i) {
      float x = int(rng.Next() * 1000) * (.001f * kSide);
      float z = int(rng.Next() * 1000) * (.001f * kSide);
      Emitter(x, z, size, 127 - low - int(rng.Next() * range));
    }
    for (auto [x, z, spread] : p.sources) {
      x += (rng.Next() - .5f) * spread;
      z += (rng.Next() - .5f) * spread;
      Emitter((x * p.scale + 1) * kSide * .5f, (z * p.scale + 1) * kSide * .5f,
              size, rng.Next() < .5f ? 255 : 0);
    }
  }

  // 一步为 1/60 秒。雨滴、固定源和角色触水依次写入，水花使用独立的随机序列。
  void Advance(const Preset& p) {
    ++step;
    Random rng{uint32_t(step) * 0x9e3779b9u + 12345};
    EmitSources(p, rng);
    SampleActors(p, rng);
    SettleDrops(p);
    PropagateRows(current.data(), previous.data(), p.speed, p.attenuation);
    previous.swap(current);
  }

  // 按 ripple_vs/ps 同时输出源场偏移和新波高。交换后 previous 保存本帧施加脉冲后的源场。
  void Encode() {
    auto& tex = surface.map;
    auto pack = [](float x) {
      return uint8_t(std::clamp(128.f + 63.5f * x, 0.f, 255.f) + .49f);
    };
    for (int i = 0; i < kSide * kSide; ++i) {
      auto* pixel = tex.rgba.data() + 4 * i;
      bool inside =
          i >= kSide && i < kSide * (kSide - 1) && i % kSide && (i + 1) % kSide;
      // 原着色器的两项差分为左减右、右减上。第二项也取右邻点。
      pixel[0] = inside ? pack(previous[i - 1] - previous[i + 1]) : 128;
      pixel[1] = inside ? pack(previous[i + 1] - previous[i - kSide]) : 128;
      pixel[2] = pack(2 * current[i]);
      pixel[3] = 255;
    }
    ++tex.revision;
  }

  // 0x3EDF55–0x3EDF6C 按每帧随机数的四次方调制闪光。每个水滴与帧号共同确定种子，
  // 移动镜头、重复采样或倒退均不改变闪光相位。
  float Blink(const Drop& drop) const {
    Random rng{drop.seed ^ (uint32_t(step) * 0x9e3779b9u)};
    float r = rng.Next();
    float ratio = std::min(1.f, 9.f / drop.size);
    return r * r * r * r * (1.3f - ratio * ratio);
  }

  // 0x3ED95B–0x3ED999 写入 water_particle_vs 的尺寸限制和距离衰减。
  // 四边形半径由 720p 屏幕直径换回世界单位，颜色与尺寸共用相同的深度因子。
  void DrawDrops(double time, const Preset& p, const FxCamera& camera,
                 FxFrame& frame) const {
    if (drops.empty())
      return;
    auto& b = frame.batches.emplace_back();
    b.blend = FxBlend::kAdd;
    b.image = p.splash;
    b.vertices.reserve(drops.size() * 4);
    float pixel = std::tan(std::clamp(camera.fov, .01f, 3.f) * .5f) / 720.f;
    for (const auto& drop : drops) {
      float t = float(time - drop.birth / double(kFps));
      Vec pos = drop.At(t);
      if (pos.y < 0)
        continue;
      float depth = Dot(pos - camera.eye, camera.forward);
      if (!(depth > .005f))
        continue;
      float atten = 1.f / std::sqrt(.7f + .4f * depth);
      float radius = depth * pixel * std::clamp(drop.size * atten, 1.f, 60.f);
      FxColor c = p.color;
      for (auto& component : c)
        component *= atten;
      if (p.blink)
        c[3] *= Blink(drop);
      b.Quad(pos, camera.right * radius, camera.up * radius, c, 0, 1, 1, 0);
      ++frame.emitted;
    }
    if (b.vertices.empty())
      frame.batches.pop_back();
  }
};

Water::Water(const Rom& r, const Song& s, const ChartTimeline& tl,
             const std::map<int, std::string>& cast)
    : data_(std::make_unique<Data>(r, s, tl)) {
  SetCast(cast);
}

Water::~Water() = default;

void Water::SetCast(const std::map<int, std::string>& cast) {
  auto& d = *data_;
  d.LeaveCut();
  d.errors = 0;
  d.dancers.clear();
  if (std::none_of(d.presets.begin(), d.presets.end(), [](auto& it) {
        return it.second.scale > 0 && it.second.ground > -1000;
      }))
    return;
  for (auto& [slot, code] : cast)
    try {
      d.dancers.emplace_back(d.rom, d.song, d.timeline, slot, code);
    } catch (const std::runtime_error&) {
      ++d.errors;
    }
}

const WaterSurface* Water::Sample(double seconds, const FxCamera& camera,
                                  FxFrame& frame) {
  auto& d = *data_;
  if (!std::isfinite(seconds))
    return nullptr;
  auto next = std::upper_bound(
      d.cuts.begin(), d.cuts.end(), seconds,
      [](double t, const Data::Cut& cut) { return t < cut.time; });
  if (next == d.cuts.begin()) {
    d.LeaveCut();
    return nullptr;
  }
  auto* cut = &*std::prev(next);
  const auto& p = *cut->preset;
  frame.skipped = p.missing;
  if (!p.scale) {
    d.LeaveCut();
    return nullptr;
  }
  frame.label = p.label;
  frame.active = 1;
  frame.skipped += d.errors;
  double time = std::min(1e6, seconds - cut->time);
  int tick = int(std::floor(time * kFps + 1e-6));
  bool actors = camera.show_actors && camera.actors;
  if (cut != d.cut || d.actors != actors)
    d.BeginCut(cut, actors);
  // 暂停时沿用纹理。相邻帧只前进一步，不查快照。飞溅仍随相机重新投影。
  if (tick != d.step) {
    if (d.step < 0 || tick < d.step || tick - d.step > 1)
      d.Restore(tick);
    while (d.step < tick) {
      d.Advance(p);
      if (tick <= kMaxReplay)
        d.Remember();
    }
    d.Encode();
  }
  d.DrawDrops(time, p, camera, frame);
  return &d.surface;
}
}  // namespace anydiva
