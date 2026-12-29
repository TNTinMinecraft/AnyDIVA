#include "actors/ageage.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>

#include "actors/model.h"
#include "resources/dsc.h"

namespace anydiva {
namespace {
using namespace rig;

constexpr std::string_view kHairName = "mikitm649_atam_atama_149__divskn/";
constexpr const char* kAnchors[] = {"j_tail_l_006_wj", "j_tail_r_006_wj"};
constexpr int kCount = 10, kPeriod = 200, kLifetime = 90;

// 0x4FA72F 按通道选择 0xC13BD0 或 0xC13A10。坐标以米计，旋转为弧度。
// 两侧各有五个发射位置，后五项复用位置和尺寸，但部分自旋方向不同。
struct Source {
  Vec offset;
  float angle, radius, velocity, size;
  std::array<float, 2> spin;
};

constexpr Source kSources[2][5]{
    {
        {{.277f, .04f, .028f}, 4.65f, .115f, .0027f, 1.3f, {.01f, .01f}},
        {{.265f, .04f, -.080f}, 4.25f, .070f, .0025f, 1.4f, {-.01f, -.01f}},
        {{.220f, .04f, .065f}, 4.60f, .119f, .0028f, 1.1f, {.01f, -.02f}},
        {{.175f, .04f, -.105f}, 4.20f, .049f, .0025f, .8f, {.02f, .02f}},
        {{.275f, .04f, -.013f}, 4.30f, .112f, .0025f, .75f, {.01f, .01f}},
    },
    {
        {{.220f, 0, .070f}, 1.70f, .160f, .0028f, 1.1f, {-.02f, .01f}},
        {{.175f, 0, -.067f}, 2.23f, .095f, .0025f, .8f, {.02f, -.02f}},
        {{.277f, 0, -.035f}, 1.80f, .147f, .0025f, .75f, {.01f, -.01f}},
        {{.278f, .01f, .055f}, 1.78f, .170f, .0027f, 1.3f, {-.01f, -.01f}},
        {{.264f, 0, -.040f}, 2.20f, .124f, .0025f, 1.4f, {.01f, .01f}},
    }};

// frame 仅随 OSAGE_STEP 变化。p3 影响发片的漂移与自旋速度，不改变发射间隔。
struct Key {
  double time{}, frame{};
  float drift = 1, step = 1;
  bool opaque{}, visible = true;
  std::size_t
      first{};  // 最近一次预热所在的关键帧，禁止向前跨越该时刻读取历史。

  // 音频时钟独立于渲染帧率，不累计暂停期间经过的墙钟时间。
  double Clock(double seconds) const {
    return frame + std::max(0., seconds - time) * 60. * step;
  }
};

struct Channel {
  Mat bind{};
  std::vector<Key> keys;

  // 同帧命令依次覆盖各自字段。预热执行第 0…199 帧，下一个物理步进入新一轮发射。
  void Update(const AgeAgeCue& cue) {
    auto key = keys.back();
    const bool replace = key.time == cue.time;
    key.frame = key.Clock(cue.time);
    key.time = cue.time;
    if (cue.drift)
      key.drift = *cue.drift;
    if (cue.step)
      key.step = *cue.step;
    if (cue.opaque)
      key.opaque = *cue.opaque;
    if (cue.visible)
      key.visible = *cue.visible;
    if (cue.prewarm) {
      key.frame = kPeriod - 1;
      key.first = keys.size() - (replace ? 1 : 0);
    }
    if (replace)
      keys.back() = key;
    else
      keys.push_back(key);
  }

