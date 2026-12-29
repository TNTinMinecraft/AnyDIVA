#include <random>
#include <set>

#include "actors/props.h"
#include "animation/auto_blink.h"
#include "animation/eye_profile.h"
#include "animation/gaze_track.h"
#include "animation/head_tracking.h"
#include "animation/motion_face_track.h"
#include "animation/motion_internal.h"
#include "resources/asset_io.h"

namespace anydiva::mot {
namespace {

// 局部姿态仅读取指定控制，避免口型片段附带的眼部键覆盖目线。以下均为控制编号。
constexpr int kLids[] = {25, 27, 29, 31, 57, 59, 61, 63, 65, 67, 69, 71,
                         73, 75, 77, 79, 81, 83, 85, 87, 89, 91, 93, 95};
constexpr auto kEyes = GazeTrack::kControls;
constexpr int kMouth[] = {13, 15, 33, 35, 37, 39, 41, 43,
                          45, 47, 49, 51, 53, 55, 97};
// DSC 编号到 rob_cmn_mottbl 公共槽的映射。表情、普通视线和两套编辑视线分别查表。
constexpr int kExpressionSlots[] = {
    11,  15,  57,  19,  23,  25,  29,  33,  37,  41,  45,  49,  53,
    65,  7,   69,  73,  77,  81,  85,  89,  7,   61,  6,   214, 215,
    216, 217, 218, 219, 220, 221, 222, 223, 93,  95,  97,  99,  101,
    103, 105, 107, 109, 111, 113, 115, 117, 119, 121, 123, 125, 127,
    13,  21,  31,  39,  43,  47,  51,  55,  67,  71,  79,  83,  129,
    59,  17,  91,  27,  87,  35,  75,  9,   63,  236, 238, 240, 242};
constexpr int kLook[] = {168, 170, 174, 172, 178, 176, 182, 180, 166, 165,
                         224, 169, 171, 175, 173, 179, 177, 183, 181, 167};
constexpr int kEditLook[] = {167, 167, 169, 171, 173, 175, 179, 183, 177,
                             181, 185, 185, 187, 187, 189, 191, 189, 191,
                             169, 171, 173, 175, 179, 183, 177, 181, 169,
                             171, 173, 175, 179, 183, 177, 181};
constexpr int kNewLook[] = {168, 170, 174, 172, 178, 176,
                            182, 180, 166, 166, 165};
constexpr int kMouthSlots[] = {
    134, 140, 142, 146, 144, 148, 150, 152, 132, 131, 136, 138, 154, 155, 156,
    157, 158, 159, 160, 161, 162, 163, 164, 151, 135, 143, 147, 145, 133, 137,
    139, 141, 149, 153, 244, 245, 246, 247, 248, 249, 250, 251, 252};

// 24DD80 把负数和表外口型都映射到空槽 131。失误例外要在映射后判断。
int MouthSlot(int index) {
  return static_cast<unsigned>(index) < std::size(kMouthSlots)
             ? kMouthSlots[index]
             : 131;
}

constexpr const char* kShapes[] = {"A",
                                   "E",
                                   "O",
                                   "SURPRISE",
                                   "HE",
                                   "SMILE",
                                   "NIYA",
                                   "CHU",
                                   "RESET",
                                   "",
                                   "I",
                                   "U",
                                   "E_DOWN",
                                   "HAMISE",
                                   "HAMISE_DOWN",
                                   "HE_S",
                                   "HERAHERA",
                                   "MOGUMOGU",
                                   "NEKO",
                                   "SAKEBI",
                                   "SAKEBI_L",
                                   "SMILE_L",
                                   "NEUTRAL",
                                   "NIYA_OLD",
                                   "A_OLD",
                                   "O_OLD",
                                   "SURPRISE_OLD",
                                   "HE_OLD",
                                   "RESET_OLD",
                                   "I_OLD",
                                   "U_OLD",
                                   "E_OLD",
                                   "SMILE_OLD",
                                   "CHU_OLD",
                                   "PSP_A",
                                   "PSP_E",
                                   "PSP_O",
                                   "PSP_SURPRISE",
                                   "PSP_NIYA",
                                   "PSP_NIYARI",
                                   "HAMISE_E",
                                   "SANKAKU",
                                   "SHIKAKU"};
constexpr const char* kGestures[] = {
    "OPEN", "CLOSE", "NORMAL", "PEACE", "NEGI", "MIC", "ONE",  "SIZEN",
    "PICK", "",      "THREE",  "MIC",   "MIC",  "MIC", "RESET"};
constexpr int kGestureSlots[] = {195, 196, 194, 197, 201, 198, 199, 202,
                                 203, 192, 200, 204, 204, 204, 193};

// 轨道已按时间排序，取不晚于查询时刻的最后一条，同帧后写覆盖先写。
template <typename T>
const T* Last(const std::vector<T>& keys, double time) {
  auto it =
      std::upper_bound(keys.begin(), keys.end(), time,
                       [](double t, const T& key) { return t < key.time; });
  return it == keys.begin() ? nullptr : &*std::prev(it);
}

// 时间单位由轨道决定，分子分母保持一致。零或负时长立即切换。
float Fraction(double elapsed, double span) {
  return span <= 0 ? 1.f : float(std::clamp(elapsed / span, 0., 1.));
}

// 眼睑沿用两端速度为零的平滑过渡，输入已限制在 0..1。
float Smooth(float t) {
  return t * t * (3 - 2 * t);
}

struct Scalar {
  struct Key {
    double time, duration;
    float from, to;
  };

  std::vector<Key> keys;

  // 首个键之前保持零，之后按该键的起止值插值。
  float At(double time) const {
    auto key = Last(keys, time);
    if (!key)
      return 0;
    float t = Smooth(Fraction(time - key->time, key->duration));
    return key->from + t * (key->to - key->from);
  }

  // 新事件打断旧过渡时，从打断时刻的实际值开始。
  void Add(double time, double duration, float value) {
    keys.push_back({time, duration, At(time), value});
  }
};

struct Tracking {
  struct Key {
    double time, frames;
    float strength;
    bool enabled;
    std::optional<double> history;
    float head;
    std::optional<double> head_start;
  };

