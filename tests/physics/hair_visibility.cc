// 离线复核实时发束的相邻帧位移、出盒下界和网格遮挡风险。只读生产接口，既不开窗也不播放音频。
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "actors/actor_rig.h"
#include "actors/assets.h"
#include "actors/model.h"
#include "debug/rig_debug.h"
#include "physics/wind.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/scene.h"

namespace {
using namespace anydiva;
using namespace anydiva::rig;
namespace fs = std::filesystem;

struct Shot {
  Vec eye, target;
  float fov;
};

// 跟随 Renderer::scene 的逆序查镜与冻结规则。没有原始镜头时不假设默认相机能看到角色。
std::optional<Shot> ShotAt(const CameraTrack& cameras,
                           const ChartTimeline& timeline, double seconds) {
  double sample = seconds;
  for (auto it = timeline.cameras.rbegin(); it != timeline.cameras.rend();
       ++it) {
    if (it->time > seconds)
      continue;
    if (timeline.UsesEdit(seconds, &*it))
      break;
    auto cut = cameras.Sample(timeline, *it, sample);
    sample = it->time;
    if (!cut || !(cut->fov > .01f && cut->fov < 3.1f))
      continue;
    const auto& a = cut->eye;
    const auto& b = cut->target;
    Vec eye{a[0], a[1], a[2]}, target{b[0], b[1], b[2]};
    if (Length2(target - eye) < 1.e-6f)
      continue;
    float near_plane = .05f, fov = cut->fov;
    timeline.ApplyLens(seconds, near_plane, fov);
    return Shot{eye, target, fov};
  }
  if (auto c = timeline.CameraAt(seconds))
    return Shot{{c->eye.x, c->eye.y, c->eye.z},
                {c->target.x, c->target.y, c->target.z},
                c->fov};
  return {};
}

struct Triangle {
  Vec a, ab, ac;
  int category;

  // 双面 Möller–Trumbore 测相机到眼球顶点的开线段，排除近平行、眼后方及终点的相交。
  bool Intersects(Vec origin, Vec ray) const {
    const Vec p = Cross(ray, ac);
    const float det = Dot(ab, p);
    if (std::abs(det) < 1.e-10f)
      return false;
    const Vec delta = origin - a;
    const float u = Dot(delta, p) / det;
    if (u < 0 || u > 1)
      return false;
    const Vec q = Cross(delta, ab);
    const float v = Dot(ray, q) / det;
    if (v < 0 || u + v > 1)
      return false;
    const float t = Dot(ac, q) / det;
    return t > 0 && t < .999999f;
  }
};

// 包住全部射线的定向包围盒。在同一平面外的三顶点可整面剔除，保留横穿盒子的三角形。
struct RayBounds {
  std::array<Vec, 3> axes;
  std::array<float, 3> lo{}, hi{};

  // 相机为原点，坐标轴随视角旋转。加小余量避免在边界误剔除。
  RayBounds(Vec direction, const std::vector<Vec>& rays) {
    const Vec side = Unit(Cross(
        direction, std::abs(direction.y) < .95f ? Vec{0, 1, 0} : Vec{1, 0, 0}));
    axes = {side, Cross(direction, side), direction};
    for (auto ray : rays)
      for (int i = 0; i < 3; ++i) {
        const float d = Dot(ray, axes[i]);
        lo[i] = std::min(lo[i], d - 1.e-5f);
        hi[i] = std::max(hi[i], d + 1.e-5f);
      }
  }

