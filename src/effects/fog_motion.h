#ifndef ANYDIVA_SRC_EFFECTS_FOG_MOTION_H_
#define ANYDIVA_SRC_EFFECTS_FOG_MOTION_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "animation/motion.h"
#include "animation/rig_math.h"

namespace anydiva::weather_detail {

// 环雾在每个 60 Hz 步末检测单轴越界，越界直接移到另一端，丢弃过冲。
// 解析首个触边步和后续周期，跳转不会依赖此前采样次数。frame 的小数部分作步间插值。
inline float FogAxis(float start, float speed, float limit, double frame) {
  if (!speed)
    return start;
  double edge = std::copysign(limit, speed);
  double first = std::floor((edge - start) * 60 / speed) + 1;
  if (frame < first)
    return float(start + speed * (frame / 60));
  double period = std::floor(2 * edge * 60 / speed) + 1;
  return float(-edge + speed * (std::fmod(frame - first, period) / 60));
}

/// 原版每步最多使用两个角色、各五个骨骼。位置为世界坐标，半径为世界单位。
struct FogForce {
  rig::Vec center;
  float radius{}, strength{};
};

struct FogBurst {
  int tick{};
  std::array<FogForce, 10> forces{};
  int size{};

  // 仅收集一次更新的接触。不可见角色和缺失姿态由上层剔除。
  void Add(rig::Vec p, float radius, float strength) {
    if (size < int(forces.size()))
      forces[size++] = {p, radius, strength};
  }
};

struct FogSample {
  float x, z, opacity;
};

/// 一个雾点的最近受力状态。静止段保持锚点，解析风速和回绕，避免跳转按帧更新全部 2,000 点。
struct FogParticle {
  float x{}, z{}, vx{}, vz{};
  float impulse_x{}, impulse_z{}, opacity = 1;
  int tick{};

  // 只有仍受冲量或透明度尚未恢复的点才逐步积分。先移动、再以 3/s 衰减、最后扣除透明度。
  // 低于 1e−5 的尾速按零处理，主动舍弃原实现可能残留的极小漂移。
  void Settle(int target, float limit) {
    constexpr float dt = 1.f / 60;
    while (tick < target && (impulse_x || impulse_z || opacity < 1)) {
      ++tick;
      x += (vx + impulse_x) * dt;
      z += (vz + impulse_z) * dt;
      if (std::abs(x) > limit)
        x = -std::copysign(limit, x);
      if (std::abs(z) > limit)
        z = -std::copysign(limit, z);
      bool active =
          std::abs(impulse_x) > 1.e-5f || std::abs(impulse_z) > 1.e-5f;
      impulse_x = std::abs(impulse_x) > 1.e-5f ? impulse_x * (1 - 3 * dt) : 0;
      impulse_z = std::abs(impulse_z) > 1.e-5f ? impulse_z * (1 - 3 * dt) : 0;
      if (active)
        opacity = std::max(
            0.f,
            opacity - (impulse_x * impulse_x + impulse_z * impulse_z) * dt);
      else
        opacity = std::min(1.f, opacity + 2 * dt);
    }
  }

  // 查询不早于上一次调用的帧。静止段只做位置查询，不频繁舍入或改变回绕相位。
  FogSample At(int target, double frame, float limit) {
    Settle(target, limit);
    double delta = std::max(0., frame - tick);
    return {FogAxis(x, vx + impulse_x, limit, delta),
            FogAxis(z, vz + impulse_z, limit, delta), opacity};
  }

  // 0x3E05E0 以更新前的位置计算同一帧的所有径向力。Y 固定为 0.5，垂直分量不积累。
  void Apply(const FogBurst& burst, float limit) {
    int before = burst.tick - 1;
    auto origin = At(before, before, limit);
    float ax = 0, az = 0;
    for (int i = 0; i < burst.size; ++i) {
      const auto& f = burst.forces[i];
      auto d = rig::Vec{origin.x, .5f, origin.z} - f.center;
      float d2 = rig::Length2(d);
      if (d2 > (f.radius + 1) * (f.radius + 1))
        continue;
      if (d2 < 1.e-5f) {
        ax += f.strength;
        continue;
      }
      float amount = f.strength * std::min(1.f, 1.f / d2) / std::sqrt(d2);
      ax += d.x * amount;
      az += d.z * amount;
    }
    if (!ax && !az)
      return;
    tick = before;
    x = origin.x;
    z = origin.z;
    impulse_x += ax;
    impulse_z += az;
  }
};

/// 只从原始 MOT 提取环雾的作用点，不使用水花碰撞体的半径、局部偏置或角色屏幕位置。
class FogActor {
  MotionPlayer player_;
  std::array<int, 5> nodes_{};
  std::array<rig::Vec, 5> previous_{};
  bool valid_{};