  std::vector<Key> keys;

  // 452E80 仅在开关改变时开始过渡。同状态下更新强度立即生效，毫秒换算为 60 Hz 帧。
  void Add(double time, int milliseconds, bool enabled, float strength = 1,
           bool filtered = false, float head = 0) {
    bool was_enabled = !keys.empty() && keys.back().enabled;
    double frames = enabled != was_enabled ? milliseconds * .06 : 0;
    std::optional<double> history;
    if (enabled && filtered) {
      history = time + frames / 60;
      // 已在稳定跟随中时，同状态的幅度更新沿用之前的眼球历史。
      if (was_enabled && keys.back().history && *keys.back().history <= time)
        history = keys.back().history;
    }
    // 44AC60 单独检查头部开关及 p3。关闭只释放已开启的头部跟随，
    // 不能把关闭命令中的默认满权重当成新一段转头。
    std::optional<double> start;
    const bool continued = was_enabled && keys.back().head_start.has_value();
    if (enabled && head > 0)
      start = continued ? *keys.back().head_start : time;
    else if (!enabled && continued && frames > 0)
      start = keys.back().head_start;
    keys.push_back({time, frames, strength, enabled, history, head, start});
  }

  struct Target {
    float strength, blend, head;
    bool enabled;
  };

  // 45309B 把过渡首帧也计入进度。目标幅度和眼球混合比例在不同阶段应用。
  Target At(double time) const {
    auto key = Last(keys, time);
    if (!key)
      return {};
    float t = Fraction((time - key->time) * 60 + 1, key->frames + 1);
    return {key->strength, key->enabled ? t : 1 - t,
            key->head_start ? key->head : 0.f, key->enabled};
  }

  // 44AC80 传入控制器步长。实播 G+A4 每帧增加 1，G+AC 则按经过的 60 Hz 帧数
  // 增加。首次定位只能按绝对时间恢复，后续首次跨过新指令时从第一个样本起算。
  float EyeBlend(double time, PartialTracks::EyePhase& phase) const {
    auto key = Last(keys, time);
    const auto previous = phase.seconds;
    phase.seconds = time;
    phase.transitioning = false;
    if (!key)
      return 0;
    if (!previous || time < *previous)
      phase.elapsed = (time - key->time) * 60;
    else if (*previous < key->time)
      phase.elapsed = 0;
    else if (time > *previous)
      phase.elapsed += 1;
    phase.transitioning = phase.elapsed < key->frames;
    const float t = Fraction(phase.elapsed + 1, key->frames + 1);
    return key->enabled ? t : 1 - t;
  }
};

using Shape = std::vector<Vec>;

struct Blend {
  const Shape* from{};
  const Shape* to{};
  float weight{};
  float from_live{};

  // 空姿态表示释放到底层动作，淡出结束后不再改写控制。
  bool Active() const {
    return to && (!to->empty() || (!from->empty() && weight < 1));
  }

  // 采样时显式传入当前 MOT 分量，使被打断的过渡仍能继承后续动作。
  Vec At(int i, Vec live) const {
    auto start = from->empty() ? live : (*from)[i] + live * from_live;
    return rig::Lerp(start, to->empty() ? live : (*to)[i], weight);
  }

  // 计算原始 MOT 在本次混合中仍占的比例。
  float LiveWeight() const {
    if (!Active())
      return 1;
    return (from->empty() ? 1.f : from_live) * (1 - weight) +
           (to->empty() ? weight : 0.f);
  }

  // 固化当前预设偏移，把原始动作贡献留给 LiveWeight。
  Shape TakeSnapshot() const {
    if (!Active())
      return {};
    if (weight <= 0)
      return *from;
    if (weight >= 1)
      return *to;
    Shape result(std::max(from->size(), to->size()));
    for (int i = 0; i < int(result.size()); ++i)
      result[i] = At(i, {});
    return result;
  }
};

struct Channel {
  struct Key {
    double time, duration;
    Shape from, to;
    float from_live{};
  };

  std::vector<Key> keys;

  // 预设线性混合。返回值只借用键内姿态。
  Blend At(double time) const {
    auto key = Last(keys, time);
    if (!key)
      return {};
    float t = Fraction(time - key->time, key->duration);
    return {&key->from, &key->to, t, key->from_live};
  }

  // 插入键前保存中断时的姿态与 MOT 比例，避免容器扩容后再访问旧键。
  void Add(double time, double duration, Shape pose) {
    auto prior = duration > 0 ? At(time) : Blend{};
    keys.push_back({time, duration, prior.TakeSnapshot(), std::move(pose),
                    prior.LiveWeight()});
  }
};

// 保留不依赖输入的预编译口型。第一次关闭歌声时从最后一个已派发的键分叉，
// 只重建后续实际播放过的过渡，避免失误瞬间重编整首曲子或改写其他演员的时间轴。
class MouthTrack {
 public:
  // 144 是原版豁免的公共动作槽，同一规则适用于 19、旧 30、36、80。
  void Add(const FaceCue& cue, Shape shape) {
    source_.Add(cue.time, cue.BlendSeconds(), std::move(shape));
    exempt_.push_back(MouthSlot(cue.index) == 144);
  }

  // 2432A1 晚于本拍脚本分发。此刻已收到的键继续原过渡，下一条才读新权重。
  void SetSinging(double seconds, bool enabled) {
    if (enabled == singing_ || source_.keys.empty())
      return;
    if (!first_) {
      const auto* prior = Last(source_.keys, seconds);
      first_ =
          prior ? static_cast<std::size_t>(prior - source_.keys.data()) : 0;
      if (prior)
        played_.keys.push_back(*prior);
    } else {
      // 物理补步可能预读下一拍。丢弃超前的口型快照，不能让预读锁定未来判定。
      while (!played_.keys.empty() && played_.keys.back().time > seconds)
        played_.keys.pop_back();
      Advance(seconds);
    }
    singing_ = enabled;
  }

  // 重新定位、重试时恢复未受判定影响的姿态，保留 ROM 中装配的动作。
  void Reset() {
    played_.keys.clear();
    first_.reset();
    singing_ = true;
  }