  // 每轴两位分别表示低端与高端，三顶点按位与非零时才可排除。
  unsigned Outside(Vec delta) const {
    unsigned mask = 0;
    for (int i = 0; i < 3; ++i) {
      const float d = Dot(delta, axes[i]);
      if (d < lo[i])
        mask |= 1u << (2 * i);
      if (d > hi[i])
        mask |= 2u << (2 * i);
    }
    return mask;
  }
};

// Part::Apply 已把顶点写成世界坐标，不再重复乘角色矩阵。
Vec PositionOf(const SceneVertex& v) {
  return {v.x, v.y, v.z};
}

struct Sight {
  bool facing{};
  float face_cos{}, distance{}, axis_cos{};
  int rays{}, tail{}, bangs{}, other{}, any{};
  int tail_batches{}, bang_batches{}, other_batches{};
};

// 单人可见时，从镜头向眼球蒙皮顶点投线段。每个顶点在每类最多计一次，不估计屏幕像素。
Sight Trace(const StageScene& scene, Vec head, Vec face_end, const Shot& shot) {
  const Vec forward = Unit(face_end - head);
  const Vec view = Unit(shot.eye - head);
  Sight result;
  result.distance = Length(shot.eye - head);
  result.face_cos = Dot(forward, view);
  result.axis_cos = Dot(Unit(shot.target - shot.eye), -view);
  result.facing = result.face_cos > 0 && result.axis_cos > std::cos(shot.fov);
  std::vector<Vec> rays;
  for (const auto& batch : scene.batches) {
    if (batch.transforms.empty() || batch.vertices.empty() ||
        batch.material.shader != "EYEBALL")
      continue;
    Vec center{};
    for (const auto& v : batch.vertices)
      center += PositionOf(v);
    center /= float(batch.vertices.size());
    if (Length2(center - head) > .25f * .25f)
      continue;
    for (const auto& v : batch.vertices)
      rays.push_back(PositionOf(v) - shot.eye);
  }
  if (rays.empty())
    return result;
  const RayBounds bounds(view, rays);
  std::vector<Triangle> triangles;
  std::vector<unsigned> masks;
  for (const auto& b : scene.batches) {
    if (b.transforms.empty() || b.transparent || b.material.shader != "HAIR" ||
        b.name.find("_atam_") == std::string::npos)
      continue;
    const auto contains = [&](std::string_view pattern) {
      return b.material.name.find(pattern) != std::string::npos ||
             b.name.find(pattern) != std::string::npos;
    };
    const int category = contains("tail") ? 1 : contains("front") ? 2 : 4;
    result.tail_batches += category == 1;
    result.bang_batches += category == 2;
    result.other_batches += category == 4;
    masks.clear();
    for (const auto& v : b.vertices)
      masks.push_back(bounds.Outside(PositionOf(v) - shot.eye));
    for (std::size_t i = 0; i + 2 < b.indices.size(); i += 3) {
      const auto ia = b.indices[i], ib = b.indices[i + 1],
                 ic = b.indices[i + 2];
      if (masks.at(ia) & masks.at(ib) & masks.at(ic))
        continue;
      const Vec a = PositionOf(b.vertices[ia]);
      triangles.push_back({a, PositionOf(b.vertices[ib]) - a,
                           PositionOf(b.vertices[ic]) - a, category});
    }
  }
  for (const Vec ray : rays) {
    int hits = 0;
    for (const auto& tri : triangles)
      if (!(hits & tri.category) && tri.Intersects(shot.eye, ray))
        hits |= tri.category;
    ++result.rays;
    result.tail += (hits & 1) != 0;
    result.bangs += (hits & 2) != 0;
    result.other += (hits & 4) != 0;
    result.any += hits != 0;
  }
  return result;
}

using Box = PhysicsReport::Shape;

// ROM 的 BOX 5 采用最小角 a 和三轴尺寸 b。求球心到盒的带符号距离，盒内取最近面，
// 盒外按棱、角的真实欧氏距离计算。只使用发节半径，不能把 BOX 记录的半径再加一次。
float RequiredMove(const Box& box, Vec center, float radius) {
  const Vec d = center - box.a;
  const Vec gap{std::max(-d.x, d.x - box.b.x), std::max(-d.y, d.y - box.b.y),
                std::max(-d.z, d.z - box.b.z)};
  const Vec outside{std::max(0.f, gap.x), std::max(0.f, gap.y),
                    std::max(0.f, gap.z)};
  const float inside = std::min(0.f, std::max({gap.x, gap.y, gap.z}));
  return std::max(0.f, radius - Length(outside) - inside);
}

struct Bound {
  int index{-1};
  float meters{};
};

// 可能同时接触多盒。取独立出盒距离最大值作为必需移动的下界，不能把它们简单相加。
Bound Strongest(const std::vector<Box>& boxes, Vec center, float radius) {
  Bound worst;
  for (std::size_t i = 0; i < boxes.size(); ++i) {
    const float d = RequiredMove(boxes[i], center, radius);
    if (d > worst.meters)
      worst = {int(i), d};
  }
  return worst;
}

// 同步比较第一个槽的生产蒙皮和单独采样的 ActorRig。检查名称和次序，防止把不同发束相减。
std::vector<Box> Validate(const PhysicsReport& physics, const HairReport& hair,
                          int tick) {
  if (hair.tick != tick || physics.tick != tick)
    throw std::runtime_error("Unexpected physics tick");
  std::size_t index = 0;
  for (const auto& strand : physics.strands) {
    if (!strand.hair || strand.recorded)
      continue;
    for (int i = 0; i < strand.count; ++i) {
      const auto& n = hair.links.at(index++);
      const auto end = physics.links.at(strand.start + i).b;
      if (n.strand != strand.name || n.index != i || n.count != strand.count ||
          !(Length2(end - n.end) <= 1.e-10f))
        throw std::runtime_error("ActorRig and Actors disagree at tick " +
                                 std::to_string(tick));
    }
  }
  if (index != hair.links.size())
    throw std::runtime_error("Inconsistent hair reports");
  std::vector<Box> boxes;
  for (const auto& b : physics.bodies)
    if (b.stage && b.type == 5)
      boxes.push_back(b);
  return boxes;
}

// 写出世界坐标，单位米。列名带 mm 的距离量统一在落表时转换。
void VectorCols(std::ostream& out, Vec v) {
  out << ',' << v.x << ',' << v.y << ',' << v.z;
}

struct Csv {
  std::ofstream frames, tips, box_nodes;