  // 音频起点前可能存在 DSC 预演。首条 TIME 之前不输出几何。
  const Key* At(double seconds) const {
    auto next = std::upper_bound(
        keys.begin(), keys.end(), seconds,
        [](double time, const Key& key) { return time < key.time; });
    return next == keys.begin() ? nullptr : &*std::prev(next);
  }
};

// 0x4E378C 和 0x4E37B9 指定两侧第六节。先确认实际装备，避免按曲目 ID 给其他发型添加发片。
bool FindAnchors(std::array<Channel, 2>& channels, StageScene& scene,
                 std::span<const Part> parts) {
  bool hair = false;
  std::array<bool, 2> found{};
  for (const auto& part : parts) {
    auto name = std::string_view(scene.batches.at(part.batch).name);
    if (!name.starts_with(kHairName))
      continue;
    hair = true;
    for (const auto& bone : part.bones) {
      for (int side = 0; side < 2; ++side)
        if (bone.key == kAnchors[side]) {
          channels[side].bind = Inverse(bone.inverse_bind);
          found[side] = true;
        }
    }
  }
  if (hair && (!found[0] || !found[1]))
    scene.warnings.emplace_back(
        "MIKITM649: missing tail anchors for AGEAGE_CTRL");
  return found[0] && found[1];
}

// 0x4FA940 起按已存活帧更新。回跳时只需重放本发片的最多 89 步，不从曲首逐帧解算。
// 当前帧的锚点来自 OSG；未缓存完整历史马尾姿态，横向惯性在当前锚点下复算。
Mat CrossTransform(const Channel& channel, const Key& key, const Mat& anchor,
                   int side, int index, int age, double frame) {
  const auto& source = kSources[side][index % 5];
  auto base = Mul(Mul(anchor, Translate(source.offset)), RotX(source.angle));
  base = Mul(base, Translate({0, 0, source.radius}));
  Vec delta{}, filtered{};
  float spin = side == 0 ? -.1f : .1f;
  float size = source.size;
  auto history = &key;
  const auto* first = &channel.keys[key.first];
  const double birth = frame - age;
  while (history > first && history->frame > birth)
    --history;
  for (int n = 1; n <= age; ++n) {
    while (history < &key && (history + 1)->frame <= birth + n)
      ++history;
    const float drift = history->drift;
    if (n > 20)
      spin += source.spin[index / 5] * drift;
    delta.x += n * .0111111f * source.velocity * (2.5f * drift);
    delta.z -= n * .000011f * drift;
    // X、Z 按年龄衰减，Y 直接跟随；贴图渐变和几何收缩使用独立的末段窗口。
    const Vec target = TransformVector(base, delta);
    const float weight = .18f * (1.f - n * n * .0001234f);
    filtered.x += (target.x - filtered.x) * weight;
    filtered.y = target.y;
    filtered.z += (target.z - filtered.z) * weight;
    if (n > 51)
      size *= .98f;
  }
  base[12] += filtered.x;
  base[13] += filtered.y;
  base[14] += filtered.z;
  if (age)
    base = Mul(base, RotZ(spin));
  return Mul(base, Scale({size, size, size}));
}

// 0x4F8214 和 0x4F8357 使用 U 偏移查原始渐隐纹理，不能再给顶点 alpha 乘一次权重。
float FadeOffset(int age, float opacity) {
  const float visible =
      age > 80 ? (kLifetime - age) * .1f : std::min(1.f, age * .15f);
  return 1.f - visible * std::clamp(opacity, 0.f, 1.f);
}

// 将左、右两侧的刚体发片写进各自的动态网格。p2 选择原版复制材质中清掉低两位的版本。
void DrawChannel(StageScene& scene, std::span<Part> parts,
                 const Channel& channel, int side, const PhysicsFrame& pose,
                 double seconds, float opacity) {
  const auto* key = channel.At(seconds);
  const auto joint = pose.skin.find(kAnchors[side]);
  if (!key || !key->visible || joint == pose.skin.end() || !(opacity >= .1f) ||
      !std::isfinite(seconds)) {
    for (const auto& part : parts)
      scene.batches[part.batch].transforms.clear();
    return;
  }
  const auto anchor = Mul(pose.model, Mul(joint->second, channel.bind));
  // DSC 有十万分之一秒的时间量化，靠近 60 Hz 边界时允许半个 tick 的舍入误差。
  const double frame = std::floor(key->Clock(seconds) + .0003);
  const int phase = static_cast<int>(std::fmod(frame, kPeriod));
  for (int i = 0; i < kCount; ++i) {
    auto& part = parts[i];
    auto& batch = scene.batches[part.batch];
    const int start = i * (kPeriod / kCount);
    const int age = (phase - start + kPeriod) % kPeriod;
    if (frame < start || age >= kLifetime) {
      batch.transforms.clear();
      continue;
    }
    part.palette[0] =
        CrossTransform(channel, *key, anchor, side, i, age, frame);
    part.Apply(scene, part.palette, 1.f);
    batch.transparent = part.transparent && !key->opaque;
    auto& flags = batch.material.blend_flags;
    flags = (flags & ~3u) | (key->opaque ? 0u : 1u);
    const float offset = FadeOffset(age, opacity);
    for (auto& v : batch.vertices)
      v.u += offset;
  }
}
}  // namespace

struct AgeAgeEffect::State {
  std::array<Channel, 2> channels;
};

AgeAgeEffect::AgeAgeEffect() = default;
AgeAgeEffect::~AgeAgeEffect() = default;

void AgeAgeEffect::Bind(ModelLoader& loader, StageScene& scene,
                        std::vector<Part>& parts, const ChartTimeline& timeline,
                        int slot) {
  state_.reset();
  costume_count_ = parts.size();
  std::array<Channel, 2> channels;
  if (!FindAnchors(channels, scene, parts))
    return;
  for (auto& channel : channels)
    channel.keys.push_back(Key{-timeline.music_start});
  for (const auto& cue : AgeAgeCues(timeline, slot)) {
    for (int side = 0; side < 2; ++side)
      if (cue.channel == 0 || cue.channel == side + 1)
        channels[side].Update(cue);
  }

  // 0x4FAF00 两侧使用同一个 _01 物件。按一次归档读取多份动态网格，所有贴图仍共享 ROM 键。
  std::vector<PropTrack> requests(2 * kCount);
  for (auto& request : requests) {
    request.uid = "EFFMODULEMIK149_CROSSHAIR_01";
    request.performer = slot;
  }
  auto models = loader.Props(requests);
  if (std::all_of(models.begin(), models.end(),
                  [](const auto& m) { return m.parts.empty(); }))
    return;
  for (auto& model : models) {
    if (model.parts.size() != 1 || !model.joints.empty())
      throw std::runtime_error("Unexpected EFFMODULEMIK149 mesh layout");
    auto& part = model.parts.front();
    auto& batch = scene.batches.at(part.batch);
    batch.name = "effmodulemik149_crosshair_01";
    batch.is_prop = false;
    batch.transforms.clear();
    part.palette.assign(1, Identity());
    parts.push_back(std::move(part));
  }
  state_ = std::make_unique<State>(State{std::move(channels)});
}

void AgeAgeEffect::Sample(StageScene& scene, std::span<Part> parts,
                          const PhysicsFrame& pose, double seconds,
                          float opacity) const {
  if (!state_)
    return;
  if (parts.size() != costume_count_ + 2 * kCount)
    throw std::logic_error("AGEAGE_CTRL mesh mapping changed");
  for (int side = 0; side < 2; ++side) {
    auto meshes = parts.subspan(costume_count_ + side * kCount, kCount);
    DrawChannel(scene, meshes, state_->channels[side], side, pose, seconds,
                opacity);
  }
}

}  // namespace anydiva