  // 先于分叉点的眼球历史查询仍使用原始轨道。返回值只借用至下一次求值。
  Blend At(double seconds) {
    if (!first_ || seconds < source_.keys[*first_].time)
      return source_.At(seconds);
    Advance(seconds);
    return played_.At(seconds);
  }

 private:
  // 失误时走与普通零权重口型相同的 MOT 释放路径，打断过渡仍从实播姿态开始。
  void Advance(double seconds) {
    for (auto i = *first_ + played_.keys.size();
         i < source_.keys.size() && source_.keys[i].time <= seconds; ++i) {
      const auto& key = source_.keys[i];
      played_.Add(key.time, key.duration,
                  singing_ || exempt_[i] ? key.to : Shape{});
    }
  }

  Channel source_, played_;
  std::vector<bool> exempt_;
  std::optional<std::size_t> first_;
  bool singing_{true};
};

struct Face {
  Scalar blink, closure;
  Channel expression;
};

struct FaceMotion {
  ClipPtr clip;
  FaceMotionChannels channels;

  // 只替换 MOTHEAD 激活的控制组。嘴部、头部和手势沿用主动作与各自的 DSC 轨。
  void Apply(Pose& pose, const Skeleton& bank, double frame) const {
    Values values;
    clip->Sample(frame, values);
    if (channels.expression) {
      for (int joint : kLids)
        pose.translations[joint] = Read(values, bank.controls[joint].offset);
    }
    if (channels.gaze) {
      for (int joint : kEyes) {
        const auto& control = bank.controls[joint];
        pose.local[control.node] = Rotation(Read(values, control.offset));
      }
    }
  }
};

// 5098F0 以内部表情槽查允许表。排除笑眼、单眼闭合及其他特殊表情。
bool PermitsBlink(int slot) {
  return (slot & 1) &&
         ((slot >= 7 && slot <= 13) || slot == 19 || slot == 21 ||
          (slot >= 25 && slot <= 55) || (slot >= 65 && slot <= 107));
}

// 眼睑状态和表情命令共用同一映射。表外编号是 6，不允许自动眨眼。
int ExpressionSlot(int index) {
  return static_cast<unsigned>(index) < std::size(kExpressionSlots)
             ? kExpressionSlots[index]
             : 6;
}

// 251664–25168B、252058–252085 通过 5084A0 传入是否重选睁眼。
// 旧版指令没有独立的保持标记，现代参数只有编辑模式 1、2 保持旧眼睑。
bool OpensOnExpression(const ChartTimeline& tl, const Song& song) {
  return !tl.script.modern || (song.edit != 1 && song.edit != 2);
}

// 六槽共用可复现的 MT 序列。将同一时钟在固定步上预排，实播时按实际 M
// 重新推进，避免随机定位与 60 Hz 播放的闭合权重或抽样次数不同。
void ScheduleBlinks(const ChartTimeline& tl, const Song& song, int slot,
                    Scalar& output, RuntimeBlinks& live) {
  live.Bind(unsigned(song.id) * 6u, slot, tl.end_time,
            OpensOnExpression(tl, song));
  bool eligible = false;
  for (const auto& cue : tl.faces) {
    const bool expression =
        cue.command == 22 || cue.command == 30 || cue.command == 78;
    if (!expression && cue.command != 56 &&
        !(cue.command == 18 && cue.index > 0 && cue.index <= 3))
      continue;
    const bool permits = expression && PermitsBlink(ExpressionSlot(cue.index));
    eligible |= cue.performer == slot && permits;
    live.Add(cue, permits);
  }
  if (eligible)
    live.Schedule(
        [&](double time, float value) { output.Add(time, 0., value); });
}

struct FaceSource {
  Library& library;
  const Skeleton& bank;
  const std::string& character;
  Values values;

  // 以两套 CLOSE、LAUGH 和旧版 WINK 的双眼闭合片段校准虹膜遮挡。不同角色
  // 的满行程不同，取各侧能闭合所需的最短实测行程（米）。缺失时沿用 CMN 间距。
  std::array<float, 2> ClosedTravel() {
    std::array<float, 2> travel{};
    for (int side = 0; side < 2; ++side) {
      // 静止位置来自平移控制前的父节点，行程取同一对控制的动画增量。
      const int lo = 59 + 14 * side, hi = lo + 6;
      travel[side] = bank.positions[bank.controls[hi - 1].position].y -
                     bank.positions[bank.controls[lo - 1].position].y;
    }
    for (int slot : {8, 10, 15, 128}) {
      auto clip = library.Common(character, slot);
      if (!clip)
        continue;
      clip->Sample(clip->frames - 1, values);
      for (int side = 0; side < 2; ++side) {
        const int lo = 59 + 14 * side, hi = lo + 6;
        const float span = Read(values, bank.controls[lo].offset).y -
                           Read(values, bank.controls[hi].offset).y;
        if (span > 1e-6f)
          travel[side] = std::min(travel[side], span);
      }
    }
    return travel;
  }

  // 公共姿态权重对应片段首尾间的相对帧，按控制顺序追加三元组。
  void Append(Shape& pose, const Clip& clip, float weight,
              std::span<const int> ids) {
    clip.Sample(weight * (clip.frames - 1), values);
    for (int id : ids)
      pose.push_back(Read(values, bank.controls[id].offset));
  }

  // 原始槽表 0xC88710 将 RESET 和 RESET_OLD 映射到真实的 132、133 号片段。
  // 9 号映射的 131 槽为空，此时释放到当前 MOT。零权重和缺失片段沿用同一回退。
  Shape Lips(int id, float weight) {
    const int slot = MouthSlot(id);
    if (slot == 131 || weight == 0)
      return {};
    auto fallback = character + "_KUCHI_" + kShapes[id];
    auto clip = library.Common(character, slot, fallback);
    if (!clip && fallback.ends_with("_OLD"))
      clip = library.Get(fallback.substr(0, fallback.size() - 4));
    Shape result;
    if (clip)
      Append(result, *clip, weight, kMouth);
    return result;
  }

