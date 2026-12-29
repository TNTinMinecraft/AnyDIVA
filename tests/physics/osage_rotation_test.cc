#include "physics/osage_rotation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <string>

#include "animation/rig_math.h"
#include "physics/osage_scale.h"

namespace {
using namespace anydiva::rig;

constexpr float kPi = std::numbers::pi_v<float>;
constexpr std::array<float, 4> kFree{-kPi, kPi, -kPi, kPi};
constexpr std::array<float, 4> kLimited{-.45f, .45f, -.35f, .35f};

// 失败消息指出几何或速度阶段，不依赖 Release 构建中可能禁用的断言。
void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 对旋转和非等比缩放的父矩阵，区分段首、子骨原点和实际粒子位置。
void Geometry() {
  const Mat frame = Mul(Translate({1, 2, 3}), RotX(.4f));
  const Vec d{.06f, .08f, -.1f};
  for (int order : {0, 1, 2}) {
    const auto r = RotateOsage(frame, TransformVector(frame, d), order);
    Check(!r.clipped && Length(Pos(r.bone) - Pos(frame)) == 0,
          "Rotation moved the segment origin");
    Check(Length(TransformVector(r.bone, {Length(d), 0, 0}) -
                 TransformVector(frame, d)) < 1.e-6f,
          "Local X failed to reconstruct target");
    const Mat expected = order == 1 ? Mul(Mul(frame, RotY(r.y)), RotZ(r.z))
                                    : Mul(Mul(frame, RotZ(r.z)), RotY(r.y));
    Check(r.bone == expected, "Wrong transverse axes");
  }
  const Mat scaled = Scale({2, 1, 1});
  const auto r = RotateOsage(scaled, {1, 1, 0}, 0);
  Check(std::abs(r.z - std::atan2(1.f, 2.f)) < 1.e-6f,
        "Expected basis transpose");

  // 前一粒子处于 x=.25，上一骨矩阵仍从 x=0 推进。等长时不移动粒子。
  auto equal =
      FinishOsageSegment(Identity(), {.25f, 0, 0}, {.5f, 0, 0}, .25f, 0, kFree);
  Check(!equal.short_segment && equal.step == .25f && equal.tip.x == .5f &&
            Pos(equal.next).x == .25f && Pos(equal.rotation.bone).x == 0,
        "Equal-length endpoint was overwritten");
  auto short_span = FinishOsageSegment(Identity(), {.25f, 0, 0}, {.375f, 0, 0},
                                       .25f, 0, kFree);
  Check(short_span.short_segment && short_span.tip.x == .25f,
        "Short segment must advance by the rest length");
  const auto clipped = FinishOsageSegment(Identity(), {}, d, .1f, 0, kLimited);
  Check(clipped.rotation.clipped && clipped.rotation.y == .45f &&
            clipped.rotation.z == .35f && clipped.step == Length(d) &&
            Length(clipped.tip - Pos(clipped.next)) == 0,
        "Clipped overlength segment");
}

// 短段和超长段均以世界长度做判断。世界骨轴带有等比身高时，只在写骨
// 处恢复局部步长。非演员的等比缩放、剪切、非等比和退化变换保持原样。
void ScaledLengths() {
  using physics_detail::HairReference;
  using physics_detail::HairScale;
  using physics_detail::UniformHeight;
  const Vec origin{1, 2, 3};
  for (const float height : {.96f, 1.07f}) {
    const auto model = Mul(Translate(origin), Scale({height, height, height}));
    const float scale = HairScale(model, UniformHeight(model));
    Check(scale == height && HairReference(model, scale) == Translate(origin),
          "Missing physical actor scale");
    Check(HairReference(model, 1.f) == model, "Removed a local bone scale");
    const auto short_span = FinishOsageSegment(
        model, origin, origin + Vec{.1f, 0, 0}, .25f * scale, 0, kFree, scale);
    Check(short_span.short_segment &&
              std::abs(short_span.step - .25f) < 1.e-6f &&
              std::abs(short_span.tip.x - origin.x - .25f * scale) < 1.e-6f,
          "Scaled short segment changed its physical length");
    const auto long_span = FinishOsageSegment(
        model, origin, origin + Vec{.4f, 0, 0}, .25f * scale, 0, kFree, scale);
    Check(!long_span.short_segment &&
              std::abs(long_span.step * scale - .4f) < 1.e-6f &&
              Length(long_span.tip - Pos(long_span.next)) < 1.e-6f,
          "Scaled bone advanced past the unconstrained particle");
    auto shear = model;
    shear[4] = .2f;
    for (const Mat& other :
         {shear, Scale({height, height, 1}), Scale({0, 0, 0})})
      Check(HairReference(other, height) == other,
            "Removed non-actor scale from an attachment");
  }
}

// 覆盖非零历史端点、半步限速、恢复步归零和消除接触后的正常运动。
void Velocity() {
  const auto half = OsageVelocity({.25f, .5f, 0}, {.125f, .5f, 0}, .5f, .75f);
  Check(half.raw.x == .25f && half.damped.x == .1875f &&
            half.limited.x == .2f / 1.5f &&
            Length(half.limited) == half.limited.x,
        "Damping and speed limit order");
  for (float h : {-1.f, 0.f}) {
    const auto v = OsageVelocity({1, 2, 3}, {}, h, 1.f);
    Check(Length2(v.raw) == 0 && Length2(v.limited) == 0,
          "Restore step injected velocity");
  }
  const auto fast = OsageVelocity({.25f, 0, 0}, {}, 2.f, 1.f);
  Check(fast.limited.x == .125f && OsageSpeedLimit(2) == .2f,
        "Unnecessary clamp at large timestep");
}

// 逆向记录的 30 个构造例从单位矩阵开始，旧端点为原点，接触系数为 0.7。
// CSV 以双精度计算，单精度回放仅放宽浮点误差，分支标志必须完全一致。
void Reference(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::string line;
  Check(bool(std::getline(in, line)), "Missing rotation examples");
  int count = 0;
  float error = 0;
  while (std::getline(in, line)) {
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    Vec d, point, velocity;
    int order, limits, clipped, short_segment;
    float h, y, z, step, after_contact, vmax;
    row >> d.x >> d.y >> d.z >> order >> h >> limits >> y >> z >> clipped >>
        short_segment >> step >> point.x >> point.y >> point.z >>
        after_contact >> vmax >> velocity.x >> velocity.y >> velocity.z;
    Check(!row.fail(), "Malformed rotation CSV row");
    const auto r = FinishOsageSegment(Identity(), {}, d, .1f, order,
                                      limits ? kLimited : kFree);
    const auto v = OsageVelocity(r.tip, {}, h, .7f);
    Check(r.rotation.clipped == clipped && r.short_segment == short_segment,
          "Rotation branch flags");
    for (float delta :
         {r.rotation.y - y, r.rotation.z - z, r.step - step,
          Length(r.tip - point), Length(v.damped) - after_contact,
          OsageSpeedLimit(h) - vmax, Length(v.limited - velocity)}) {
      Check(std::abs(delta) < 1.e-6f, "Rotation reference mismatch");
      error = std::max(error, std::abs(delta));
    }
    ++count;
  }
  Check(count == 30, "Incomplete rotation reference");
  std::cout << "Checked " << count << " rotation rows, max error " << error
            << '\n';
}
}  // namespace

// 默认用合成几何独立运行。可选参数为 osage/rotation/examples.csv。
int main(int argc, char** argv) try {
  Geometry();
  ScaledLengths();
  Velocity();
  if (argc > 1)
    Reference(argv[1]);
  std::cout << "OSG rotation tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