 public:
  // 0x3DFD74 紧凑骨架编号依次为 182、176、105、140、0。按名称映射到 201 节点骨架。
  FogActor(const Rom& rom, const Song& song, const ChartTimeline& timeline,
           int slot, const std::string& outfit)
      : player_(rom, song, timeline, slot, outfit.substr(0, 3)) {
    constexpr std::array names{"kl_toe_r_wj", "kl_toe_l_wj", "kl_te_l_wj",
                               "kl_te_r_wj", "n_hara_cp"};
    for (size_t i = 0; i < nodes_.size(); ++i) {
      nodes_[i] = player_.Find(names[i]);
      if (nodes_[i] < 0)
        throw std::runtime_error("Missing fog contact bone");
    }
  }

  // 连续可见且非首帧才估算速度。四肢速度至少 10 世界单位/秒，腰从 0.2 以上下穿时另发冲量。
  void Sample(double seconds, FogBurst& burst) {
    if (!player_.Sample(seconds) || player_.opacity <= 0) {
      valid_ = false;
      return;
    }
    for (size_t i = 0; i < nodes_.size(); ++i) {
      auto p = rig::TransformPoint(
          player_.model, rig::TransformPoint(player_.world[nodes_[i]], {}));
      if (valid_ && burst.tick) {
        if (i + 1 == nodes_.size()) {
          if (previous_[i].y >= .2f && p.y < .2f)
            burst.Add(p, 2, 2.2f);
        } else {
          float speed = rig::Length(p - previous_[i]) * 60;
          if (speed >= 10)
            burst.Add(p, .5f, .01f * std::min(speed, 100.f));
        }
      }
      previous_[i] = p;
    }
    valid_ = true;
  }
};

/// 单一阵容的动作采样器和稀疏事件缓存。长期借用的 ROM、曲目、谱面由演出持有。
class FogTrack {
  const Rom& rom_;
  const Song& song_;
  const ChartTimeline& timeline_;
  std::mutex guard_;
  std::vector<FogActor> actors_;
  std::vector<FogBurst> events_;
  std::vector<FogParticle> points_;
  double cut_{};
  int scanned_ = -1, displayed_ = -1;
  size_t next_{};
  int errors_{};

  // 只向前采尚未遍历的 MOT 帧，倒退时复用本场事件。首帧初始化骨骼历史，不触发冲量。
  void Scan(double start, int target) {
    if (scanned_ < 0 || cut_ != start) {
      cut_ = start;
      scanned_ = displayed_ = -1;
      events_.clear();
    }
    while (scanned_ < target) {
      FogBurst burst;
      burst.tick = ++scanned_;
      for (auto& actor : actors_)
        actor.Sample(start + scanned_ / 60., burst);
      if (burst.size)
        events_.push_back(burst);
    }
  }

 public:
  // 0x3E0251 仅检查第 0 和第 1 个演出位置。某个演员数据异常时其余角色仍能产生冲量。
  FogTrack(const Rom& r, const Song& s, const ChartTimeline& tl,
           const std::map<int, std::string>& cast)
      : rom_(r), song_(s), timeline_(tl) {
    for (const auto& [slot, outfit] : cast)
      if (slot == 0 || slot == 1) {
        try {
          actors_.emplace_back(rom_, song_, timeline_, slot, outfit);
        } catch (const std::runtime_error&) {
          ++errors_;
        }
      }
  }

  // 新阵容拥有独立的动作采样器和缓存，不会污染预览前共享的旧状态。
  std::shared_ptr<FogTrack> Recast(
      const std::map<int, std::string>& cast) const {
    return std::make_shared<FogTrack>(rom_, song_, timeline_, cast);
  }

  // 在同一把锁内推进和消费状态，调用者不保留内部雾点引用。超长场次退回静态风场以限制预热。
  template <class Seed, class Emit>
  bool Sample(double start, double frame, int count, float limit, int& skipped,
              Seed seed, Emit emit) {
    std::lock_guard lock(guard_);
    skipped += errors_;
    if (actors_.empty() || frame > 360 * 60)
      return false;
    int target = int(std::floor(frame + 1.e-6));
    Scan(start, target);
    if (displayed_ < 0 || displayed_ > target) {
      points_.clear();
      points_.reserve(count);
      for (int i = 0; i < count; ++i)
        points_.push_back(seed(i));
      next_ = 0;
    }
    while (next_ < events_.size() && events_[next_].tick <= target) {
      for (auto& point : points_)
        point.Apply(events_[next_], limit);
      ++next_;
    }
    displayed_ = target;
    for (auto& point : points_)
      emit(point.At(target, frame, limit));
    return true;
  }
};
}  // namespace anydiva::weather_detail

#endif  // ANYDIVA_SRC_EFFECTS_FOG_MOTION_H_