  // 只在原表把两槽都指向同一片段时补眼睑。23 与 127 共用 WINK_OLD，
  // 128 是同一角色的 WINK_FT_OLD_CL。CRY 没有专用闭眼片段，独立眼睑指令
  // 使用同角色同代的 CLOSE；仅取眼睑偏移，眉形和自动眨眼规则仍由原表情决定。
  ClipPtr ClosedPose(int slot, const ClipPtr& open) {
    auto closed = library.Common(character, slot + 1);
    if (closed != open)
      return closed;
    if (slot == 23 && library.Common(character, 127) == open) {
      auto wink = library.Common(character, 128);
      if (wink && wink->name.ends_with("_FACE_WINK_FT_OLD_CL"))
        return wink;
    }
    if (slot == 57 || slot == 59) {
      auto close = library.Common(character, slot == 57 ? 61 : 63);
      if (close &&
          close->name.ends_with(slot == 57 ? "_FACE_CLOSE" : "_FACE_CLOSE_OLD"))
        return close;
    }
    return closed;
  }

  // 建立表情的常态、闭眼两套偏移。允许自动眨眼的槽表另由 5098F0 判定。
  void Expression(Face& face, double time, double span, int id, float weight) {
    int slot = ExpressionSlot(id);
    Shape pose;
    bool paired = false;
    if (auto clip = library.Common(character, slot)) {
      auto closed = ClosedPose(slot, clip);
      Append(pose, *clip, weight, kLids);
      // 独立 *_CL 从完整表情过渡到闭眼。眼睑取终点再由 blink 控制，
      // 眉毛控制 85..95 保持表情强度，避免二次缩放闭眼幅度。
      paired = closed && closed != clip;
      // CLOSE 本身也可按部分权重出现。此时独立 EYE_ANIM 仍能调用同片段的闭合末帧。
      const bool has_closed_pose =
          paired || (closed && (slot == 61 || slot == 63));
      if (has_closed_pose)
        closed->Sample(closed->frames - 1, values);
      for (std::size_t i = 0; i < std::size(kLids); ++i) {
        int id = kLids[i];
        auto value = has_closed_pose && id < 85
                         ? Read(values, bank.controls[id].offset)
                         : pose[i];
        pose.push_back(value);
      }
    }
    face.expression.Add(time, span, std::move(pose));
    face.closure.Add(time, span, id == 22 || id == 73 ? weight : 0.f);
  }

  // EDIT_EYE 的扫视模式使用额外时长（毫秒），反向从同一片段末帧倒放。
  void Gaze(GazeTrack& gaze, const FaceCue& c) {
    std::span<const int> table = kLook;
    if (c.command == 41)
      table = kEditLook;
    if (c.command == 79)
      table = kNewLook;
    int i = c.index;
    if (static_cast<unsigned>(i) >= table.size())
      return;
    auto clip = library.Common(character, table[i]);
    if (c.command == 41 && i >= 10) {
      const bool reverse = i == 11 || i == 13 || i == 16 || i == 17 || i >= 26;
      gaze.Sweep(c.time, std::move(clip), c.secondary, reverse);
    } else {
      gaze.Preset(bank, c, std::move(clip), table[i] == 224);
    }
  }
};

// 版本 100 的表情文件按 MOT 名和片段局部帧索引，眼睑和表情各自独立。
// 每条记录 16 字节。按文件长度限制总读取次数，防止异常指针重复扫描同一段数据。
void LoadExpressions(const Rom& rom, const Song& song, FaceSource& source,
                     std::map<std::string, Face>& faces) {
  auto it = song.direct.find("pv_expression.file_name");
  if (it == song.direct.end())
    return;
  auto path = rom.Local(it->second);
  if (!AssetIsFile(path))
    return;
  auto bytes = LoadFile(path, 8 << 20);
  Reader b{bytes};
  if (bytes.size() < 16 || b.Word(0) != 100)
    return;
  int count = b.Word(4), rows = b.Word(8), names = b.Word(12);
  if (count < 1 || count > 1024)
    return;
  b.Check(rows, count, 8);
  b.Check(names, count, 4);
  int budget = int(bytes.size() / 16);
  for (int i = 0; i < count; ++i) {
    auto& face = faces[Upper(b.Name(names + 4 * i))];
    for (int ch = 0; ch < 2; ++ch) {
      int p = b.Word(rows + i * 8 + ch * 4);
      if (p < 16)
        continue;
      double previous = -std::numeric_limits<double>::infinity();
      for (; p <= int(bytes.size()) - 16 && --budget >= 0; p += 16) {
        int type = b.Half(p + 4), id = b.Half(p + 6);
        if (type != ch || (ch == 1 && id != 3))
          break;
        auto time = b.Number(p), weight = b.Number(p + 8),
             span = b.Number(p + 12);
        if (!std::isfinite(time) || !std::isfinite(weight) ||
            !std::isfinite(span) || time < previous)
          break;
        previous = time;
        weight = std::clamp(weight, 0.f, 1.f);
        if (ch == 0)
          source.Expression(face, time, span, id, weight);
        else
          face.blink.Add(time, span, weight);
      }
    }
  }
}

struct Fingers {
  std::array<Mat, 15> local{};
  float live = 1;

  // live 为原动作旋转的占比。完全释放时直接保留原矩阵。
  Mat Resolve(int i, const Mat& original) const {
    return live >= 1 ? original : Mix(local[i], original, live);
  }
};

struct HandKey {
  double time, duration;
  Fingers from, to;

  // 手势按歌曲秒数线性过渡。
  float Blend(double seconds) const {
    return Fraction(seconds - time, duration);
  }

