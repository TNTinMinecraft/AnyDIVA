#include "physics/osage_contact.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

#include "physics/cloth.h"

namespace {
using namespace anydiva::rig;
using namespace anydiva::rig::solver;

void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 参考数据来自 physics/collision 下的单精度算例，允许不同编译器的末位舍入。
bool Near(Vec actual, Vec expected) {
  return Length2(actual - expected) < 4.e-10f;
}

// SKP 的根参数由 OSG 和 CLS 共用。检查不完整的键对、逐点覆盖及重新绑定。
void CheckParameters() {
  constexpr float rad = kPi / 180.f;
  Parameters params;
  auto& data = params.data;
  data["test_c_opa.root.rot_y"] = "30";
  data["test_c_opa.root.init_rot_z"] = "45";
  data["test_c_opa.root.hinge_y"] = "10";
  Settings cloth{};
  cloth.Read(params, "test_c_opa", 0);
  Require(cloth.wind == .5f && cloth.air == .5f &&
              Near(cloth.angles, {}) && Near(cloth.initial, {}) &&
              cloth.hinge_y == 90 * rad && cloth.hinge_z == 90 * rad,
          "SKP defaults or incomplete root pair");

  data["test_c_opa.root.air_res"] = "-0.1";
  data["test_c_opa.root.wind_afc"] = "1";
  data["test_c_opa.root.rot_z"] = "0";
  data["test_c_opa.root.init_rot_y"] = "-60";
  data["test_c_opa.root.hinge_z"] = "30";
  data["test_c_opa.root.coli_r"] = "0.05";
  data["test_c_opa.root.coli_type"] = "-1";
  data["test_c_opa.root.coli.length"] = "14";
  for (int i = 0; i < 14; ++i)
    data["test_c_opa.root.coli." + std::to_string(i) + ".type"] = "1";
  data["test_c_opa.node.length"] = "2";
  data["test_c_opa.node.0.hinge_ymin"] = "-180";
  data["test_c_opa.node.0.hinge_zmax"] = "190";
  data["test_c_opa.node.1.hinge_zmin"] = "20";
  data["test_c_opa.node.1.hinge_zmax"] = "-5";
  data["test_c_opa.node.1.coli_r"] = "0";
  data["test_c_opa.node.1.weight"] = "3";
  Chain chain{};
  chain.external = "test_c_opa";
  chain.nodes.resize(2);
  for (auto& n : chain.nodes)
    n.rest = n.rotation = Identity();
  chain.Prepare(Identity(), params);
  const auto& cfg = chain.settings;
  Require(cfg.air == -.1f && cfg.wind == 0 && cfg.bodies.size() == 12 &&
              osage::Adjacent(cfg.collision, 0) &&
              Near(cfg.angles, {0, 30 * rad, 0}) &&
              Near(cfg.initial, {0, -60 * rad, 45 * rad}),
          "SKP wind, signed collision mode, body count or rotation");
  const auto& a = chain.nodes[0];
  const auto& b = chain.nodes[1];
  Require(a.radius == .05f && b.radius == 0 && b.weight == 3 &&
              a.limits == Limits{-179 * rad, 10 * rad, -30 * rad, 179 * rad} &&
              b.limits == Limits{-10 * rad, 10 * rad, 20 * rad, 20 * rad},
          "Node radius or independent hinge bounds");
  data["test_c_opa.node.length"] = "1";
  data["test_c_opa.root.coli.length"] = "1";
  data["test_c_opa.root.air_res"] = "1.2";
  chain.Prepare(Identity(), params);
  Require(cfg.air == .9f && cfg.bodies.size() == 1 && b.weight == 1 &&
              b.radius == .05f && a.limits == b.limits &&
              a.limits == Limits{-10 * rad, 10 * rad, -30 * rad, 30 * rad},
          "Mismatched rows must keep the new root defaults");
}

// 两列单关节挂点，一列权重和为 0.5，另一列在 X 轴退化。经真实读取器和缓存往返。
void CheckClothAnchors() {
  std::array<std::uint8_t, 320> raw{};
  auto word = [&](int at, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      raw[at + i] = std::uint8_t(value >> (i * 8));
  };
  auto number = [&](int at, float f) {
    word(at, std::bit_cast<std::uint32_t>(f));
  };
  word(0, 0x05062500);
  word(4, 1);
  word(12, 20);
  constexpr int pins = 32, matrices = 240;
  for (int i = 0; i < 4; ++i)
    number(matrices + 20 * i, 1);
  for (int i = 0; i < 2; ++i) {
    word(pins + 104 * i + 40, 304 + 2 * i);
    raw[304 + 2 * i] = std::uint8_t('a' + i);
    number(pins + 104 * i + 44, i ? 1.f : .5f);
  }
  Grid grid{};
  grid.width = 2;
  grid.ReadAnchors(SkinReader({"", raw}), pins, matrices);
  grid.drawn = {{0, 0, 0}, {1, 0, 0}, {0, -1, 0}, {1, -1, 0}};
  grid.Prepare("probe/");
  const Mat home = Identity();
  const PhysicsPose skin{{"a", Translate({2, 0, 0})},
                         {"b", Mul(Translate({1, 0, 0}), Scale({0, 1, 1}))}};
  const Frame input{skin, home, {}, nullptr, {}};
  GridState state{};
  state.p = {{}, {}, {3, 2, 0}, {3, 2, 0}};
  state.velocity = {{}, {}, {2, 1, 0}, {2, 1, 0}};
  grid.Attach(input, state.p);
  grid.Transport(state, home, true, false, 0);
  Require(Near(Pos(state.anchors[0]), {1, 0, 0}) &&
              Near(Axis(state.anchors[0]), {.5f, 0, 0}),
          "Cloth normalized source weights");
  grid.CacheLocal(state);
  Require(Near(state.local_position[0], {2, 4, 0}) &&
              Near(state.local_velocity[0], {4, 2, 0}),
          "Cloth ignored homogeneous weight or translated velocity");
  Require(Near(state.local_position[1], {1, 2, 0}) &&
              Near(state.local_velocity[1], {0, 1, 0}),
          "Singular cloth column lost its forward transform");
  state.anchors[1][0] = std::numeric_limits<float>::denorm_min();
  grid.CacheLocal(state);
  Require(Near(state.local_position[1], {1, 2, 0}) &&
              Near(state.local_velocity[1], {0, 1, 0}),
          "Subnormal cloth determinant overflowed the inverse");
}

// 三组碰撞体同深时保留第一组，较深的后续命中则覆盖。各组直接借用原表。
void CheckClothContacts() {
  const std::array fixed{Collider(1, {-.5f, 0, 0}, {}, .75f)};
  const std::array attached{Collider(1, {0, -.5f, 0}, {}, .75f)};
  std::array body{Collider(1, {0, 0, -.5f}, {}, .75f)};
  physics_detail::ClothContact contacts{body, .25f, fixed, attached};
  Require(Near(contacts.Depth({}), {.5f, 0, 0}), "Fixed stage lost priority");
  contacts.solids = {};
  Require(Near(contacts.Depth({}), {0, .5f, 0}),
          "Attached stage lost priority");
  body[0].radius = 1.f;
  Require(Near(contacts.Depth({}), {0, 0, .75f}), "Deeper body was skipped");
  contacts.attached = {};
  contacts.shapes = {};
  Require(contacts.Empty() && Near(contacts.Depth({}), {}),
          "Empty cloth batch retained a hit");
}

// 准备位置的顺序是步长、父段、关联限长。关联可把点再次拉出父段范围。
void CheckProjection() {
  Particle prior{};
  prior.tip = {.2f, 0, 0};
  Node node{};
  node.span = 1;
  std::array<Scratch, 2> links{};
  auto& link = links[0];
  link.predicted = {1.6f, 0, 0};
  osage::Project(link, prior, {}, node, .5f, links);
  Require(Near(link.predicted, {.9f, 0, 0}), "h must precede parent limit");
  osage::Project(link, prior, {}, node, 0, links);
  Require(Near(link.predicted, prior.tip), "zero h should keep prior point");
  link.predicted = {3, 0, 0};
  node.sibling = 1;
  node.spacing = .5f;
  links[1].predicted = {2, 0, 0};
  osage::Project(link, prior, {}, node, 1, links);
  Require(Near(link.predicted, {1.5f, 0, 0}),
          "sibling must follow parent limit");
}

// 根半径只扩展舞台下界。地面抬高后要绕父点重建段长，最终 y 可低于地面。
void CheckFloor() {
  Stage stage{};
  stage.width = stage.height = 1;
  stage.inside = .1f;
  stage.outside = -.2f;
  const float ground = stage.Floor({-.2f, -1, 1}, .2f);
  Require(std::abs(ground - .3f) < 1.e-6f &&
              stage.Floor({1.01f, -1, 0}, .2f) == 0 &&
              stage.Floor({0, -1, -.21f}, .2f) == 0,
          "ring bounds or root radius");
  Node node{};
  node.radius = .1f;
  node.span = .25f;
  Scratch link{};
  link.predicted = {.3f, -1, 0};
  Particle p{};
  p.velocity = {1, 1, 1};
  osage::FixFloor(link, p, {}, node, ground);
  Require(
      link.hit && Near(link.predicted, {.15f, .2f, 0}) && Near(p.velocity, {}),
      "floor rotation or velocity reset");
  link.predicted = {.0005f, -1, 0};
  osage::FixFloor(link, p, {0, .4f, 0}, node, ground);
  Require(Near(link.predicted, {.000125f, .4f, 0}), "short floor offset");
  link.hit = false;
  link.predicted = {0, .4f, 0};
  p.velocity = {0, 1, 0};
  osage::FixFloor(link, p, {}, node, ground);
  Require(!link.hit && Near(p.velocity, {0, 1, 0}), "floor equality is clear");
}

// 483310 的点测试在球心和胶囊轴线处保持静止，平面使用未经归一的原始法向。
void CheckPointGeometry() {
  Vec delta{};
  const Collider sphere(1, {}, {}, .75f);
  for (float x : {0.f, .0005f, 1.f})
    Require(!sphere.ContactDelta({x, 0, 0}, .25f, delta), "sphere threshold");
  Require(sphere.ContactDelta({.3f, .4f, 0}, .25f, delta) &&
              Near(delta, {.3f, .4f, 0}),
          "sphere oblique");
  const Collider capsule(2, {}, {2, 0, 0}, .75f);
  Require(!capsule.ContactDelta({1, 0, 0}, .25f, delta) &&
              capsule.ContactDelta({1, .4f, 0}, .25f, delta) &&
              Near(delta, {0, .6f, 0}),
          "capsule axis and projection");
  const Collider plane(3, {}, {0, 2, 0}, 9);
  Vec point{0, .05f, 0}, cloth = point;
  Require(plane.ContactDelta(point, .25f, delta) && Near(delta, {0, .3f, 0}) &&
              plane.PushCloth(cloth, .25f) && Near(cloth, point + delta),
          "raw plane normal shared with cloth");
  const Collider ellipsoid(4, {-1, 0, 0}, {1, 0, 0}, .75f);
  Require(ellipsoid.ContactDelta({.5f, .3f, .2f}, .25f, delta) &&
              Near(delta, {.105896f, .447451f, .298301f}),
          "ellipsoid oblique");
  const Collider box(5, {}, {1, 1, 1}, 9);
  Require(box.ContactDelta({-.3f, -.4f, .5f}, 1, delta) &&
              Near(delta, {-.18f, -.32f, 0}) &&
              box.ContactDelta({1.25f, .5f, .5f}, .25f, delta) &&
              Near(delta, {}),
          "box corner and tangent hit");
}

// 接触顺序算例见 osage/contact。静态形状立即改点，目标链保留最后一次成功的修正。
void CheckOrder() {
  const Collider a(1, {}, {}, .75f, .7f);
  const Collider b(1, {1.5f, 0, 0}, {}, .75f, .4f);
  constexpr Vec initial{.4f, 0, 0};
  Scratch point{};
  point.predicted = initial;
  osage::PushPoints(point, .25f, std::array{a, b}, true);
  Require(
      point.hit && Near(point.predicted, {.5f, 0, 0}) && point.friction == .4f,
      "static points AB");
  point = {};
  point.predicted = initial;
  osage::PushPoints(point, .25f, std::array{b, a}, true);
  Require(
      point.hit && Near(point.predicted, {1, 0, 0}) && point.friction == .7f,
      "static points BA");
  point = {};
  point.predicted = initial;
  osage::PushPoints(point, .25f, std::array{a, b}, false);
  Require(
      point.hit && Near(point.predicted, {.5f, 0, 0}) && point.friction == 1,
      "bound points must not lower static cap");

  std::array<Node, 2> nodes{};
  nodes[0].radius = nodes[1].radius = .75f;
  std::array<Particle, 2> prior{};
  prior[1].tip = b.a;
  std::array<Scratch, 2> active{};
  active[1].predicted = {1, 0, 0};
  Require(Near(osage::AvoidTargets(initial, .25f, nodes, {}, prior), {1, 0, 0}),
          "miss must not erase a preceding target hit");
  Require(Near(osage::AvoidTargets(initial, .25f, nodes, active, prior), {}),
          "last target hit must use original source");
  Require(Near(osage::AvoidTargets({}, .25f, nodes, active, prior), {}),
          "target center or boundary must not push");
}

// 483530 的段测试两端各自移动全部修正量。核对平行和斜交两种选点及端帽偏差。
void CheckSegments() {
  auto check = [](const Collider& shape, Vec p, Vec q, Vec delta, bool hit) {
    Scratch a{}, b{};
    a.predicted = p;
    b.predicted = q;
    osage::PushSegments(a, b, .25f, std::array{shape});
    Require(a.hit == hit && b.hit == hit && Near(a.predicted, p + delta) &&
                Near(b.predicted, q + delta) && a.friction == 1 &&
                b.friction == 1,
            "segment hit, translation or friction");
  };
  check({1, {}, {}, .75f, .4f}, {-1, .5f, 0}, {1, .5f, 0}, {0, .5f, 0}, true);
  check({2, {-.5f, 0, 0}, {.5f, 0, 0}, .75f}, {-1, .2f, 0}, {1, .2f, 0},
        {0, .8f, 0}, true);
  for (int type : {2, 4})
    check({type, {-1, 0, 0}, {1, 0, 0}, .75f}, {0, -1, .3f}, {0, 1, .3f},
          {0, 0, .7f}, true);
  check({2, {}, {1, 0, 0}, .75f}, {1.2f, -1, 0}, {4.2f, 2, 0}, {}, false);
  check({3, {}, {0, 1, 0}, .75f}, {0, -1, 0}, {1, -1, 0}, {}, false);
  check({5, {}, {1, 1, 1}, .75f}, {0, 0, 0}, {1, 0, 0}, {}, false);
  Require(!osage::Adjacent(0, 1) && !osage::Adjacent(1, 0) &&
              osage::Adjacent(1, 1) && osage::Adjacent(2, 0),
          "coli_type");

  // 先由舞台绑骨形状推至 y=1，再由角色形状推回 y=.5，临时根也须参与第二批。
  Scratch tip{}, root{};
  tip.predicted = {-1, .4f, 0};
  root.predicted = {1, .4f, 0};
  osage::PushSegments(tip, root, .25f, std::array{Collider(1, {}, {}, .75f)});
  osage::PushSegments(tip, root, .25f,
                      std::array{Collider(1, {0, 1.5f, 0}, {}, .75f)});
  Require(
      Near(tip.predicted, {-1, .5f, 0}) && Near(root.predicted, {1, .5f, 0}),
      "stage and local batches must share both endpoints");
}
}  // namespace

int main() try {
  CheckParameters();
  CheckClothAnchors();
  CheckClothContacts();
  CheckProjection();
  CheckFloor();
  CheckPointGeometry();
  CheckOrder();
  CheckSegments();
  std::cout << "OSG projection, floor, points, targets and segments passed\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << "osage_contact: " << e.what() << '\n';
  return 1;
}