  // tips 只写可连续比较的链。before_box 序号从零起，-1 表示没有盒体需要修正。
  explicit Csv(const fs::path& folder)
      : frames(folder / "frames.csv"),
        tips(folder / "tips.csv"),
        box_nodes(folder / "box_nodes.csv") {
    for (auto* f : {&frames, &tips, &box_nodes}) {
      f->exceptions(std::ios::failbit | std::ios::badbit);
      *f << std::setprecision(9);
    }
    frames
        << "pv,tick60,seconds,remapped,visible_slots,stage_boxes,tip_pairs,local_mm,world_mm,carried_mm,"
           "before_box_mm,after_box_mm,facing,face_cos,distance_m,axis_cos,rays,tail,bangs,other,any,"
           "tail_batches,bang_batches,other_batches\n";
    for (auto* f : {&tips, &box_nodes})
      *f << "pv,tick60,strand,node,remapped,radius_m,local_mm,world_mm,carried_mm,before_box_mm,after_box_mm,"
            "before_box,after_box,box_x,box_y,box_z,size_x,size_y,size_z,carried_x,carried_y,carried_z,"
            "end_x,end_y,end_z,body_mm,stage_mm,speed_mm_per_step\n";
  }
};

struct Peaks {
  int count{};
  float local{}, world{}, carried{}, before{}, after{};
};

// 保存前一固定步每节的实际端点，名称的有效期与未换装的 ActorRig 相同。
struct History {
  struct Endpoint {
    std::string_view name;
    int node;
    Vec world, local;
  };

  int tick{-2};
  std::vector<Endpoint> previous;