  // 中断手势时保留原动作比例，剩余权重归一化后再对指节旋转插值。
  Fingers TakeSnapshot(double seconds) const {
    float t = Blend(seconds);
    if (t <= 0)
      return from;
    if (t >= 1)
      return to;
    Fingers result;
    result.live = from.live * (1 - t) + to.live * t;
    float amount = (1 - to.live) * t / std::max(1e-8f, 1 - result.live);
    for (int i = 0; i < 15; ++i)
      result.local[i] = from.live >= 1 ? to.local[i]
                        : to.live >= 1
                            ? from.local[i]
                            : Mix(from.local[i], to.local[i], amount);
    return result;
  }
};

// 每侧 15 个指节。每根手指在三个可驱动指节前均有一个派生基座，需跳过。
const Control& Finger(const Skeleton& bank, int side, int joint) {
  return bank.controls[105 + 33 * side + joint + joint / 3];
}

// 公共手势使用 CMN 控制和千分权重。优先级由设置手势的指令决定。
Fingers Gesture(FaceSource& source, int side, const std::string& name,
                int weight, int slot = -1) {
  Fingers result;
  if (name.empty() || name == "NULL")
    return result;
  auto clip = source.library.Common("MIK", slot, "CMN_HAND_" + name);
  if (!clip || clip->frames <= 1)
    return result;
  result.live = 0;
  clip->Sample((clip->frames - 1) * (weight / 1000.), source.values);
  for (int i = 0; i < 15; ++i)
    result.local[i] =
        Rotation(Read(source.values, Finger(source.bank, side, i).offset));
  return result;
}

struct Grip {
  double time;
  Fingers fingers;
  float scale = 1;
};

}  // namespace

// 轨道按演员独立保存。只有装载阶段读取 ROM，实播眨眼使用本地流。
struct PartialTracks::Data {
  Face face;
  Scalar scheduled_blinks;
  RuntimeBlinks live_blinks;
  MouthTrack lips;
  GazeTrack gaze;
  Tracking tracking;
  CameraTrack camera;
  EyeProfile eyes;
  std::array<float, 2> closed_travel{};
  std::map<std::string, Face> expressions;
  std::map<std::string, FaceMotion> face_motions;
  std::vector<HandKey> hands[2];
  std::vector<HandScale> scales[2];
  std::vector<Grip> held[2];

