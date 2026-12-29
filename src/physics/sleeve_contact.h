#ifndef ANYDIVA_SRC_PHYSICS_SLEEVE_CONTACT_H_
#define ANYDIVA_SRC_PHYSICS_SLEEVE_CONTACT_H_

#include <array>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>

#include "animation/rig_math.h"
#include "physics/solver_common.h"
#include "resources/rom.h"

namespace anydiva::rig::solver {

// rob_sleeve_data.txt 用模块的服装号（从 1 起算），并非服装部件的索引。
// 仅消费已确认的双侧同心袖口。单侧、偏心和默认记录仍用无附加约束的原解。
inline float SleeveRadius(const Rom& rom, std::string_view outfit) {
  if (outfit.size() < 5 || outfit[3] != ':')
    return 0;
  auto digits = outfit.substr(4);
  digits = digits.substr(0, digits.find_first_of(":+"));
  if (digits.empty())
    return 0;
  int costume{};
  const auto* end = digits.data() + digits.size();
  auto [ptr, ec] = std::from_chars(digits.data(), end, costume);
  if (ec != std::errc{} || ptr != end || costume <= 0)
    return 0;
  const std::string code = Lower(outfit.substr(0, 3));
  float radius = 0;
  for (const auto& path : TablePaths(rom, "rob_sleeve_data.txt")) {
    Parameters table;
    if (!table.Read(path))
      continue;
    const int count =
        static_cast<int>(table.Number("sleeve.length", 0, 0, 8192));
    for (int i = 0; i < count; ++i) {
      const auto prefix = "sleeve." + std::to_string(i) + ".";
      if (table.Name(prefix + "chara") != code ||
          table.Number(prefix + "cos") != static_cast<float>(costume))
        continue;
      radius = 0;
      if (table.Name(prefix + "type") == "lr" &&
          !table.Number(prefix + "is_default") &&
          table.Number(prefix + "cyofs", 1) == 0 &&
          table.Number(prefix + "czofs", 1) == 0) {
        const float r = table.Number(prefix + "radius");
        if (r > 0 && r < 1)
          radius = r;
      }
    }
  }
  return radius;
}

// FT run44b 双侧前臂的观测满足 d + 2L tan(θ) = 2r，d 为未校正的腕距，
// L 为前臂长度。两侧各承担一半，投影到前臂
// 局部 YZ 平面，再沿骨长归一。ZY 顺序保留前臂滚转，不能换成最短弧。
// 返回值为是否已更新肘局部角。调用者负责重建手和辅助骨的累计矩阵。
inline bool SeparateSleeves(float radius, const std::array<Mat, 201>& world,
                            std::array<Mat, 201>& local) {
  if (!(radius > 0))
    return false;
  constexpr std::array<int, 2> kElbows{108, 144};
  const Vec delta = Pos(world[kElbows[0] + 1]) - Pos(world[kElbows[1] + 1]);
  const float depth = radius - .5f * Length(delta);
  if (!(depth > 0))
    return false;
  std::array<Mat, 2> turn;
  for (int side = 0; side < 2; ++side) {
    const int j = kElbows[side];
    const auto& m = world[j];
    const float length = Length(Pos(world[j + 1]) - Pos(m));
    float y = Dot(delta, Vec{m[4], m[5], m[6]});
    float z = Dot(delta, Vec{m[8], m[9], m[10]});
    const float norm = std::sqrt(y * y + z * z);
    // 腕点重合或分离方向沿骨轴时没有唯一的分离平面，保留原姿态。
    if (!(length > 1.e-6f && norm > 1.e-6f))
      return false;
    const float scale = (side == 0 ? depth : -depth) / norm;
    y *= scale;
    z *= scale;
    turn[side] = Mul(RotZ(std::atan2(y, length)),
                     RotY(std::atan2(-z, std::sqrt(length * length + y * y))));
  }
  for (int side = 0; side < 2; ++side) {
    const int j = kElbows[side];
    local[j] = Mul(local[j], turn[side]);
  }
  return true;
}
}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_SLEEVE_CONTACT_H_
