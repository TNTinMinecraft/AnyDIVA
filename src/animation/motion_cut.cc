#include <algorithm>
#include <cmath>
#include <numbers>

#include "animation/motion_internal.h"

namespace anydiva::mot {
using rig::Length2;
using rig::Mul;
using rig::Pos;

namespace {
// 单位为每步米。只有位移明显超过两侧相邻步时才识别为跳变，
// 让持续高速移动的载体和普通曲线继续按真实的小数帧采样。
bool IsolatedShift(Vec prior, Vec delta, Vec next) {
  const float threshold =
      std::max({.16f * .16f, 4 * Length2(prior), 4 * Length2(next)});
  return Length2(delta) > threshold;
}

// 分成两步的离散摆位。两步都要明显快于两侧，且中间折返或进入和离开时都反向。
// 双侧反向要求存在真实的高速载体，避免把静止键的浮点抖动误当作反向运动。
bool ReversedPair(Vec before, Vec first, Vec second, Vec after) {
  if (!IsolatedShift(before, first, after) ||
      !IsolatedShift(before, second, after))
    return false;
  if (rig::Dot(first, second) < 0)
    return true;
  return Length2(before) > .16f * .16f && Length2(after) > .16f * .16f &&
         rig::Dot(before, first) < 0 && rig::Dot(second, after) < 0;
}

// 仅在相交的那个脚本边界保持左端姿态。另一半继续沿用作者给定的曲线和切线。
bool OuterJump(const Clip& clip, double first, double step, bool boundary) {
  const Vec left = clip.OuterPosition(first),
            right = clip.OuterPosition(first + step);
  const Vec delta = right - left;
  if (Length2(delta) <= .16f * .16f)
    return false;
  const Vec prior = left - clip.OuterPosition(first - step);
  const Vec end = clip.OuterPosition(first + 2 * step), next = end - right;
  if (IsolatedShift(prior, delta, next))
    return true;
  if (!boundary)
    return false;
  if (first >= step && first + 3 * step < clip.frames &&
      ReversedPair(prior, delta, next,
                   clip.OuterPosition(first + 3 * step) - end))
    return true;
  return first >= 2 * step && first + 2 * step < clip.frames &&
         ReversedPair(clip.OuterPosition(first - step) -
                          clip.OuterPosition(first - 2 * step),
                      prior, delta, next);
}

// 欧拉角在相邻键之间重置圈数时，两端朝向相近，直接插值却可能把角色翻转半周。
// 先排除普通旋转与连续多步旋转，再用真实曲线中点验证。相对旋转的迹小于 1 表示超过直角。
bool WrapsOuterRotation(const Clip& clip, double first, double step) {
  const Vec a = clip.OuterRotation(first), b = clip.OuterRotation(first + step);
  const Vec delta = b - a;
  if (std::max({std::abs(delta.x), std::abs(delta.y), std::abs(delta.z)}) <=
      std::numbers::pi_v<float>)
    return false;
  if (Length2(delta) <=
      4 * std::max(Length2(a - clip.OuterRotation(first - step)),
                   Length2(clip.OuterRotation(first + 2 * step) - b)))
    return false;
  const Mat left = Rotation(a), right = Rotation(b);
  if (rig::RotationTrace(left, right) <= 1.f)
    return false;
  const Mat mid = Rotation(clip.OuterRotation(first + step * .5));
  return rig::RotationTrace(left, mid) < 1.f &&
         rig::RotationTrace(mid, right) < 1.f;
}

// 在 CMN 空间重建单个挂点，外层变换在主关节之外。只供脚本切换附近判别，
// 不使用演员的相机、目线和物理反馈，避免一次时间查询改变另一次采样结果。
Mat HeadAt(const Clip& clip, const Skeleton& skeleton, int head, double frame) {
  Values values;
  clip.Sample(frame, values);
  Pose pose;
  pose.Primary(skeleton, values);
  const Mat outer =
      Mul(rig::Translate(Read(values, 576)), Rotation(Read(values, 579)));
  return Mul(outer, pose.world[head]);
}
}  // namespace

bool StraddlesCut(const Clip& clip, const Skeleton& skeleton, double first,
                  double step, bool boundary) {
  if (!(step > 0) || first < 0 || first >= clip.frames - 1)
    return false;
  // 某些演员在同一片段内移动到场外等待下一镜，没有单独的换动作指令。
  if (OuterJump(clip, first, step, boundary))
    return true;
  if (WrapsOuterRotation(clip, first, step))
    return true;
  return (boundary || clip.MayCutAtHead(first, step)) &&
         IsolatedHeadJump(clip, skeleton, first, step, boundary);
}

bool IsolatedHeadJump(const Clip& clip, const Skeleton& skeleton, double first,
                      double step, bool marked) {
  if (!(step > 0) || first < 0 || first >= clip.frames - 1)
    return false;
  const int head = skeleton.Find("j_kao_wj");
  if (head < 0)
    return false;
  const Mat a = HeadAt(clip, skeleton, head, first),
            b = HeadAt(clip, skeleton, head, first + step);
  const float trace = rig::RotationTrace(a, b);
  const float turn = 1 + 2 * std::cos(.285f);
  const float required = marked ? turn : 1 + 2 * std::cos(.57f);
  if (!marked && trace >= required && Length2(Pos(b) - Pos(a)) <= .16f * .16f)
    return false;
  // 挂点变化用位移和旋转弦长中较大的一项表示。小于半个常规限值的变化仍由惯性处理。
  // 只在已确认的脚本边界使用较低门槛，且要求变化量超过两侧运动的四倍。
  auto change = [turn](const Mat& x, const Mat& y) {
    return std::max(Length2(Pos(x) - Pos(y)) / (.16f * .16f),
                    (3.f - rig::RotationTrace(x, y)) / (3.f - turn));
  };
  const float middle = change(a, b);
  if (middle <= .25f)
    return false;
  const Mat before = HeadAt(clip, skeleton, head, first - step);
  const Mat after = HeadAt(clip, skeleton, head, first + 2 * step);
  if (marked && first >= step && first + 2 * step < clip.frames &&
      middle > 16.f * std::max(change(before, a), change(b, after)))
    return true;
  if (IsolatedShift(Pos(a) - Pos(before), Pos(b) - Pos(a), Pos(after) - Pos(b)))
    return true;
  // 两侧转角还须小于中间步的一半。用 tr(R)=1+2cos(θ) 比较半角，
  // 避免匀速转头恰好穿过角阈值时将其中一个子帧误判为跳切。
  const float stable = std::max(turn, 1 + std::sqrt(std::max(0.f, trace + 1)));
  return trace < required && rig::RotationTrace(before, a) > stable &&
         rig::RotationTrace(b, after) > stable;
}

void FollowCarrier(const Clip& clip, double first, double display, double step,
                   Values& values) {
  if (!(step > 0) || display <= first || display >= first + step)
    return;
  const Vec a = Read(values, 576), b = clip.OuterPosition(first + step);
  const Vec delta = b - a;
  if (Length2(delta) < 1.e-12f)
    return;
  // 位移和转身可以独立打键。以两侧的速度向量校验连续性，不能只比较距离，
  // 否则等长的往返瞬移也会被当作匀速。保留原始曲线及切线，不自行线性补点。
  const float tolerance = Length2(delta) * .25f * .25f;
  if (Length2((a - clip.OuterPosition(first - step)) - delta) > tolerance ||
      Length2((clip.OuterPosition(first + 2 * step) - b) - delta) > tolerance)
    return;
  const Vec carried = clip.OuterPosition(display);
  values[576] = carried.x;
  values[577] = carried.y;
  values[578] = carried.z;
}
}  // namespace anydiva::mot