  /// 按 DSC 原顺序建立眼睑、表情、口型和目线轨，时间单位为歌曲秒。
  void LoadFaceCues(FaceSource& source, const ChartTimeline& tl,
                    const Song& song, int slot);
  /// 只在装配演员时查找已命名的角色专属表情库，按主动作名保留只读引用。
  void LoadFaceMotions(FaceSource& source, const Rom& rom, const Song& song,
                       const ChartTimeline& tl, int slot);
  /// 仅在有跟随指令时加载角色镜头。眼球基准独立装配，也用于 MOT。
  void LoadTracking(FaceSource& source, const Rom& rom, const Song& song,
                    const ChartTimeline& tl, int slot);
  /// 合并手势、手部倍率与持物区间，左右手分开记录。
  void LoadHands(FaceSource& source, const Rom& rom, const Song& song,
                 const ChartTimeline& tl, int slot);
  /// 混合局部眼睑和眉毛平移，并估计单眼遮挡量。
  EyeState ApplyExpression(Pose& pose, const Skeleton& bank, double seconds,
                           const Clip& clip, double frame,
                           float automatic) const;
  /// 把手势与持物姿态叠加在 15 个指节上，保持已求解的手腕朝向。
  void ApplyHands(Pose& pose, const Skeleton& bank, double seconds) const;
};

// 先编译 DSC 事件，确定是否需要加载镜头，再装入局部帧表情轨和手部道具。
PartialTracks::PartialTracks(Library& library, const Rom& rom, const Song& song,
                             const ChartTimeline& tl, int slot,
                             const std::string& character, const Skeleton& bank)
    : data_(std::make_unique<Data>()) {
  FaceSource source{library, bank, character, {}};
  data_->eyes = EyeProfile::ForCharacter(character, song);
  data_->LoadFaceCues(source, tl, song, slot);
  data_->LoadFaceMotions(source, rom, song, tl, slot);
  data_->LoadTracking(source, rom, song, tl, slot);
  LoadExpressions(rom, song, source, data_->expressions);
  if (!data_->face.expression.keys.empty() || !data_->expressions.empty() ||
      !data_->face_motions.empty())
    data_->closed_travel = source.ClosedTravel();
  data_->LoadHands(source, rom, song, tl, slot);
}

PartialTracks::~PartialTracks() = default;

void PartialTracks::SetSinging(double seconds, bool enabled) {
  data_->lips.SetSinging(seconds, enabled);
}

void PartialTracks::ResetSinging() {
  data_->lips.Reset();
  data_->live_blinks.Reset();
}

// 25B3D9–25B596 用当前角色代码、_FACE_ 和动作原名查 mot_db。
// 50A4F3、50A508 分别把表情槽 214 和视线槽 226 指向同一表项。
void PartialTracks::Data::LoadFaceMotions(FaceSource& source, const Rom& rom,
                                          const Song& song,
                                          const ChartTimeline& tl, int slot) {
  const Chart* chart = song.Choose();
  for (const auto& candidate : song.charts)
    if (candidate.path.filename() == tl.script.name)
      chart = &candidate;
  const auto prefix = Upper(source.character) + "_FACE_";
  std::set<int> seen;
  for (const auto& cue : tl.motions) {
    if (cue.performer != slot || cue.index <= 0 ||
        !seen.insert(cue.index).second)
      continue;
    auto name = Upper(song.Motion(slot, cue.index, chart));
    const auto* body = rom.Motion(name);
    if (!body || !rom.Motion(prefix + name))
      continue;
    const auto channels = FaceMotionChannels::Load(rom, *body);
    if (!channels.expression && !channels.gaze)
      continue;
    auto face_clip = source.library.Get(prefix + name);
    if (face_clip)
      face_motions.emplace(std::move(name), FaceMotion{face_clip, channels});
  }
}

// 先统一预排自动眨眼，再装载当前角色实际使用的面部片段。
void PartialTracks::Data::LoadFaceCues(FaceSource& source,
                                       const ChartTimeline& tl,
                                       const Song& song, int slot) {
  ScheduleBlinks(tl, song, slot, scheduled_blinks, live_blinks);
  const bool open = OpensOnExpression(tl, song);
  for (auto& c : tl.faces) {
    if (c.performer != slot)
      continue;
    float weight = c.weight * .001f;
    const double duration = c.BlendSeconds();
    switch (c.command) {
      case 19:
      case 36:
      case 80:
        lips.Add(c, source.Lips(c.index, weight));
        break;
      case 18:
        if (c.index >= 1 && c.index <= 3) {
          face.blink.Add(c.time, duration,
                         c.index == 1   ? 1
                         : c.index == 3 ? weight
                                        : 0);
        }
        break;
      case 21:
        source.Gaze(gaze, c);
        break;
      case 41:
      case 79:
        // BEA1C0 / BEA0B0 的中性与跟随共用 MOT 槽。新预设可解除跟随。
        source.Gaze(gaze, c);
        tracking.Add(c.time, c.milliseconds,
                     c.index == (c.command == 41 ? 1 : 8));
        break;
      case 23:
        // 251821 给显式 LOOK_CAMERA 传入 0.25，253237 的编辑预设则为 1。
        tracking.Add(c.time, c.milliseconds, c.index != 0,
                     std::clamp(c.secondary * .001f, 0.f, 1.f), true,
                     std::clamp(c.weight * .001f, 0.f, 1.f));
        break;
      case 22:
      case 30:
      case 78:
        source.Expression(face, c.time, duration, c.index, weight);
        if (open)
          face.blink.Add(c.time, duration, 0.f);
        break;
    }
  }
}

// 替换角色可能使用不同相机。只改临时副本，保持原曲阵容和其他演员的镜头不变。
void PartialTracks::Data::LoadTracking(FaceSource& source, const Rom& rom,
                                       const Song& song,
                                       const ChartTimeline& tl, int slot) {
  if (std::none_of(tracking.keys.begin(), tracking.keys.end(),
                   [](const Tracking::Key& key) { return key.enabled; }))
    return;
  if (!tl.cameras.empty()) {
    if (song.camera_overrides.empty())
      camera = CameraTrack::Load(rom.root, song);
    else {
      Song cast = song;
      cast.cast[slot] = source.character;
      camera = CameraTrack::Load(rom.root, cast);
    }
  }
}

// 同帧按原始顺序处理卸下和装备，空握姿也要写入，避免道具移除后残留。
void PartialTracks::Data::LoadHands(FaceSource& source, const Rom& rom,
                                    const Song& song, const ChartTimeline& tl,
                                    int slot) {
  for (auto& c : tl.hands) {
    if (c.performer != slot || static_cast<unsigned>(c.side) >= 2)
      continue;
    auto& keys = hands[c.side];
    auto from = keys.empty() ? Fingers{} : keys.back().TakeSnapshot(c.time);
    Fingers to;
    if (static_cast<unsigned>(c.index) < std::size(kGestures)) {
      int weight = static_cast<unsigned>(c.weight) <= 1000 ? c.weight : 1000;
      to = Gesture(source, c.side, kGestures[c.index], weight,
                   kGestureSlots[c.index]);
    }
    keys.push_back({c.time, std::max(0, c.milliseconds) * .001, from, to});
  }
  for (auto& c : tl.hand_scales)
    if (c.performer == slot && static_cast<unsigned>(c.side) < 2)
      scales[c.side].push_back(c);
  if (song.hand_items.empty() || tl.hand_items.empty())
    return;
  auto items = LoadHandItemTable(rom);
  for (auto& c : tl.hand_items) {
    // 47 只设置左右基础模型。42 另设编辑层，同时控制手握姿态和倍率。
    if (c.performer != slot || c.side != -1)
      continue;
    const auto item =
        ResolveHandItem(rom, *items, song, c.index, source.character);
    for (int side = 0; side < 2; ++side) {
      Grip grip{c.time, {}};
      if (!item.mesh[side].empty()) {
        grip.fingers = Gesture(source, side, item.gesture, 1000);
        grip.scale = item.scale;
      }
      held[side].push_back(grip);
    }
  }
}

// 主动作的局部轨按帧读取，DSC 按歌曲秒读取。任一局部表情轨存在时都抑制自动眨眼。
PartialTracks::EyeState PartialTracks::Data::ApplyExpression(
    Pose& pose, const Skeleton& bank, double seconds, const Clip& clip,
    double frame, float automatic) const {
  auto expression = face.expression.At(seconds);
  float blink = face.blink.At(seconds), closure = face.closure.At(seconds);
  const auto motion = face_motions.find(clip.name);
  if (motion != face_motions.end())
    motion->second.Apply(pose, bank, frame);
  const bool animated =
      motion != face_motions.end() && motion->second.channels.expression;
  // 同步眼睑轨自带眨眼和左右眼形。不能再把开场的一次闭眼指令保持到片尾。
  if (animated) {
    expression = {};
    blink = closure = 0;
  }
  if (auto it = expressions.find(clip.name);
      it != expressions.end() &&
      (!it->second.blink.keys.empty() || !it->second.expression.keys.empty())) {
    auto& local = it->second;
    if (!local.expression.keys.empty()) {
      expression = local.expression.At(frame);
      closure = local.closure.At(frame);
    }
    if (!local.blink.keys.empty())
      blink = local.blink.At(frame);
  } else if (!animated)
    blink = std::max(blink, automatic);
  blink = std::clamp(blink, 0.f, 1.f);
  if (expression.Active()) {
    for (int j = 0; j < int(std::size(kLids)); ++j) {
      auto& original = pose.translations[kLids[j]];
      // 眼睑开关和表情各有过渡时长。开场没有上一表情时，立即闭眼也必须使用
      // 当前表情的闭合形状，不能跟着正在淡入的表情一起从睁眼起步（PV038 等）。
      const auto closed_index = j + int(std::size(kLids));
      const auto& base = kLids[j] < 85 && !expression.to->empty()
                             ? (*expression.to)[closed_index]
                             : original;
      original = rig::Lerp(expression.At(j, original),
                           expression.At(closed_index, base), blink);
    }
  }
  // CLOSE 的权重已体现在采样到的眼皮位移中，只参与虹膜遮挡，避免重复加重半闭眼。
  EyeState state{std::clamp(std::max(blink, closure), 0.f, 1.f),
                 animated || expression.Active()};
  if (!state.has_lids)
    return state;

  // WINK_L/R 和 LAUGH 的常态姿势已含闭眼。按中央上下眼睑间距分别估计
  // 遮挡量，保持对侧眼球和原始眉毛平移不变。
  for (int side = 0; side < 2; ++side) {
    const int lo = 59 + 14 * side, hi = lo + 6;
    const float gap = closed_travel[side];
    const float travel = pose.translations[lo].y - pose.translations[hi].y;
    if (gap > 1e-6f)
      state.covered[side] = std::clamp(2 * travel / gap - 1, 0.f, 1.f);
  }
  return state;
}

// 5092A0/F0 以单位权重启用左右手编辑层。506AD2/506D02 仍保存普通手势，
// 但在覆盖期间不提交到骨架，直到对应一侧的编辑层清除。
void PartialTracks::Data::ApplyHands(Pose& pose, const Skeleton& bank,
                                     double seconds) const {
  for (int side = 0; side < 2; ++side) {
    auto key = Last(hands[side], seconds);
    auto item = Last(held[side], seconds);
    const bool editing = item && !item->fingers.live;
    if (!key && !editing)
      continue;
    for (int j = 0; j < 15; ++j) {
      auto& live = pose.local[Finger(bank, side, j).node];
      if (editing)
        live = item->fingers.local[j];
      else
        live = Mix(key->from.Resolve(j, live), key->to.Resolve(j, live),
                   key->Blend(seconds));
    }
  }
}

// 覆盖局部控制后由播放器统一重建。目线和口型只写各自的控制集合。
PartialTracks::EyeState PartialTracks::Apply(Pose& pose, const Skeleton& bank,
                                             const Values&, double seconds,
                                             const Clip& clip, double frame,
                                             float merged_ratio) const {
  const float automatic = merged_ratio > 0.f
                              ? data_->live_blinks.At(seconds, merged_ratio)
                              : data_->scheduled_blinks.At(seconds);
  auto state =
      data_->ApplyExpression(pose, bank, seconds, clip, frame, automatic);
  auto gaze = data_->gaze.At(bank, seconds, frame);
  // 2F2FB1 只校准眼球俯仰。高光控制 19、23 仍用自己的原始轨道。
  const auto& eyes = data_->eyes;
  for (int j = 0; j < int(std::size(kEyes)); ++j) {
    bool adjust = (j == 0 || j == 2) &&
                  (eyes.negative_gain != 1 || eyes.positive_gain != 1);
    if (!gaze.Active() && !adjust)
      continue;
    auto& joint = pose.local[bank.controls[kEyes[j]].node];
    auto angles = Angles(joint);
    if (gaze.Active())
      angles = gaze.At(j, angles);
    if (adjust)
      angles.x *= angles.x < 0 ? eyes.negative_gain : eyes.positive_gain;
    joint = Rotation(angles);
  }
  auto lips = data_->lips.At(seconds);
  if (lips.Active()) {
    // 只有未绑定的口型才回到当前主动作。打断过渡时仍保留尚未淡出的 MOT 贡献。
    auto& jaw = pose.local[bank.controls[kMouth[0]].node];
    jaw = Rotation(lips.At(0, Angles(jaw)));
    for (int j = 1; j < int(std::size(kMouth)); ++j) {
      auto& shift = pose.translations[kMouth[j]];
      shift = lips.At(j, shift);
    }
  }
  data_->ApplyHands(pose, bank, seconds);
  return state;
}

namespace {
// 453E40 → 16983220 插值前两列，再由叉积重建正交基。两列之一退化时
// 保留目标旋转。四元数插值会给原本只在水平和垂直方向运动的眼球带来滚转。
Mat EyeMix(const Mat& from, const Mat& to, float weight) {
  using namespace rig;
  const auto blend = [&](int i) {
    return from[i] * (1 - weight) + to[i] * weight;
  };
  const Vec x{blend(0), blend(1), blend(2)};
  const Vec y{blend(4), blend(5), blend(6)};
  const Vec z = Cross(x, y);
  const Vec ortho = Cross(z, x);
  if (Length2(x) <= 1e-6f || Length2(y) <= 1e-6f || Length2(z) <= 1e-6f ||
      Length2(ortho) <= 1e-6f)
    return to;
  auto a = Unit(x), b = Unit(ortho), c = Unit(z);
  return {a.x, a.y, a.z, 0, b.x, b.y, b.z, 0, c.x, c.y, c.z, 0, 0, 0, 0, 1};
}

// 与 Renderer::scene 的镜头选择保持一致。无效镜头按切换点回查，最后尝试编辑镜头。
std::optional<Vec> CameraEye(const CameraTrack& camera, const ChartTimeline& tl,
                             double time, const EditCameraClock* camera_clock) {
  double sample = time;
  for (auto it = tl.cameras.rbegin(); it != tl.cameras.rend(); ++it) {
    if (it->time > time)
      continue;
    if (tl.UsesEdit(time, &*it))
      break;
    auto shot = camera.Sample(tl, *it, sample);
    sample = it->time;
    if (!shot || !(shot->fov > .01f && shot->fov < 3.1f))
      continue;
    auto a = shot->eye, b = shot->target;
    Vec eye{a[0], a[1], a[2]};
    if (rig::Length2(eye - Vec{b[0], b[1], b[2]}) >= 1e-6f)
      return eye;
  }
  // CameraAt 只在秒数和指令偏移同时匹配时采用实播相位。跳转、历史
  // 采样和未提供时钟的离线探针继续使用绝对时间曲线。
  if (auto c = tl.CameraAt(time, camera_clock))
    return Vec{c->eye.x, c->eye.y, c->eye.z};
  return {};
}

// 仅在缺少原始眼睑轨道时估算眼皮和睫毛的收拢量。原版闭眼时眼球骨骼仍保持
// 刚性变换，虹膜和高光由眼睑遮挡，不能对眼球施加额外缩放或后移。
void CloseEye(Matrices& world, const Matrices& rest, int side,
              PartialTracks::EyeState state) {
  using namespace rig;
  if (state.has_lids)
    return;
  auto adjust = [&](int j, const Mat& offset) {
    world[j] = Mul(Mul(world[j], Inverse(rest[j])), Mul(offset, rest[j]));
  };
  int start = 61 + 14 * side;
  for (int i = 0; i < 3; ++i) {
    int bottom = start + 2 * i;
    int top = start + 6 + 2 * i + (i == 2 ? 2 : 0);
    Vec lower = Pos(rest[bottom]), upper = Pos(rest[top]);
    auto seam = Lerp(lower, upper, .34f);
    seam.z = std::max(lower.z, upper.z) + .001f;
    auto lift = Translate((seam - lower) * state.blink);
    auto drop = Translate((seam - upper) * state.blink);
    adjust(top, drop);
    adjust(bottom, lift);
    if (i < 2)
      adjust(29 + 4 * side + 2 * i, drop);
    if (i == 1) {
      int lash = start + 10;
      adjust(lash, Translate(Vec{0, seam.y - Pos(rest[lash]).y, .001f} *
                             state.blink));
    }
  }
}
}  // namespace

// 淡出也需要最后一次实际求得的头部角度，不能在关闭命令处丢弃历史。
std::optional<double> PartialTracks::HeadStart(double seconds) const {
  auto key = Last(data_->tracking.keys, seconds);
  if (!key || !key->head_start || data_->tracking.At(seconds).blend <= 0)
    return {};
  return key->head_start;
}

// 453112 和 2FC8A0 在首次开启及切镜时清除上一镜的残留。此处按 DSC 切点
// 重置。剪辑区间中的分数帧从最后一个完整的 60 Hz 采样点起算。
std::optional<double> PartialTracks::HistoryStart(const ChartTimeline& tl,
                                                  double seconds) const {
  auto key = Last(data_->tracking.keys, seconds);
  if (!key || !key->history || seconds <= *key->history)
    return {};
  double start = *key->history;
  auto shot = Last(tl.cameras, seconds);
  if (tl.UsesEdit(seconds, shot))
    start = std::max(start, Last(tl.edit_cameras, seconds)->time);
  else if (shot)
    start = std::max(start, shot->time);
  return start;
}

Mat EyeLimits::Aim(Vec direction, float negative_gain,
                   float positive_gain) const {
  // 453870 即使镜头在演员背后也用 |z|。水平投影退化时只保留俯仰限角。
  const float h = std::hypot(direction.x, direction.z);
  const float lower = min.x * negative_gain, upper = max.x * positive_gain;
  if (h <= 1e-6f)
    return rig::RotX(direction.y > 0 ? lower : upper);
  const float pitch = std::atan2(-direction.y, h);
  const float yaw = std::atan2(direction.x, std::abs(direction.z));
  const float gain = pitch > 0 ? positive_gain : negative_gain;
  return rig::Mul(rig::RotY(std::clamp(yaw, min.y, max.y)),
                  rig::RotX(std::clamp(pitch * gain, lower, upper)));
}

// 4F3CAA 先解头部，再将同一目标变到新左右眼父空间。头部越界时释放眼球。
std::optional<PartialTracks::EyeRotations> PartialTracks::CameraRotations(
    Pose& pose, const Skeleton& target, const ChartTimeline& tl, double seconds,
    const Mat& to_world, HeadState& state, float step,
    const EditCameraClock* camera_clock, EyePhase* phase) const {
  using namespace rig;
  auto [strength, blend, head_weight, enabled] = data_->tracking.At(seconds);
  const float eye_blend =
      phase ? data_->tracking.EyeBlend(seconds, *phase) : blend;
  if (!(blend > 0 || eye_blend > 0))
    return {};
  auto eye = CameraEye(data_->camera, tl, seconds, camera_clock);
  if (!eye)
    return {};
  Vec camera = TransformPoint(Inverse(to_world), *eye);
  if (head_weight > 0 || (!enabled && HeadStart(seconds))) {
    head::Apply(pose, target, camera, state, step, head_weight, blend, enabled);
    if (state.rejected && head_weight > 0)
      return {};
  }
  if (!(eye_blend > 0))
    return {};
  const auto aim =
      data_->eyes.Track(camera, pose.world[target.controls[17].parent],
                        pose.world[target.controls[21].parent]);
  EyeRotations result;
  for (int side = 0; side < 2; ++side) {
    const auto& control = target.controls[17 + side * 4];
    // 453A7D 先从中性姿态施加 p4 幅度，453ADD 只在开关过渡中混入当前动作。
    result[side] = EyeMix(pose.local[control.node],
                          EyeMix(Identity(), aim[side], strength), eye_blend);
  }
  return result;
}

// 452F3B 写入跟随参数，4530EE 乘帧步长，453AEC 用上一帧眼球姿态作为源。
PartialTracks::EyeRotations PartialTracks::FilterEyes(
    const EyeRotations& prior, const EyeRotations& target, float step) {
  float t = std::clamp(.25f * step, 0.f, 1.f);
  return {EyeMix(prior[0], target[0], t), EyeMix(prior[1], target[1], t)};
}

// 控制 17、21 是眼球。重算到高光基座，避免把历史滤波应用到原始表情和眼睑。
void PartialTracks::ApplyEyes(Pose& pose, const Skeleton& target,
                              const EyeRotations& rotations) {
  for (int side = 0; side < 2; ++side) {
    int first = 17 + side * 4;
    pose.local[target.controls[first].node] = rotations[side];
    pose.Rebuild(target, first, first + 3);
  }
}

// 闭眼按侧处理。HAND_SCALE 的千分倍率与持物倍率相乘，围绕手腕缩放整只手，
// 不带动前臂或改变腕点位置。
void PartialTracks::Finish(Matrices& world, const Matrices& rest,
                           double seconds, EyeState state) const {
  for (int side = 0; side < 2; ++side) {
    auto eye = state;
    eye.blink = std::max(eye.blink, eye.covered[side]);
    if (eye.blink > 0)
      CloseEye(world, rest, side, eye);
    auto key = Last(data_->scales[side], seconds);
    auto item = Last(data_->held[side], seconds);
    float amount = key && key->scale > 0 ? key->scale / 1000.f : 1;
    if (item)
      amount *= item->scale;
    if (amount == 1)
      continue;
    int wrist = 110 + 36 * side;
    auto center = rig::Pos(world[wrist]);
    auto scale = rig::Mul(rig::Translate(center * (1 - amount)),
                          rig::Scale({amount, amount, amount}));
    for (int j = wrist; j <= wrist + 20; ++j)
      world[j] = rig::Mul(scale, world[j]);
  }
}

}  // namespace anydiva::mot
