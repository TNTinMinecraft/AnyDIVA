#include <numbers>
#include <stdexcept>

#include "animation/motion_internal.h"

namespace anydiva::mot {
namespace {
using namespace rig;

constexpr float kPi = std::numbers::pi_v<float>;

// 以三列正交基构造局部到父空间的旋转矩阵。
Mat Basis(Vec x, Vec y, Vec z) {
  return {x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, 0, 0, 0, 1};
}

// 平移在父空间表达，先合并局部旋转与平移，再左乘父矩阵。
Mat Place(const Mat& parent, Mat rotation, Vec shift) {
  rotation[12] = shift.x;
  rotation[13] = shift.y;
  rotation[14] = shift.z;
  return Mul(parent, rotation);
}

// 只对无缩放的旋转块求逆，不保留平移。
Mat TransposeRotation(const Mat& m) {
  return Basis({m[0], m[4], m[8]}, {m[1], m[5], m[9]}, {m[2], m[6], m[10]});
}

// 将同一骨架空间中的点变换到局部坐标。IK 位于角色缩放之前。
Vec InFrame(const Mat& m, Vec p) {
  return TransformVector(TransposeRotation(m), p - Pos(m));
}

struct Quaternion {
  float x, y, z, w;
};

// 1A70A0 先按迹、再按最大对角元分支。等值时按 X、Y、Z 优先，半周插值方向由此决定。
Quaternion Quat(const Mat& m) {
  const float trace = (m[0] + m[5]) + m[10];
  const Vec difference{m[6] - m[9], m[8] - m[2], m[1] - m[4]};
  if (trace >= 0) {
    float s = std::sqrt(1 + trace), scale = .5f / s;
    return {difference.x * scale, difference.y * scale, difference.z * scale,
            s * .5f};
  }
  if (m[0] >= m[5] && m[0] >= m[10]) {
    float s = std::sqrt(1 + (m[0] - (m[5] + m[10]))), scale = .5f / s;
    return {s * .5f, (m[1] + m[4]) * scale, (m[2] + m[8]) * scale,
            difference.x * scale};
  }
  if (m[5] >= m[10]) {
    float s = std::sqrt(1 + (m[5] - (m[0] + m[10]))), scale = .5f / s;
    return {(m[1] + m[4]) * scale, s * .5f, (m[6] + m[9]) * scale,
            difference.y * scale};
  }
  float s = std::sqrt(1 + (m[10] - (m[0] + m[5]))), scale = .5f / s;
  return {(m[2] + m[8]) * scale, (m[6] + m[9]) * scale, s * .5f,
          difference.z * scale};
}

// 主动作点积必须保留原单精度配对顺序。接近单位值时，一位舍入差就会改变复制分支。
float QuaternionDot(Quaternion a, Quaternion b) {
  return (a.w * b.w + a.z * b.z) + (a.y * b.y + a.x * b.x);
}

// 1A6440 把非单位四元数转为纯旋转，2 / n 先按双精度计算。零四元数保持单位阵。
Mat QuaternionMatrix(Quaternion q) {
  const float n = QuaternionDot(q, q);
  const float scale = n > 0 ? static_cast<float>(2.0 / n) : 0.f;
  const float x = q.x * scale, y = q.y * scale, z = q.z * scale;
  return Basis({1 - (q.z * z + q.y * y), q.x * y + q.w * z, q.x * z - q.w * y},
               {q.x * y - q.w * z, 1 - (q.z * z + q.x * x), q.y * z + q.w * x},
               {q.x * z + q.w * y, q.y * z - q.w * x, 1 - (q.y * y + q.x * x)});
}

// 2F3393–2F343E 先钳制余弦再开方。超程时两段共线，手臂和腿的弯曲符号相反。
Mat Bend(double cosine, int sign) {
  double d = std::clamp(cosine, -1., 1.);
  float c = static_cast<float>(d);
  float s = static_cast<float>(sign * std::sqrt(1 - d * d));
  return Basis({c, s, 0}, {-s, c, 0}, {0, 0, 1});
}

// 辅助骨使用的单圈折返，保持原实现对 ±π 的边界取值。
float Wrap(float angle) {
  if (angle >= kPi)
    return angle - 2 * kPi;
  if (angle <= -kPi)
    return angle + 2 * kPi;
  return angle;
}

// 2F3F60 的方向辅助骨。方向或构造出的垂直轴退化时沿用单位旋转。
Mat Align(Vec direction, bool y_axis) {
  if (Length2(direction) <= 1e-6f)
    return Identity();
  Vec u = Unit(direction);
  auto [x, y, z] = u;
  Vec w = y_axis ? Vec{-x * z, -z * (y + 1), x * x + y * y + y}
                 : Vec{-z * (x + 1), -y * z, x * x + y * y + x};
  if (Length2(w) <= 1e-6f)
    return Identity();
  w = Unit(w);
  return y_axis ? Basis(Cross(u, w), u, w) : Basis(u, Cross(w, u), w);
}

}  // namespace

Mat Rotation(Vec v) {
  float sx = std::sin(v.x), cx = std::cos(v.x);
  float sy = std::sin(v.y), cy = std::cos(v.y);
  float sz = std::sin(v.z), cz = std::cos(v.z);
  return Basis({cz * cy, sz * cy, -sy},
               {cz * sy * sx - sz * cx, sz * sy * sx + cz * cx, cy * sx},
               {cz * sy * cx + sz * sx, sz * sy * cx - cz * sx, cy * cx});
}

Vec Angles(const Mat& m) {
  float y = std::asin(std::clamp(-m[2], -1.f, 1.f));
  if (std::abs(m[2]) >= .999999f)
    return {0, y, std::atan2(m[9], m[5]) * (m[2] <= 0 ? 1.f : -1.f)};
  return {std::atan2(m[6], m[10]), y, std::atan2(m[1], m[0])};
}

Mat Mix(const Mat& a, const Mat& b, float weight) {
  if (weight <= 0)
    return a;
  if (weight >= 1)
    return b;
  auto u = Quat(a), v = Quat(b);
  float cosine = u.x * v.x + u.y * v.y + u.z * v.z + u.w * v.w;
  float left = 1 - weight, right = weight;
  if (std::abs(cosine) < .999999f) {
    float omega = std::acos(std::abs(cosine));
    float inv = 1 / std::sin(omega);
    left = std::sin(omega * left) * inv;
    right = std::sin(omega * right) * inv;
  }
  if (cosine < 0)
    right = -right;
  float x = left * u.x + right * v.x, y = left * u.y + right * v.y;
  float z = left * u.z + right * v.z, w = left * u.w + right * v.w;
  float k = 2 / (x * x + y * y + z * z + w * w);
  return Basis(
      {1 - k * (y * y + z * z), k * (x * y + w * z), k * (x * z - w * y)},
      {k * (x * y - w * z), 1 - k * (x * x + z * z), k * (y * z + w * x)},
      {k * (x * z + w * y), k * (y * z - w * x), 1 - k * (x * x + y * y)});
}

// 1A7BB0 的零夹角判定发生在点积舍入之后。此时复制第二个旋转，不能改成小角度线性过渡。
Mat CrossRotation(const Mat& a, const Mat& b, float t) {
  auto first = Quat(a), second = Quat(b);
  float cosine = QuaternionDot(first, second);
  if (cosine < 0) {
    second = {-second.x, -second.y, -second.z, -second.w};
    cosine = -cosine;
  }
  float angle = std::acos(std::min(1.f, cosine));
  if (!angle)
    return QuaternionMatrix(second);
  float factor = 1 / std::sin(angle);
  float left = std::sin((1 - t) * angle) * factor,
        right = std::sin(t * angle) * factor;
  Quaternion q{
      left * first.x + right * second.x, left * first.y + right * second.y,
      left * first.z + right * second.z, left * first.w + right * second.w};
  // 1A7E40 乘模平方的倒数。转回矩阵时会抵消整体倍率，仍需保留这一步的舍入。
  if (float n = QuaternionDot(q, q); n != 0) {
    float inv = 1 / n;
    q = {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
  }
  return QuaternionMatrix(q);
}

Pose::Pose() {
  local.fill(Identity());
  world.fill(Identity());
}

// 2F2EEB 在 CMN 空间只求一次主动作，先保留未绑定的辅助骨占位。
// 446060 把根的四段旋转折到节点 0，避免第二遍沿父链重复旋转。
void Pose::Primary(const Skeleton& bank, const Values& values,
                   float reach_cap) {
  for (std::size_t i = 0; i < bank.controls.size(); ++i) {
    auto& c = bank.controls[i];
    int j = c.node;
    if (c.auxiliary) {
      world[j] = Identity();
      continue;
    }
    Mat parent = c.parent < 0 ? Identity() : world[c.parent];
    auto shift = c.type == 2 || c.type == 3 ? Read(values, c.offset)
                                            : bank.positions[c.position];
    translations[i] = shift;
    local[j] = c.type == 2
                   ? Identity()
                   : Rotation(Read(values, c.offset + (c.type >= 3 ? 3 : 0)));
    world[j] = Place(parent, local[j], shift);
    if (c.type >= 4) {
      SolveChain(bank, c, Read(values, c.offset), reach_cap);
      Advance(bank, c);
    }
  }
  for (int j = 1; j <= 3; ++j) {
    local[0] = Mul(local[0], local[j]);
    local[j] = Identity();
  }
}

namespace {

// 2F3080 按原始目标距离判断折叠，再沿局部 +X 建立朝向。即使 Z 不为零，
// XY 投影长度不超过 1e-6 米时也沿用单位朝向，仍保留距离供后续求角。
struct Aim {
  Mat rotation;
  double distance;
  bool folded;
};

// 目标和可选肘方向点处在 CMN 空间，输出为链根局部旋转。
Aim AimAt(const Mat& root, Vec goal, const Mat* pole) {
  // 用双精度保留目标到局部空间的投影和距离。接近伸直时，提前量化会改变
  // 肘角以及下一步 Cross 对极小夹角的分支判断。最终局部矩阵仍存单精度。
  const double dx = double(goal.x) - root[12];
  const double dy = double(goal.y) - root[13];
  const double dz = double(goal.z) - root[14];
  const auto component = [&](int i) {
    return root[i] * dx + root[i + 1] * dy + root[i + 2] * dz;
  };
  const double x = component(0), y = component(4), z = component(8);
  double h2 = x * x + y * y, d2 = h2 + z * z;
  bool folded = d2 <= 1e-6;
  double d = std::sqrt(d2);
  Mat aim = Identity();
  if (!folded && h2 > 1e-12) {
    double h = std::sqrt(h2);
    Vec direction{float(x / d), float(y / d), float(z / d)};
    Vec side{float(-y / h), float(x / h), 0};
    aim = Basis(direction, side, Cross(direction, side));
  }
  if (pole) {
    // 极向点在目标轴法平面的投影定义局部 +Y，退化时不附加扭转。
    Vec p = InFrame(Mul(root, aim), Pos(*pole));
    double py = p.y, pz = p.z, r2 = py * py + pz * pz;
    if (r2 > 1e-12) {
      double r = std::sqrt(r2);
      float co = float(py / r), si = float(pz / r);
      aim = Mul(aim, Basis({1, 0, 0}, {0, co, si}, {0, -si, co}));
    }
  }
  return {aim, d, folded};
}
}  // namespace

// 胸和头仅使用指向。四肢再求相对于第一段的肘膝转角，不把它当成绝对朝向。
void Pose::SolveChain(const Skeleton& bank, const Control& c, Vec goal,
                      float reach_cap) {
  int j = c.node;
  auto [aim, d, folded] =
      AimAt(world[j], goal, c.pole >= 0 ? &world[c.pole] : nullptr);
  if (c.type == 4) {
    local[j + 1] = aim;
    return;
  }
  double a = bank.positions[c.position + 1].x,
         b = bank.positions[c.position + 2].x;
  // 异常链长不得参与余弦定理，保留有效朝向，避免 NaN 传播到手腕和手指。
  if (!(a > 1e-7) || !(b > 1e-7) || !std::isfinite(a) || !std::isfinite(b)) {
    local[j + 1] = aim;
    local[j + 2] = Identity();
    return;
  }
  // 2F3080 在退化判定之后处理可选限幅。原版逐帧上限的来源仍未确定，
  // 播放默认只用真实骨长，保留完全伸直的解。
  if (reach_cap > 1e-4f)
    d = std::min(d, (a + b) * reach_cap);
  int sign = c.type == 5 ? 1 : -1;
  double first = folded ? 1 : (d * d + a * a - b * b) / (2 * a * d);
  double hinge = folded ? -1 : (d * d - a * a - b * b) / (2 * a * b);
  local[j + 1] = Mul(aim, Bend(first, sign));
  local[j + 2] = Bend(hinge, -sign);
}

void Pose::Advance(const Skeleton& bank, const Control& c) {
  int j = c.node;
  world[j + 1] = Mul(world[j], local[j + 1]);
  world[j + 2] = Place(world[j + 1], local[j + 2],
                       {bank.positions[c.position + 1].x, 0, 0});
  if (c.type > 4)
    world[j + 3] = Place(world[j + 2], Identity(),
                         {bank.positions[c.position + 2].x, 0, 0});
}

// 44C510 / 44C680 的 Cross 保留新链基座，混合两层的合成方向后再移除新基座。
// 控制 5 和 165 还需补偿根旋转，避免胸腰随动作切换二次旋转。
void Pose::Blend(const Skeleton& bank, const Pose& prior, float weight) {
  if (weight <= 0)
    return;
  const auto& a = prior.local;
  float t = 1 - std::clamp(weight, 0.f, 1.f);
  Mat ua = Mul(a[0], a[4]), ub = Mul(local[0], local[4]);
  local[0] = CrossRotation(a[0], local[0], t);
  local[4] = CrossRotation(a[4], local[4], t);
  auto inv = TransposeRotation(Mul(local[0], local[4]));
  for (std::size_t i = 0; i < bank.controls.size(); ++i) {
    auto& c = bank.controls[i];
    if (c.auxiliary)
      continue;
    int j = c.node;
    if (c.type == 2 || c.type == 3)
      translations[i] = prior.translations[i] * (1 - t) + translations[i] * t;
    else if (c.type >= 4) {
      if (c.type > 4)
        local[j + 2] = CrossRotation(a[j + 2], local[j + 2], t);
      Mat aim;
      if (i == 5) {
        // 胸部先乘各自的根与基座，再乘指向，沿用 44C680 的运算顺序。
        const Mat first_a = Mul(Mul(ua, a[j]), a[j + 1]);
        const Mat first_b = Mul(Mul(ub, local[j]), local[j + 1]);
        aim = Mul(inv, CrossRotation(first_a, first_b, t));
      } else {
        aim =
            CrossRotation(Mul(a[j], a[j + 1]), Mul(local[j], local[j + 1]), t);
      }
      local[j + 1] = Mul(TransposeRotation(local[j]), aim);
    } else if (i == 165)
      local[j] = Mul(inv, CrossRotation(Mul(ua, a[j]), Mul(ub, local[j]), t));
    else if (i > 4)
      local[j] = CrossRotation(a[j], local[j], t);
  }
}

void Pose::Rebuild(const Skeleton& target) {
  Rebuild(target, 0, int(target.controls.size()));
}

// 2F35A0 只重放已解出的局部角，沿目标骨架的父序推进，换人时不再重跑 IK。
void Pose::Rebuild(const Skeleton& target, int first, int end) {
  for (int i = first; i < end; ++i) {
    const auto& c = target.controls[i];
    int j = c.node;
    auto parent = c.parent < 0 ? Identity() : world[c.parent];
    auto shift = c.type == 2 || c.type == 3 ? translations[i]
                                            : target.positions[c.position];
    if (c.auxiliary) {
      auto frame = Mul(parent, Translate(shift));
      local[j] = Derived(int(i), frame);
      world[j] = Mul(frame, local[j]);
    } else {
      world[j] = Place(parent, local[j], shift);
      if (c.type >= 4)
        Advance(target, c);
    }
  }
}

// 2F3B50 和 2F3F60 的辅助控制。i 属于 185 项控制表，矩阵下标属于含端点的
// 201 节点表。肩部扭转按两节依次分配，肘膝辅助骨只取铰链角的一半。
Mat Pose::Derived(int i, const Mat& frame) const {
  if (i == 18 || i == 22) {
    auto eye = Angles(local[i + 3]);
    return Rotation({-eye.x, -.5f * eye.y, 0});
  }
  if (i == 98) {
    float z = Angles(Mul(local[12], local[13])).z;
    return RotY(((z < -kPi / 2 ? z + 2 * kPi : z) - kPi / 2) * .2f);
  }
  if (i == 127 || i == 160 || i == 171 || i == 175) {
    int hinge = i == 127 ? 108 : i == 160 ? 144 : i == 171 ? 180 : 187;
    return RotZ(.5f * Angles(local[hinge]).z);
  }
  if (i == 176 || i == 179)
    return Align(-InFrame(frame, Pos(world[i == 176 ? 180 : 187])), true);
  if (i == 177 || i == 178 || i == 180 || i == 181) {
    auto thigh = Angles(local[i < 179 ? 178 : 185]);
    return RotY(Wrap(thigh.x + thigh.y) * .333f);
  }
  if (i == 182)
    return Align(InFrame(frame, Pos(world[9])), true);
  if (i == 183 || i == 184) {
    float weight = i == 183 ? 1.f / 3 : 2.f / 3;
    return RotY(weight * Angles(local[5]).y +
                (1 - weight) * Angles(local[175]).y);
  }
  float sign = i < 137 ? 1.f : -1.f;
  int id = sign > 0 ? i : i - 33;
  constexpr float rad = kPi / 180;
  switch (id) {
    case 104:
      return RotZ(-9 * rad);
    case 108:
      return Rotation(Vec{-8 * sign, 0, 16} * rad);
    case 112:
      return RotZ(9 * rad);
    case 116:
      return RotZ(-rad);
    case 120:
      return Rotation(Vec{75 * sign, 12 * sign, -24} * rad);
    case 124:
    case 125:
    case 126: {
      float roll = Angles(local[sign > 0 ? 110 : 146]).x;
      return RotX(id == 124 ? roll : Wrap(roll) * .333f);
    }
    case 128:
      return Identity();
    case 129:
      return Align(InFrame(frame, Pos(world[sign > 0 ? 108 : 144])), false);
    case 130:
    case 131: {
      Vec ref = InFrame(frame, Pos(world[sign > 0 ? 135 : 171]));
      float angle =
          ref.y * ref.y + ref.z * ref.z > 1e-12f ? std::atan2(ref.z, ref.y) : 0;
      return RotX(angle * (id == 130 ? .333f : .5f));
    }
    default:
      throw std::runtime_error("Unknown auxiliary bone " + std::to_string(i));
  }
}

}  // namespace anydiva::mot
