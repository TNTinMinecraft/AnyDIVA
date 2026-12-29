#ifndef ANYDIVA_SRC_ANIMATION_RIG_MATH_H_
#define ANYDIVA_SRC_ANIMATION_RIG_MATH_H_

#include <algorithm>
#include <cmath>

#include "scene/scene.h"

namespace anydiva::rig {
// Column vectors, same storage as the scene matrices uploaded to bgfx.
using Mat = SceneMatrix;

struct Vec {
  float x{}, y{}, z{};

  Vec& operator+=(Vec b) {
    x += b.x;
    y += b.y;
    z += b.z;
    return *this;
  }

  Vec& operator-=(Vec b) {
    x -= b.x;
    y -= b.y;
    z -= b.z;
    return *this;
  }

  Vec& operator*=(float f) {
    x *= f;
    y *= f;
    z *= f;
    return *this;
  }

  Vec& operator/=(float f) { return *this *= 1.f / f; }
};

inline Vec operator+(Vec a, Vec b) {
  return a += b;
}

inline Vec operator-(Vec a, Vec b) {
  return a -= b;
}

inline Vec operator-(Vec a) {
  return {-a.x, -a.y, -a.z};
}

inline Vec operator*(Vec a, float f) {
  return a *= f;
}

inline Vec operator*(float f, Vec a) {
  return a *= f;
}

inline Vec operator/(Vec a, float f) {
  return a /= f;
}

inline float Dot(Vec a, Vec b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec Cross(Vec a, Vec b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline float Length2(Vec a) {
  return Dot(a, a);
}

inline float Length(Vec a) {
  return std::sqrt(Length2(a));
}

inline Vec Unit(Vec a, Vec fallback = {}) {
  auto n = Length2(a);
  return n > 1e-16f && std::isfinite(n) ? a / std::sqrt(n) : fallback;
}

inline Vec Lerp(Vec a, Vec b, float t) {
  return a + (b - a) * t;
}

inline Mat Identity() {
  return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

inline Mat Mul(const Mat& a, const Mat& b) {
  Mat m;
  for (int c = 0; c < 16; c += 4)
    for (int r = 0; r < 4; ++r)
      m[c + r] = a[r] * b[c] + a[r + 4] * b[c + 1] + a[r + 8] * b[c + 2] +
                 a[r + 12] * b[c + 3];
  return m;
}

inline Vec Pos(const Mat& m) {
  return {m[12], m[13], m[14]};
}

/// 比较两组关节基向量，忽略角色身高倍率。相对旋转的迹等于 1 + 2 cos(theta)。
inline float RotationTrace(const Mat& a, const Mat& b) {
  float trace = 0;
  for (int i : {0, 4, 8})
    trace +=
        Dot(Unit({a[i], a[i + 1], a[i + 2]}), Unit({b[i], b[i + 1], b[i + 2]}));
  return trace;
}

inline Vec TransformVector(const Mat& m, Vec v) {
  return {m[0] * v.x + m[4] * v.y + m[8] * v.z,
          m[1] * v.x + m[5] * v.y + m[9] * v.z,
          m[2] * v.x + m[6] * v.y + m[10] * v.z};
}

inline Vec TransformPoint(const Mat& m, Vec v) {
  return TransformVector(m, v) + Pos(m);
}

inline Mat Translate(Vec p) {
  auto m = Identity();
  m[12] = p.x;
  m[13] = p.y;
  m[14] = p.z;
  return m;
}

inline Mat Scale(Vec s) {
  auto m = Identity();
  m[0] = s.x;
  m[5] = s.y;
  m[10] = s.z;
  return m;
}

inline Mat Inverse(const Mat& m) {
  Vec x{m[0], m[1], m[2]}, y{m[4], m[5], m[6]}, z{m[8], m[9], m[10]};
  auto u = Cross(y, z), v = Cross(z, x), w = Cross(x, y);
  float det = Dot(x, u);
  if (!std::isfinite(det) || std::abs(det) < 1e-12f)
    return Identity();
  u /= det;
  v /= det;
  w /= det;
  auto t = -Pos(m);
  return {u.x, v.x, w.x, 0, u.y,       v.y,       w.y,       0,
          u.z, v.z, w.z, 0, Dot(u, t), Dot(v, t), Dot(w, t), 1};
}

inline Mat RotX(float a) {
  float c = std::cos(a), s = std::sin(a);
  return {1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1};
}

inline Mat RotY(float a) {
  float c = std::cos(a), s = std::sin(a);
  return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};
}

inline Mat RotZ(float a) {
  float c = std::cos(a), s = std::sin(a);
  return {c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

inline Mat Rotate(Vec axis, float angle) {
  auto [x, y, z] = Unit(axis);
  if (x == 0 && y == 0 && z == 0)
    return Identity();
  float c = std::cos(angle), s = std::sin(angle), d = 1 - c;
  return {c + x * x * d,
          x * y * d + z * s,
          x * z * d - y * s,
          0,
          x * y * d - z * s,
          c + y * y * d,
          y * z * d + x * s,
          0,
          x * z * d + y * s,
          y * z * d - x * s,
          c + z * z * d,
          0,
          0,
          0,
          0,
          1};
}

inline Mat FromTo(Vec a, Vec b) {
  a = Unit(a);
  b = Unit(b);
  Vec axis = Cross(a, b);
  float c = Dot(a, b), s = Length(axis);
  if (s < 1e-7f) {
    if (c >= 0)
      return Identity();
    axis = Cross(a, std::abs(a.x) < .8f ? Vec{1, 0, 0} : Vec{0, 1, 0});
  }
  return Rotate(axis, std::atan2(s, c));
}
}  // namespace anydiva::rig

#endif  // ANYDIVA_SRC_ANIMATION_RIG_MATH_H_
