#include "effects/weather.h"

#include <iostream>
#include <limits>
#include <stdexcept>

#include "effects/fog_motion.h"
#include "effects/stage_fx_data.h"
#include "resources/dsc.h"

using namespace anydiva;

namespace {
void Verify(bool ok, const std::string& why) {
  if (!ok)
    throw std::runtime_error(why);
}

// 无效舞台名、缺失场次与异常时间均不应产生可见效果。
void Boundaries() {
  Rom rom;
  Song song;
  ChartTimeline tl;
  constexpr double nan = std::numeric_limits<double>::quiet_NaN();
  constexpr double inf = std::numeric_limits<double>::infinity();
  auto empty = [](const Weather& weather, double t) {
    FxFrame f;
    weather.Sample(t, {}, f);
    Verify(!f.active && !f.emitted && !f.skipped && f.batches.empty() &&
               f.label.empty(),
           "Empty weather sample populated the frame");
  };
  empty(Weather(rom, song, tl), 0);
  tl.fields = {{-1, 1},  {0, 2},   {0, 3},    {1, 4},
               {nan, 5}, {inf, 5}, {-inf, 5}, {2, 6}};
  empty(Weather(rom, song, tl), 1);
  song.fields = {{1, ""},
                 {2, "STG../invalid"},
                 {3, "NO_STAGE"},
                 {5, "STGTEST"},
                 {6, "STGTEST_EMPTY"}};
  Weather missing(rom, song, tl);
  for (double t : {-inf, -3., -1., 0., 2., 1e12, inf, nan})
    empty(missing, t);
  std::cout << "Weather boundary checks passed\n";
}

// 按歌曲秒数选择当前镜头，失败时保留测试用的标准正面机位。
FxCamera CameraAt(const CameraTrack& track, const ChartTimeline& tl, double t) {
  FxCamera c;
  c.eye = {0, 1.18f, 4.3f};
  for (auto it = tl.cameras.rbegin(); it != tl.cameras.rend(); ++it) {
    if (it->time > t)
      continue;
    auto camera = track.Sample(tl, *it, t);
    if (!camera)
      continue;
    auto& a = camera->eye;
    auto& b = camera->target;
    c.eye = {a[0], a[1], a[2]};
    c.forward = rig::Unit(rig::Vec{b[0], b[1], b[2]} - c.eye, c.forward);
    c.up =
        rig::TransformVector(rig::Rotate(c.forward, camera->roll), {0, 1, 0});
    c.right = rig::Unit(Cross(c.forward, c.up), c.right);
    c.up = Cross(c.right, c.forward);
    c.fov = camera->fov;
    break;
  }
  return c;
}

// 解码与 fs_fx.sc 相同的 UV2 八面体法线。负半球折回后必须归一化。
rig::Vec LeafDirection(const FxVertex& v) {
  rig::Vec n{v.u2, v.v2, 1 - std::abs(v.u2) - std::abs(v.v2)};
  if (n.z < 0) {
    n.x += n.x < 0 ? -n.z : n.z;
    n.y += n.y < 0 ? -n.z : n.z;
  }
  return rig::Unit(n);
}

// 四角高度与法线来自独立的局部坐标表。用相对边的平均值消除弯曲量，再核对各角。
void LeafNormals(const FxBatch& b, const FxCamera& camera, int id) {
  Verify(b.cutoff == .5f && !b.second && b.indices.empty(),
         "Wrong leaf alpha or normal channel");
  for (size_t k = 0; k < b.vertices.size(); k += 4) {
    const auto* v = b.vertices.data() + k;
    auto center = (v[1].pos + v[2].pos) * .5f;
    auto x = ((v[1].pos - v[0].pos) + (v[3].pos - v[2].pos)) * .5f;
    auto y = ((v[0].pos - v[2].pos) + (v[1].pos - v[3].pos)) * .5f;
    auto n = rig::Unit(Cross(x, y));
    auto raised = (v[0].pos + v[3].pos) * .5f - center;
    float width = id == 87 ? .06f : .05f;
    Verify(std::abs(rig::Length(x) - width) < .00001f &&
               std::abs(rig::Length(y) - width) < .00001f,
           "Petal size mismatch");
    Verify(rig::Length(raised - n * (.2f * width)) < .00001f,
           "Lost petal corner elevation");
    float sign = Dot(n, camera.eye - center) < 0 ? -1.f : 1.f;
    const rig::Vec normal[] = {n + (x - y) * (.4f / width),
                               n - (x + y) * (.2f / width), n,
                               n + (y - x) * (.4f / width)};
    for (size_t j = 0; j < 4; ++j) {
      Verify(Dot(LeafDirection(v[j]), rig::Unit(normal[j])) * sign > .9999f,
             "Petal corner normal mismatch");
      Verify(v[j].color[0] == (id == 441 ? 2.f : 1.f),
             "Stage table tint was changed before lighting");
    }
  }
}

// 使用原曲镜头核对舞台切换、图像绑定和重复采样产生的顶点数据。
void Sample(const Rom& rom, int id, double t, int count,
            std::string_view texture) {
  auto* song = rom.Find(id);
  Verify(song && song->Choose(), "Missing chart");
  auto tl = ChartTimeline::Load(song->Choose()->path);
  Weather weather(rom, *song, tl);
  auto camera = CameraAt(CameraTrack::Load(rom.root, *song), tl, t);
  FxFrame a, b;
  weather.Sample(t, camera, a);
  std::cout << "PV" << id << " t=" << t << " " << a.label
            << " active=" << a.active << " particles=" << a.emitted
            << " skipped=" << a.skipped << "\n";
  Verify(a.active == count && a.skipped == 0, "Unresolved weather preset");
  if (!count) {
    Verify(a.emitted == 0 && a.batches.empty(),
           "Stale particles outside weather cue");
    return;
  }
  Verify(a.emitted > 0, "No visible weather");
  bool found = false;
  for (auto& batch : a.batches) {
    if (batch.image && batch.image->name == texture)
      found = true;
    if (batch.image && batch.image->name == "F_DIVA_EFF00_HR_YUKITUBU00")
      Verify(batch.blend == FxBlend::kAdd, "Snow darkens bright scenery");
    if (batch.image && batch.image->name == "F_DIVA_STGNS084_NK_TUBU2")
      for (auto& v : batch.vertices)
        Verify(v.pos.y >= 0 && v.pos.y < .2f,
               "Ground mist overlaps the performer");
    if (batch.indices.empty())
      Verify(batch.vertices.size() % 4 == 0, "Incomplete billboards");
    else
      for (auto i : batch.indices)
        Verify(i < batch.vertices.size(), "Invalid sky index");
    Verify(batch.leaf == (id == 81 || id == 87 || id == 441),
           "Leaf lighting leaked to another weather layer");
    if (batch.leaf)
      LeafNormals(batch, camera, id);
    for (auto& v : batch.vertices) {
      Verify(std::isfinite(rig::Length2(v.pos)) && std::isfinite(v.color[3]) &&
                 v.color[3] >= 0 && v.u >= 0 && v.u <= 1 && v.v >= 0 &&
                 v.v <= 1,
             "Invalid weather vertex");
    }
  }
  Verify(found, "Wrong particle texture");
  weather.Sample(t + 30, camera, b);
  b.Clear();
  weather.Sample(t, camera, b);
  Verify(a.emitted == b.emitted && a.batches.size() == b.batches.size(),
         "Rewind changed count");
  for (size_t j = 0; j < a.batches.size(); ++j) {
    auto& x = a.batches[j];
    auto& y = b.batches[j];
    Verify(x.image == y.image && x.vertices.size() == y.vertices.size(),
           "Rewind changed batch");
    for (size_t i = 0; i < x.vertices.size(); ++i) {
      auto& p = x.vertices[i];
      auto& q = y.vertices[i];
      Verify(rig::Length2(p.pos - q.pos) == 0 && p.u == q.u && p.v == q.v &&
                 p.color == q.color && p.u2 == q.u2 && p.v2 == q.v2,
             "Rewind changed particle data");
    }
  }
}

// 用实际舞台参数配一段从零开始的场次，隔离原曲切镜与场次切换造成的可见性变化。
Weather OneStage(const Rom& rom, const char* stage) {
  Song song;
  song.fields[1] = stage;
  ChartTimeline timeline;
  timeline.fields = {{0., 1}};
  return Weather(rom, song, timeline);
}

// 从 vs_fx 的 1280×720 坐标反推世界 XZ，检查环雾采样与相机无关，且不会再次提交地面精灵。
std::vector<rig::Vec> RingCenters(const Weather& weather, double t,
                                  const FxCamera& camera = {}) {
  FxFrame visible;
  FogRingFrame ring;
  weather.Sample(t, camera, visible, &ring);
  Verify(!visible.emitted && visible.batches.empty() &&
             ring.points.active == 1 && ring.points.batches.size() == 1,
         "Duplicate or missing fog geometry");
  const auto& b = ring.points.batches.front();
  Verify(b.screen && !b.depth_test && !b.depth_write && b.image &&
             b.blend == FxBlend::kAlpha && ring.bias == .15f,
         "Fog target blend or clear value");
  std::vector<rig::Vec> points;
  for (size_t i = 0; i < b.vertices.size(); i += 4) {
    const auto& a = b.vertices[i];
    const auto& d = b.vertices[i + 3];
    auto size = d.pos - a.pos;
    auto mid = (a.pos + d.pos) * .5f;
    Verify(std::abs(size.x * FogRingFrame::kSide / 1280 - 9) < .0001f &&
               std::abs(size.y * FogRingFrame::kSide / 720 - 9) < .0001f &&
               a.color[3] == .21f && a.u == 0 && a.v == 0 && d.u == 1 &&
               d.v == 1,
           "Fog sprite size, density or UV");
    points.push_back({(mid.x - 640) / 80, 0, (360 - mid.y) / 45});
  }
  return points;
}

// PV001 前 1/4 秒所有点都在图内。由两次位置反求速度，独立按 60 Hz 积分至 21 秒。
// 跳过因顶点舍入可能改变回绕步的点，验证正负方向、回绕、倒退和换机位后都能重现。
void RingMotion(const Rom& rom) {
  auto fog = OneStage(rom, "STGPV001S01");
  auto initial = RingCenters(fog, 0);
  auto later = RingCenters(fog, .25);
  auto target = RingCenters(fog, 21);
  FxCamera away;
  away.eye = {50, 30, -800};
  auto replay = RingCenters(fog, .25, away);
  Verify(initial.size() == 2000 && initial.size() == later.size() &&
             later.size() == replay.size(),
         "Fog point budget");
  int checked = 0, wrapped = 0;
  for (size_t i = 0; i < later.size(); i += 3) {
    const auto velocity = (later[i] - initial[i]) * 4;
    Verify(rig::Length2(later[i] - replay[i]) == 0 &&
               std::abs(velocity.x - .4f) < .5001f &&
               std::abs(velocity.z + .12f) < .5001f,
           "Fog drift or camera dependence");
    bool certain = true, wrap = false;
    auto step = [&](double pos, double speed) {
      for (int j = 0; j < 21 * 60; ++j) {
        pos += speed / 60;
        if (std::abs(std::abs(pos) - 9) < .0005)
          certain = false;
        if (std::abs(pos) > 9) {
          pos = -std::copysign(9., pos);
          wrap = true;
        }
      }
      return float(pos);
    };
    rig::Vec p{step(initial[i].x, velocity.x), 0,
               step(initial[i].z, velocity.z)};
    if (!certain || std::abs(p.x) > 8 || std::abs(p.z) > 8)
      continue;
    Verify(std::any_of(target.begin(), target.end(),
                       [&](auto q) { return rig::Length2(p - q) < 1.e-6f; }),
           "Fog position after 21 seconds");
    ++checked;
    if (wrap)
      ++wrapped;
  }
  Verify(checked > 300 && wrapped > 100, "Insufficient fog motion coverage");
  std::cout << "PV001 ring samples=" << checked << " wrapped=" << wrapped
            << '\n';
}

// PV241 使用黑色的雾点和白色底值。颜色中的零 alpha 不能盖掉 density。
// 切到无雾场次或传入异常时间后，复用的输出容器也必须清空。
void RingReset(const Rom& rom) {
  Song song;
  song.fields = {{1, "STGPV241S01"}, {2, "STGTEST_EMPTY"}};
  ChartTimeline timeline;
  timeline.fields = {{0, 1}, {1, 2}};
  Weather fog(rom, song, timeline);
  FogRingFrame ring;
  FxFrame visible;
  for (double t : {1., std::numeric_limits<double>::quiet_NaN(), -1.}) {
    fog.Sample(.5, {}, visible, &ring);
    Verify(ring.bias == 1 && ring.points.active && ring.points.emitted > 100 &&
               ring.points.emitted < 400 &&
               ring.points.batches.front().vertices.front().color ==
                   FxColor{0, 0, 0, 1},
           "PV241 inverse density");
    fog.Sample(t, {}, visible, &ring);
    Verify(ring.bias == 0 && !ring.points.active && !ring.points.emitted &&
               ring.points.batches.empty(),
           "Stale fog density on reset");
  }
}

// 同位置接触走 +X 退化方向。首步先位移再衰减，末步速度和透明度均应恢复稳定。
void ImpulseBoundary() {
  weather_detail::FogParticle p{0, 0, 0, 0};
  weather_detail::FogBurst pulse;
  pulse.tick = 1;
  pulse.Add({0, .5f, 0}, .5f, 1);
  pulse.Add({1.6f, .5f, 0}, .5f, 1);
  p.Apply(pulse, 9);
  auto a = p.At(1, 1, 9);
  Verify(std::abs(a.x - 1.f / 60) < 1.e-6f && a.z == 0 &&
             std::abs(a.opacity - (1 - .95f * .95f / 60)) < 1.e-6f,
         "Fog radial impulse order or radius");
  auto b = p.At(600, 600, 9);
  auto c = p.At(960, 960, 9);
  Verify(b.x > .33f && b.x < .34f && b.opacity == 1 && b.x == c.x &&
             c.opacity == 1,
         "Unstable fog recovery");
}

// PV008 在 8 秒附近发生可见的手足扰动。检查大小两次跳转、隐藏、重播和换人不会积累旧冲量。
void ActorWind(const Rom& rom) {
  auto* base = rom.Find(8);
  Verify(base && base->Choose(), "Missing PV008");
  auto song = base->ForChart(*base->Choose());
  auto tl = ChartTimeline::Load(base->Choose()->path);
  Weather weather(rom, song, tl, song.cast);
  StageScene actors;
  FxCamera camera;
  camera.actors = &actors;
  auto capture = [&](double time) {
    FxFrame visible;
    FogRingFrame ring;
    weather.Sample(time, camera, visible, &ring);
    Verify(!visible.skipped && ring.points.batches.size() == 1,
           "PV008 missing ring or motion");
    return std::move(ring.points.batches[0].vertices);
  };
  auto equal = [](const auto& a, const auto& b) {
    if (a.size() != b.size())
      return false;
    for (size_t i = 0; i < a.size(); ++i)
      if (a[i].color != b[i].color || rig::Length2(a[i].pos - b[i].pos) > 0)
        return false;
    return true;
  };
  auto reference = capture(8.25);
  auto prior = capture(7.75);
  for (int tick = 466; tick < 495; ++tick)
    capture(tick / 60.);
  Verify(equal(reference, capture(8.25)) && equal(reference, capture(8.25)),
         "PV008 replay or pause changed fog");
  camera.show_actors = false;
  auto wind = capture(8.25);
  Verify(equal(prior, capture(7.75)) && !equal(reference, wind),
         "PV008 force before motion or missing gust");
  camera.show_actors = true;
  weather.SetCast({});
  Verify(equal(wind, capture(8.25)), "Stale fog force after clearing cast");
  weather.SetCast(song.cast);
  Verify(equal(reference, capture(8.25)),
         "PV008 restored cast has different fog");
}

// 用独立的合成场次覆盖跳转、空场、仅 AET、仅物件动画和恢复同一舞台。
// 空场之前的雨不应泄漏，回到同一个舞台后要重新计算场内时间。
void RainTransitions(const Rom& rom) {
  Song song;
  song.fields = {{1, "STGPV011S01"}, {5, "STGPV011S01"}};
  song.field_data[2]["aet_front"] = "overlay";
  song.field_auth[3][0] = "prop";
  ChartTimeline timeline;
  timeline.fields = {{0, 1}, {1, 3}, {2, 2}, {3, 4}, {4, 5},
                     {5, 0}, {6, 1}, {6, 4}, {7, 4}, {7, 1}};
  Weather weather(rom, song, timeline);
  FxCamera camera;
  camera.eye = {0, 8, 45};
  camera.fov = 1.5f;
  auto at = [&](double time) {
    FxFrame frame;
    weather.Sample(time, camera, frame);
    return frame;
  };
  for (double time : {2., 3.5, 5., 6., 2.7}) {
    auto frame = at(time);
    Verify(!frame.active && !frame.emitted && frame.batches.empty(),
           "Stale weather after field change");
  }
  auto first = at(0);
  Verify(first.emitted && at(1.5).emitted,
         "Actor-only field dropped inherited weather");
  for (double time : {7., 4., 0.}) {
    auto next = at(time);
    Verify(next.emitted == first.emitted &&
               rig::Length(next.batches[0].vertices[0].pos -
                           first.batches[0].vertices[0].pos) < 1e-6f,
           "Re-entered stage inherited elapsed rain time");
  }
}

// 用固定远景覆盖全部雨滴，检查条带方向、曝光时间、分组数和宽度。PV011 的 XZ 风速没有随机分量。
void RainGeometry(const Rom& rom) {
  auto rain = OneStage(rom, "STGPV011S01");
  FxCamera c;
  c.eye = {0, 8, 45};
  c.fov = 1.5f;
  FxFrame out;
  rain.Sample(0, c, out);
  Verify(out.emitted == 16384 && out.batches.size() == 1,
         "PV011 initial rain volume");
  const auto& vertices = out.batches.front().vertices;
  float previous = -1;
  int groups = 0;
  for (size_t k = 0; k < vertices.size(); k += 4) {
    auto side = vertices[k + 1].pos - vertices[k].pos;
    auto streak = vertices[k + 2].pos - vertices[k].pos;
    Verify(std::abs(rig::Length(side) - .02f) < .00001f &&
               std::abs(Dot(side, streak)) < .00001f,
           "Rain width or camera facing");
    Verify(std::abs(streak.x - .07f) < .00001f &&
               std::abs(streak.z + .07f) < .00001f && streak.y > .52f &&
               streak.y < .65f,
           "PV011 rain direction or exposure");
    if (std::abs(streak.y - previous) > .00001f)
      ++groups;
    previous = streak.y;
  }
  Verify(groups == 8, "Incorrect rain grouping");
}

// PV609 只有远雪，校验独立的镜头衰减。PV020 还应在碰撞面上方生成散开的静止雪点。
void SnowGeometry(const Rom& rom) {
  auto far = OneStage(rom, "STGPV609S01_SNOW");
  FxCamera c;
  c.eye = {-20, -5, 30};
  c.fov = 1.8f;
  FxFrame out;
  far.Sample(0, c, out);
  Verify(out.emitted == 61440 && out.batches.size() == 1,
         "PV609 distant snow volume");
  const auto& vertices = out.batches.front().vertices;
  float tan_half = std::tan(.5f * c.fov);
  for (size_t k = 0; k < vertices.size(); k += 4) {
    auto& v = vertices[k];
    float z = c.eye.z - v.pos.z;
    float attenuation = 1 / (std::sqrt(.6936f) * tan_half * z);
    float pixels =
        rig::Length(vertices[k + 1].pos - v.pos) * 360 / (z * tan_half);
    Verify(std::abs(v.color[3] - (.9f - .2f * attenuation)) < .00001f &&
               pixels > .9998f &&
               pixels < std::max(1.f, 27.9f * attenuation) + .0002f,
           "PV609 snow projection");
  }
  // 平移眼点时只改变可见范围，深度、像素直径、雪点位置均不变。
  // 用上一视图包含的全部四边形作参照，保留中心已出界但边缘仍在视野中的雪点。
  FxCamera side = c;
  side.eye.x += 57;
  side.eye.y += 28;
  FxFrame clipped;
  far.Sample(0, side, clipped);
  int lower = 0, upper = 0, partial = 0;
  for (size_t k = 0; k < vertices.size(); k += 4) {
    auto center = (vertices[k].pos + vertices[k + 3].pos) * .5f;
    float half_height = (side.eye.z - center.z) * tan_half;
    float radius = (vertices[k + 1].pos.x - vertices[k].pos.x) * .5f;
    float margin =
        std::max(std::abs(center.y - side.eye.y) - half_height,
                 std::abs(center.x - side.eye.x) - half_height * (16.f / 9));
    lower += margin < radius - .00002f;
    upper += margin <= radius + .00002f;
    partial += margin > 0 && margin < radius - .00002f;
  }
  Verify(partial > 0 && clipped.emitted >= lower && clipped.emitted <= upper,
         "snow edge clipping");
  std::cout << "PV609 visible=" << clipped.emitted << " at edge=" << partial
            << '\n';
  auto near = OneStage(rom, "STGPV020S02");
  c.eye = {0, 1, 8};
  c.fov = 1.1f;
  out.Clear();
  near.Sample(10, c, out);
  int settled = 0;
  for (auto& b : out.batches)
    for (size_t k = 0; k < b.vertices.size(); k += 4) {
      auto p = (b.vertices[k].pos + b.vertices[k + 3].pos) * .5f;
      if (std::abs(p.y - .03f) < .000001f && std::abs(p.x) < 1.63f &&
          std::abs(p.z) < 1.63f)
        ++settled;
    }
  Verify(settled >= 6, "No scattered ground snow");
  std::cout << "PV020 settled=" << settled << '\n';
}

// PV441 满额后不再补发。俯视镜头核对静止叶片的高度、上限和时间倒退。
void RestingLeaves(const Rom& rom) {
  auto leaves = OneStage(rom, "STGPV441S01_CLONE1");
  FxCamera c;
  c.eye = {0, 18, 0};
  c.forward = {0, -1, 0};
  c.up = {0, 0, -1};
  c.fov = 2.f;
  FxFrame a, b;
  // 发射间隔 0.03 秒，第二个固定步产生第一张新纸片。+Z 初始法线与 -Z 风均无竖直分量。
  leaves.Sample(2. / 60, c, a);
  Verify(!a.batches.empty() && a.batches.front().vertices.size() >= 4,
         "no newly emitted leaf");
  const auto& initial = a.batches.front().vertices;
  float new_y = .5f * (initial[initial.size() - 3].pos.y +
                       initial[initial.size() - 2].pos.y);
  Verify(std::abs(new_y - (5.5f - 9.8f / 3600.f)) < .000002f,
         "leaf accelerated before first draw");
  a.Clear();
  leaves.Sample(100, c, a);
  leaves.Sample(80, c, b);
  Verify(a.emitted > 1000 && a.emitted <= 2048 && a.emitted == b.emitted,
         "PV441 stopped leaf count");
  const auto& v = a.batches.front().vertices;
  const auto& w = b.batches.front().vertices;
  int resting = 0;
  for (size_t k = 0; k < v.size(); k += 4) {
    auto p = (v[k + 1].pos + v[k + 2].pos) * .5f;
    if (std::abs(p.y - .01f) < .000001f)
      ++resting;
    Verify(rig::Length2(v[k].pos - w[k].pos) == 0, "A resting petal moved");
  }
  Verify(resting > 1000, "PV441 ground height");
  std::cout << "PV441 resting=" << resting << '\n';
}

// 遍历所有天气和水花表，验证 TXP 纹理名、尺寸和解码长度一致。
void Textures(const Rom& rom) {
  stagefx::Images bank(rom);
  int resolved = 0;
  for (auto& entry :
       std::filesystem::directory_iterator(rom.Local("stage_param"))) {
    auto file = entry.path().stem().string();
    for (std::string prefix :
         {"fog_ring_", "leaf_", "rain_", "snow_", "splash_", "star_"}) {
      if (!file.starts_with(prefix))
        continue;
      stagefx::Table table(entry.path());
      auto& name = table.Text(prefix == "splash_" ? "splash_tex_name"
                              : prefix == "star_" ? "milky_way_texture_name"
                                                  : "tex_name");
      auto texture = bank.Get(
          name, file.substr(prefix.size()),
          prefix == "rain_" || prefix == "snow_" || prefix == "splash_");
      Verify(texture && texture->name == name &&
                 (prefix == "star_" || texture->height > 8) &&
                 size_t(texture->width) * texture->height * 4 ==
                     texture->rgba.size(),
             "Missing TXP " + name);
      ++resolved;
    }
  }
  std::cout << "Weather and splash textures resolved: " << resolved << "\n";
  Verify(resolved >= 105, "Incomplete weather parameters");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Boundaries();
    ImpulseBoundary();
    if (argc == 1)
      return 0;
    if (argc != 2)
      throw std::runtime_error("Usage: weather_test [ROM]");
    auto rom = Rom::Open(argv[1]);
    Textures(rom);
    RingMotion(rom);
    RingReset(rom);
    ActorWind(rom);
    RainGeometry(rom);
    RainTransitions(rom);
    SnowGeometry(rom);
    RestingLeaves(rom);
    Sample(rom, 1, 10, 1, "F_DIVA_STG021_HR_TUBU2");
    Sample(rom, 11, 10, 1, "F_DIVA_EFF00_HR_RAIN00");
    Sample(rom, 11, 55, 0, "");
    Sample(rom, 20, 10, 1, "F_DIVA_EFF00_HR_YUKITUBU00");
    Sample(rom, 67, 10, 2, "F_DIVA_STGNS084_NK_TUBU2");
    Sample(rom, 81, 146, 1, "F_DIVA_STGNS094_IK_HANABIRA_01");
    Sample(rom, 81, 174, 1, "F_DIVA_STGNS094_IK_HANABIRA_01");
    Sample(rom, 87, 155, 1, "F_DIVA_STGPV087_NK_HANABIRA");
    Sample(rom, 87, 157, 1, "F_DIVA_STGPV087_NK_HANABIRA");
    Sample(rom, 441, 140, 1, "F_DIVA_STGPV441_YO_KAMIFUBUKI_02");
    Sample(rom, 441, 162, 1, "F_DIVA_STGPV441_YO_KAMIFUBUKI_02");
    Sample(rom, 609, 101, 1, "F_DIVA_EFF00_HR_RAIN00");
    Sample(rom, 609, 104, 0, "");
    Sample(rom, 609, 106, 1, "F_DIVA_EFF00_HR_YUKITUBU00");
    Sample(rom, 625, 1.5, 1, "F_DIVA_EFF00_HR_RAIN00");
    for (double t : {2., 4.707903, 7.85, 8., 8.15, 9.972753, 11.59})
      Sample(rom, 625, t, 0, "");
    Sample(rom, 253, 10, 1, "F_DIVA_STGPV253_SA_MILKY");
    Sample(rom, 622, 172, 2, "F_DIVA_EFF00_HR_STAR_B");
    Sample(rom, 626, 10, 1, "F_DIVA_EFF00_HR_STAR");
  } catch (const std::exception& e) {
    std::cerr << "Weather test: " << e.what() << '\n';
    return 1;
  }
}
