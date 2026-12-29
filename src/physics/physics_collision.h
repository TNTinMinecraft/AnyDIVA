#ifndef ANYDIVA_SRC_PHYSICS_PHYSICS_COLLISION_H_
#define ANYDIVA_SRC_PHYSICS_PHYSICS_COLLISION_H_

#include <algorithm>
#include <array>
#include <cmath>

#include "animation/rig_math.h"

namespace anydiva::rig::physics_detail {

/// 单个物理步使用的碰撞体。骨骼挂接体由调用方在步首变换到与模拟点相同的坐标系，
/// 固定舞台碰撞体直接使用舞台坐标。所有半径和位置使用同一长度单位。
struct Collider {
  static constexpr float kEps = 1.e-6f;
  // ROM 类型 1–5 依次为球、胶囊、平面、椭球、轴对齐盒。零表示未启用。
  int type{};
  // 胶囊的 a、b 是端点，椭球的是焦点。平面用 a 表示平面上一点，b 为单位法向。
  // 盒子由最小角 a 和尺寸 b 确定，范围是 [a, a+b]。
  Vec a{}, b{}, axis{};
  float radius{}, friction{}, span{}, span2{};

  /// 创建未启用的碰撞体，所有接触测试均返回无接触。
  Collider() = default;

  /// 缓存轴线与长度。挂骨的胶囊或椭球在轴长不足 0.01 时按球处理，
  /// 固定舞台碰撞体传入 bound=false，仅在轴长退化时回退为球。
  Collider(int kind, Vec start, Vec end, float r, float f = 1,
           bool bound = true)
      : type(kind),
        a(start),
        b(end),
        axis(end - start),
        radius(std::max(0.f, r)),
        friction(std::clamp(f, 0.f, 1.f)),
        span(Length(axis)),
        span2(Length2(axis)) {
    // OSG 与 CLS 的原始接触计算都保留法向长度，显示修正仍可使用单位方向。
    if (type == 3) {
      b = Unit(b, {0, 1, 0});
      axis = end;
      span = 1;
      span2 = 1;
    }
    if ((kind == 2 || kind == 4) && (span <= kEps || (bound && span < .01f)))
      type = 1;
  }

  /// 球形点接触。u 从球心指向待测点，r 已含粒子半径，命中时写入向外的位移。
  static bool Sphere(Vec u, float r, Vec& delta) {
    float d2 = Length2(u);
    if (!(r > kEps) || !std::isfinite(d2) || d2 >= r * r)
      return false;
    // 大幅运动后发链粒子可能恰落在球心，沿固定的 X 轴推出以避免零向量归一化。
    if (d2 <= kEps) {
      delta = {r, 0, 0};
      return true;
    }
    delta = u * (r / std::sqrt(d2) - 1);
    return true;
  }

  /// 计算半径为 r 的粒子在位置 p 的接触修正。只在返回 true 时读取 delta。
  /// 此步骤不修改粒子位置，发链约束可先比较多个碰撞体的修正量。
  bool Correction(Vec p, float r, Vec& delta) const {
    float total = radius + r;
    Vec u = p - a;
    switch (type) {
      case 1:
        return Sphere(u, total, delta);
      case 2: {
        float t = std::clamp(Dot(u, axis) / span2, 0.f, 1.f);
        return Sphere(u - axis * t, total, delta);
      }
      case 3: {
        float gap = Dot(u, b) - r;
        if (gap >= 0)
          return false;
        delta = b * (-gap);
        return true;
      }
      case 4: {
        // 两个焦距之和决定等距椭球面，沿法线分配长轴和短轴方向上的误差。
        Vec v = p - b;
        float da = Length(u), db = Length(v), s = .5f * (da + db);
        float c2 = .25f * span2, major = std::sqrt(total * total + c2);
        float minor2 = s * s - c2;
        if (s >= major || da <= kEps || db <= kEps || minor2 <= kEps * kEps)
          return false;
        Vec normal = u / da + v / db;
        float norm = Length(normal);
        if (norm <= kEps)
          return false;
        Vec m = (u + v) * .5f, along = axis / span;
        float x = Dot(m, along), y = Length(m - x * along);
        float dx = x * (major / s - 1),
              dy = y * (total / std::sqrt(minor2) - 1);
        delta = normal * (std::sqrt(dx * dx + dy * dy) / norm);
        return true;
      }
      case 5: {
        // 盒外按各轴超出量分配位移，盒内选择最近的一面退出。
        Vec lo = a - p, hi = p - (a + b);
        float lower[]{lo.x, lo.y, lo.z}, upper[]{hi.x, hi.y, hi.z};
        float distance[3], sign[3], outside[3], d2 = 0;
        int nearest = 0;
        for (int i = 0; i < 3; ++i) {
          if (lower[i] > r || upper[i] > r)
            return false;
          bool use_lower = std::abs(lower[i]) < std::abs(upper[i]);
          distance[i] = use_lower ? lower[i] : upper[i];
          sign[i] = use_lower ? -1.f : 1.f;
          outside[i] = std::max(0.f, distance[i]);
          d2 += outside[i] * outside[i];
          if (distance[i] > distance[nearest])
            nearest = i;
        }
        if (d2 > r * r)
          return false;
        float d[3]{};
        if (d2 > 0) {
          float amount = (r - std::sqrt(d2)) / d2;
          for (int i = 0; i < 3; ++i)
            d[i] = sign[i] * outside[i] * outside[i] * amount;
        } else
          d[nearest] = sign[nearest] * (r - distance[nearest]);
        delta = {d[0], d[1], d[2]};
        return true;
      }
      default:
        return false;
    }
  }