  // carried 为保持头部局部坐标不变的预测位置。它可以度量换位瞬间的几何冲突，
  // 连续运动时仅是对照，不能当成求解器施力或碰撞前的内部状态。
  Peaks Measure(int pv, const HairReport& hair, const Mat& head,
                const std::vector<Box>& boxes, Csv* csv) {
    const auto local = Inverse(head);
    std::vector<Endpoint> next;
    Peaks peaks;
    for (const auto& n : hair.links) {
      const bool is_tip = n.index + 1 == n.count;
      const auto i = next.size();
      const Vec tip = TransformPoint(local, n.end);
      next.push_back({n.strand, n.index, n.end, tip});
      if (!csv || hair.tick != tick + 1 || i >= previous.size())
        continue;
      const auto& old = previous[i];
      if (old.name != n.strand || old.node != n.index)
        continue;
      const Vec carried = TransformPoint(head, old.local);
      const float relative = Length(tip - old.local);
      const float total = Length(n.end - old.world);
      const float travel = Length(n.end - carried);
      const Bound before = Strongest(boxes, carried, n.radius),
                  after = Strongest(boxes, n.end, n.radius);
      // 带符号距离是 1-Lipschitz 函数。实际移动加剩余穿入不能小于所需距离。
      if (!std::isfinite(relative + total + travel + before.meters +
                         after.meters + n.radius) ||
          before.meters > travel + after.meters + .00001f)
        throw std::runtime_error("Inconsistent box bound at tick " +
                                 std::to_string(hair.tick));
      if (is_tip) {
        ++peaks.count;
        peaks.local = std::max(peaks.local, relative);
        peaks.world = std::max(peaks.world, total);
        peaks.carried = std::max(peaks.carried, travel);
        peaks.before = std::max(peaks.before, before.meters);
        peaks.after = std::max(peaks.after, after.meters);
      } else if (std::max(before.meters, after.meters) <= .001f)
        continue;
      // 非末节只导出超过 1 mm 的盒接触，防止中段穿入被正常末梢掩盖。
      auto& out = is_tip ? csv->tips : csv->box_nodes;
      out << pv << ',' << hair.tick << ',' << std::quoted(n.strand, '"', '"')
          << ',' << n.index << ',' << hair.remapped << ',' << n.radius << ','
          << relative * 1000 << ',' << total * 1000 << ',' << travel * 1000
          << ',' << before.meters * 1000 << ',' << after.meters * 1000 << ','
          << before.index << ',' << after.index;
      const int reference = before.index >= 0 ? before.index : after.index;
      if (reference >= 0) {
        const auto& b = boxes[reference];
        VectorCols(out, b.a);
        VectorCols(out, b.b);
      } else
        out << ",,,,,,";
      VectorCols(out, carried);
      VectorCols(out, n.end);
      out << ',' << n.body * 1000 << ',' << n.stage * 1000 << ','
          << n.speed * 1000 << '\n';
    }
    previous.swap(next);
    tick = hair.tick;
    return peaks;
  }
};

// 让用户给出的帧与自动记录的帧使用同一十进制编号，拒绝负数、溢出和尾随字符。
int Number(std::string_view text) {
  int n{};
  const auto [p, ec] =
      std::from_chars(text.data(), text.data() + text.size(), n);
  if (ec != std::errc{} || p != text.data() + text.size() || n < 0)
    throw std::runtime_error("Invalid integer: " + std::string(text));
  return n;
}

// 将指定的闭区间去重排序。未指定范围时重放整曲，不跨越时间轴尾部。
std::vector<bool> Selection(double duration, int argc, char** argv) {
  if (!std::isfinite(duration) || duration <= 0 || duration > 3600)
    throw std::runtime_error("Invalid chart duration");
  const int last = int(std::ceil(duration * 60.));
  std::vector<bool> ticks(last + 1, argc == 4);
  for (int i = 4; i < argc; ++i) {
    std::string_view arg(argv[i]);
    const auto pos = arg.find('-');
    const int a = Number(arg.substr(0, pos));
    const int b = pos == arg.npos ? a : Number(arg.substr(pos + 1));
    if (a > b || b > last)
      throw std::runtime_error("Invalid frame range: " + std::string(arg));
    std::fill(ticks.begin() + a, ticks.begin() + b + 1, true);
  }
  return ticks;
}

// 单独的物理路径提供原始节点半径和载体状态，构造后可释放其网格。实际射线始终使用 Actors 的蒙皮。
ActorRig LoadRig(const Rom& rom, const Song& song,
                 const ChartTimeline& timeline, const WindTrack& wind,
                 const std::string& outfit) {
  StageScene unused;
  ModelLoader loader(rom, unused);
  std::vector<Part> parts;
  return ActorRig(0, outfit, loader, parts, rom, song, timeline, wind);
}

// 各列独立取峰值。没有有效相邻帧或没有可用镜头时留空，避免将未知量当成零。
void WriteFrame(std::ostream& out, int pv, const HairReport& hair,
                unsigned mask, std::size_t boxes, const Peaks& peaks,
                const std::optional<Sight>& sight) {
  out << pv << ',' << hair.tick << ',' << hair.tick / 60. << ','
      << hair.remapped << ',' << mask << ',' << boxes << ',' << peaks.count;
  if (peaks.count)
    out << ',' << peaks.local * 1000 << ',' << peaks.world * 1000 << ','
        << peaks.carried * 1000 << ',' << peaks.before * 1000 << ','
        << peaks.after * 1000;
  else
    out << ",,,,,";
  if (sight)
    out << ',' << sight->facing << ',' << sight->face_cos << ','
        << sight->distance << ',' << sight->axis_cos << ',' << sight->rays
        << ',' << sight->tail << ',' << sight->bangs << ',' << sight->other
        << ',' << sight->any << ',' << sight->tail_batches << ','
        << sight->bang_batches << ',' << sight->other_batches;
  else
    out << ",,,,,,,,,,,,";
  out << '\n';
}

// 每个区间多采一帧用来比较首帧。遮挡或缺少姿态时不跨间隔比较位移，多个角色可见时不混用眼球。
void Run(const Rom& rom, int pv, int argc, char** argv) {
  const auto* source = rom.Find(pv);
  if (!source || !source->Choose())
    throw std::runtime_error("Missing chart for PV " + std::to_string(pv));
  const auto& chart = *source->Choose();
  const auto song = source->ForChart(chart);
  const auto timeline = ChartTimeline::Load(chart.path);
  const auto ticks = Selection(timeline.end_time, argc, argv);
  const auto cameras = CameraTrack::Load(rom.root, song);
  const auto outfit = ResolveCast(song, LoadWardrobe({}, rom.root), "").at(0);
  WindTrack wind(rom, song, timeline);
  auto actor = LoadRig(rom, song, timeline, wind, outfit);
  Actors actors(rom, song, timeline, "");
  fs::create_directories(argv[2]);
  Csv csv(argv[2]);
  History history;
  RigFrame frame;
  HairReport hair;
  int rows = 0, pairs = 0, tested = 0;
  for (int k = 0; k < int(ticks.size()); ++k) {
    if (!ticks[k] && (k + 1 == int(ticks.size()) || !ticks[k + 1]))
      continue;
    const double t = k / 60.;
    actors.Sample(t);
    const bool valid = actor.Sample(t);
    const unsigned mask = actors.VisibleSlots();
    if (!(mask & 1))
      continue;
    if (!valid || !actors.Inspect(0, frame, true) || frame.outfit != outfit)
      throw std::runtime_error("Actor sample mismatch at tick " +
                               std::to_string(k));
    actor.Physics().InspectHair(hair);
    const auto boxes = Validate(frame.physics, hair, k);
    const auto& pose = actor.Pose();
    const auto head = Mul(pose.model, pose.joints.at("j_kao_wj"));
    const auto peaks =
        history.Measure(pv, hair, head, boxes, ticks[k] ? &csv : nullptr);
    if (!ticks[k])
      continue;
    std::optional<Sight> sight;
    // 使用骨名而非网格调色板的下标。缺少面部方向节点时只保留发束检查。
    const auto face = pose.joints.find("e_kao_cp");
    if (mask == 1 && face != pose.joints.end()) {
      if (auto shot = ShotAt(cameras, timeline, t))
        sight = Trace(actors.scene, Pos(head),
                      Pos(Mul(pose.model, face->second)), *shot);
    }
    WriteFrame(csv.frames, pv, hair, mask, boxes.size(), peaks, sight);
    ++rows;
    pairs += peaks.count;
    tested += sight && sight->rays > 0;
  }
  csv.frames.close();
  csv.tips.close();
  csv.box_nodes.close();
  if (!rows)
    throw std::runtime_error("No visible first-slot frames");
  std::cout << "PV" << pv << " outfit=" << outfit << " frames=" << rows
            << " tip_pairs=" << pairs << " ray_frames=" << tested << '\n';
}

// 用解析解检查盒内、棱外、半径以及线段方向，避免实曲回归只比较两份相同的错误结果。
void CheckGeometry() {
  const Box box{{-1, -.5f, -.25f}, {2, 1, .5f}, .5f, 5, true};
  if (std::abs(RequiredMove(box, {}, .027f) - .277f) > 1.e-6f ||
      std::abs(RequiredMove(box, {1.03f, .54f, 0}, .06f) - .01f) > 1.e-6f ||
      RequiredMove(box, {1.2f, 0, 0}, .02f) != 0)
    throw std::runtime_error("Box geometry failed");
  const Triangle face{{-1, -1, 1}, {2, 0, 0}, {0, 2, 0}, 1};
  const Vec ray{-.5f, -.5f, 2};
  const RayBounds bounds({0, 0, 1}, {ray});
  if (!face.Intersects({}, ray) || !face.Intersects(ray, -ray) ||
      face.Intersects({}, ray * .5f) || face.Intersects({}, -ray) ||
      face.Intersects({}, {0, 1, 0}) ||
      (bounds.Outside(face.a) & bounds.Outside(face.a + face.ab) &
       bounds.Outside(face.a + face.ac)))
    throw std::runtime_error("Ray geometry failed");
}
}  // namespace

// 命令行参数依次是 ROM 根目录、输出目录、PV 编号及可选的 60 Hz 帧号或闭区间。
int main(int argc, char** argv) try {
  if (argc == 2 && std::string_view(argv[1]) == "--self-test") {
    CheckGeometry();
    std::cout << "hair_visibility geometry OK\n";
    return 0;
  }
  if (argc < 4)
    throw std::runtime_error(
        "hair_visibility ROM output pv [frame|first-last ...]");
  const int pv = Number(argv[3]);
  if (!pv)
    throw std::runtime_error("Expected a positive PV number");
  Run(Rom::Open(argv[1]), pv, argc, argv);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
