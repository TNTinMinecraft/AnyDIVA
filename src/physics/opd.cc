#include "physics/opd.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "physics/osage_archive.h"
#include "physics/osage_rotation.h"
#include "resources/asset_io.h"
#include "resources/rom.h"

namespace anydiva::rig {
namespace {
namespace fs = std::filesystem;

// 后台换装与当前演员可同时读同一归档。目录按路径和修改时间复用，最近保留 32 份。
std::shared_ptr<const OsageArchive> Directory(const fs::path& path) {
  struct Entry {
    fs::path file;
    fs::file_time_type stamp;
    std::shared_ptr<const OsageArchive> archive;
  };

  static std::mutex mutex;
  static std::list<Entry> recent;
  if (!AssetIsFile(path))
    return {};
  auto stamp = AssetTime(path);
  std::lock_guard lock(mutex);
  for (auto it = recent.begin(); it != recent.end(); ++it) {
    if (it->file != path || it->stamp != stamp)
      continue;
    recent.splice(recent.begin(), recent, it);
    return it->archive;
  }
  auto archive = std::make_shared<OsageArchive>(path);
  recent.push_front({path, stamp, archive});
  if (recent.size() > 32)
    recent.pop_back();
  return archive;
}
}  // namespace

std::shared_ptr<const Opd> Opd::Load(const Rom& rom, const MotionLayer& layer,
                                     std::string_view object, int track_count) {
  if (object.empty() || layer.name.empty() || layer.frames < 2 ||
      layer.motion_id < 0 || track_count <= 0)
    return {};
  std::string name(object);
  for (char& c : name) {
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
    if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_')
      return {};
  }
  try {
    auto archive = Directory(rom.Local("osage_play_data/" + name + ".farc"));
    if (!archive)
      return {};
    auto bytes = archive->Read(name + "_" + layer.name + ".opd");
    return Decode(bytes, layer.motion_id, layer.frames, track_count);
  } catch (const std::runtime_error&) {
    // 可选回放表损坏时回退到实时物理，不能因此隐藏角色。
    return {};
  }
}

std::shared_ptr<const Opd> Opd::Decode(std::span<const std::uint8_t> data,
                                       int motion_id, int expected_frames,
                                       int track_count) {
  if (data.size() < 20 || motion_id < 0 || expected_frames < 2 ||
      expected_frames > 16385)
    return {};
  auto half = [&](std::size_t offset) {
    return int(data[offset]) | (int(data[offset + 1]) << 8);
  };
  auto word = [&](std::size_t offset) {
    return std::bit_cast<std::int32_t>(std::uint32_t(half(offset)) |
                                       (std::uint32_t(half(offset + 2)) << 16));
  };
  int n = word(12), count = half(16);
  if (word(0) != 0 || word(8) != motion_id || n != expected_frames - 1 ||
      count < 1 || count != track_count || n * count > 2000000 ||
      data.size() - 20 < std::size_t(count) * 18)
    return {};
  auto clip = std::make_shared<Opd>();
  clip->tracks_ = count;
  clip->frames_ = n;
  clip->tips_.resize(n * count);
  std::size_t pos = 20;
  auto next = [&] {
    auto raw = std::uint16_t(half(pos));
    pos += 2;
    return int(std::bit_cast<std::int16_t>(raw));
  };
  constexpr float Vec::* axes[] = {&Vec::x, &Vec::y, &Vec::z};
  // X、Y、Z 各自使用稀疏时间索引。标记后的下一个字即使是奇数也表示有符号值。
  for (int channel = 0; channel < count * 3; ++channel) {
    if (data.size() - pos < 4)
      return {};
    int words = half(pos), exponent = half(pos + 2);
    pos += 4;
    if (words < 1 || exponent >= 31 ||
        std::size_t(words) * 2 > data.size() - pos)
      return {};
    int previous = -1;
    float value = 0, scale = 1.f / (1 << exponent);
    auto write = [&](int frame, float v) {
      clip->tips_[frame * count + channel / 3].*axes[channel % 3] = v;
    };
    for (int i = 0; i < words; ++i) {
      int raw = next(), frame = previous + 1;
      if (raw & 1) {
        frame = raw >> 1;
        if (previous < 0 || frame <= previous || ++i >= words)
          return {};
        raw = next();
      }
      if (frame >= n)
        return {};
      float target = raw * scale;
      if (frame > previous + 1) {
        float inv = 1.f / (frame - previous), delta = target - value;
        for (int t = previous + 1; t < frame; ++t)
          write(t, value + (t - previous) * delta * inv);
      }
      write(frame, target);
      previous = frame;
      value = target;
    }
    if (previous != n - 1)
      return {};
  }
  if (pos != data.size())
    return {};
  return clip;
}

// 末帧和首帧之间只回绕右采样，越过片段末尾时整个时钟归零，不保留小数余量。
Opd::Sample Opd::SampleAt(double frame) const {
  float f = static_cast<float>(frame);
  if (!(f >= 0 && f < frames_))
    f = 0;
  int index = int(f);
  return {tracks_ * index, index + 1 == frames_ ? 0 : tracks_ * (index + 1),
          f - index};
}

Vec Opd::Tip(int track, double frame) const {
  if (track < 0 || track >= tracks_)
    throw std::out_of_range("Osage track index");
  auto p = SampleAt(frame);
  return tips_[p.left + track] * (1 - p.weight) +
         tips_[p.right + track] * p.weight;
}

void Opd::SpanPose::Blend(const SpanPose& incoming, float weight) {
  float old = 1 - weight;
  length = length * old + incoming.length * weight;
  y = y * old + incoming.y * weight;
  z = z * old + incoming.z * weight;
}

void Opd::SpanPose::BlendLayer(const SpanPose& incoming, float weight, int mode,
                               SpanPose& snapshot) {
  if (mode == 1 || mode == 3) {
    if (weight == 0)
      snapshot = *this;
    *this = snapshot;
  } else if (mode != 2) {
    return;
  }
  Blend(incoming, weight);
}

Mat Opd::SpanPose::Apply(const Mat& basis) const {
  constexpr float limit = 3.12413931f;
  return Mul(Mul(basis, RotZ(std::clamp(z, -limit, limit))),
             RotY(std::clamp(y, -limit, limit)));
}

float Opd::SpanPose::LocalSpan(const Mat& bone) const {
  // Next 已在世界空间求长。沿未归一化的基列推进时，应只抵消该轴的倍率。
  const float scale2 = Length2({bone[0], bone[1], bone[2]});
  if (!std::isfinite(scale2) || scale2 <= 1.e-12f ||
      std::abs(scale2 - 1.f) <= 1.e-5f)
    return length;
  return length / std::sqrt(scale2);
}

Opd::Cursor Opd::begin(int first, double frame, const Mat& upstream,
                       const Mat& root, int order) const {
  if (first < 0 || first >= tracks_)
    throw std::out_of_range("Osage track index");
  Cursor c;
  c.clip_ = this;
  c.pair_ = SampleAt(frame);
  c.track_ = first;
  c.order_ = order;
  c.upstream_ = upstream;
  c.basis_ = root;
  c.previous_a_ = c.previous_b_ = Pos(root);
  return c;
}

Opd::SpanPose Opd::Cursor::Next() {
  if (!clip_ || track_ >= clip_->tracks_)
    throw std::out_of_range("Osage track ended");
  auto a = TransformPoint(upstream_, clip_->tips_[pair_.left + track_]);
  auto b = TransformPoint(upstream_, clip_->tips_[pair_.right + track_]);
  ++track_;
  const float t = pair_.weight;
  auto p = a * (1 - t) + b * t;
  // 480A99 求向时不传实时铰链限位。临时原点跟随插值点，最终骨链另用混合长度推进。
  const auto rotation = RotateOsage(basis_, p - Pos(basis_), order_);
  basis_ = rotation.bone;
  basis_[12] = p.x;
  basis_[13] = p.y;
  basis_[14] = p.z;
  float span = Length(a - previous_a_) * (1 - t) + Length(b - previous_b_) * t;
  previous_a_ = a;
  previous_b_ = b;
  return {span, rotation.y, rotation.z};
}

}  // namespace anydiva::rig