  /// 将一次点接触修正直接累加到当前位置，未接触时保持位置不变。
  bool Push(Vec& p, float r) const {
    Vec d;
    if (!Correction(p, r, d))
      return false;
    p += d;
    return true;
  }

  /// 483310 的五种点测试由 OSG 与 CLS 共用。球心和胶囊轴上不施加位移，
  /// 平面保留原始法向长度。仅命中时输出修正量，可供段测试同时平移两端。
  bool ContactDelta(Vec p, float r, Vec& delta) const {
    if (type == 3) {
      float gap = Dot(p, axis) - Dot(a, axis) - r;
      if (!(gap < 0))
        return false;
      delta = -gap * axis;
      return true;
    }
    if (type != 1 && type != 2)
      return Correction(p, r, delta);
    Vec radial = p - a;
    float d2 = Length2(radial);
    if (type == 2 && span2 > kEps) {
      float q = Dot(radial, axis);
      if (q > span2) {
        radial = p - b;
        d2 = Length2(radial);
      } else if (q >= 0) {
        // 保留原版 0x4838A2 的计算顺序。先求投影后的距离平方，再减轴向量，
        // 否则长胶囊附近的单精度舍入会改变接触阈值的判断。
        float t = q / span2;
        d2 = std::abs(d2 - t * q);
        radial -= axis * t;
      }
    }
    float total = radius + r;
    if (!(d2 > kEps && d2 < total * total))
      return false;
    delta = radial * (total / std::sqrt(d2) - 1);
    return true;
  }

  /// CLS 在每次命中后立即更新位置，下一条记录读取修正后的点。
  bool PushCloth(Vec& p, float r) const {
    Vec delta;
    if (!ContactDelta(p, r, delta))
      return false;
    p += delta;
    return true;
  }

  /// 返回线段 pq 上距目标最近的点。线段退化时使用起点。
  static Vec Closest(Vec p, Vec q, Vec target) {
    Vec dir = q - p;
    float l2 = Length2(dir);
    return l2 <= kEps
               ? p
               : p + dir * std::clamp(Dot(target - p, dir) / l2, 0.f, 1.f);
  }

  /// 求发链线段 pq 上用于胶囊或椭球接触的采样位置，调用方须先筛选碰撞体类型。
  /// 非平行时将轴线投影限制在线段内，近平行时比较两端及轴端点的投影。
  Vec Probe(Vec p, Vec q) const {
    Vec d = q - p;
    if (Length2(Cross(d, axis)) > kEps) {
      float l = Length(d);
      Vec u = d / l, v = axis / span;
      float c = Dot(u, v), denominator = c * c - 1;
      if (denominator < 0)
        return p + u * std::clamp(Dot(a - p, c * v - u) / denominator, 0.f, l);
    }
    Vec best = p;
    float score = Length2(p - Closest(a, b, p));
    auto test = [&](Vec x, Vec y) {
      float cost = Length2(x - y);
      if (cost < score) {
        best = x;
        score = cost;
      }
    };
    test(q, Closest(a, b, q));
    test(Closest(p, q, a), a);
    test(Closest(p, q, b), b);
    return best;
  }

  /// 检测半径为 r 的发链段与球、胶囊或椭球的接触。
  /// 两端施加相同位移，保持线段的方向和长度，其他形状留给逐点约束。
  bool Segment(Vec& p, Vec& q, float r) const {
    if (type != 1 && type != 2 && type != 4)
      return false;
    Vec d;
    if (!Correction(type == 1 ? Closest(p, q, a) : Probe(p, q), r, d))
      return false;
    p += d;
    q += d;
    return true;
  }
};
}  // namespace anydiva::rig::physics_detail

#endif  // ANYDIVA_SRC_PHYSICS_PHYSICS_COLLISION_H_
