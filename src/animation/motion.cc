#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <set>
#include <stdexcept>

#include "animation/motion_internal.h"
#include "physics/osage_motion.h"
#include "physics/sleeve_contact.h"

namespace anydiva {
namespace {
using namespace mot;

// CABEE0 和 CABEF8 是按同一预设号索引的两张表。衣装不参与演员尺寸解析。
struct SizePreset {
  float scale, height;
};

constexpr SizePreset kTall{1.07f, .071732f};
constexpr SizePreset kNormal{1.f, 0.f};
constexpr SizePreset kShort{.96f, -.03859f};

// 4E0720 → 17CCD260 读取角色表 +848 指向的第一个整数。十名角色只使用
// 预设 0–2。相邻的第二个整数用途不同，不能给 LEN 或 LUK 选 3 或 4。
SizePreset CharacterSize(std::string_view code) {
  if (code == "RIN" || code == "LEN" || code == "NER")
    return kShort;
  if (code == "KAI" || code == "MEI")
    return kTall;
  return kNormal;
}

// 未指定的位置返回空串，由上层选择默认角色或默认倍率。
std::string_view FromSlot(const SlotNames& entries, int slot) {
  auto it = entries.find(slot);
  return it != entries.end() ? std::string_view(it->second)
                             : std::string_view{};
}

// 4BCAB0 和 4BD140 共用 4BD200。伪演员优先用显式指定的前序槽，
// 未指定时向前查最近的 VOCAL，跳过其他伪演员和 GUEST。仅解一次引用。
int SizeOwner(const Song& song, int slot) {
  const auto type = FromSlot(song.performer_types, slot);
  if (!type.starts_with("PSEUDO_"))
    return slot;
  if (type == "PSEUDO_SAME") {
    const auto it = song.pseudo_same_ids.find(slot);
    if (it != song.pseudo_same_ids.end() && it->second != -1)
      return it->second >= 0 && it->second < slot ? it->second : slot;
  }
  for (int i = slot - 1; i >= 0; --i) {
    const auto candidate = FromSlot(song.performer_types, i);
    if (candidate.empty() || candidate == "VOCAL")
      return i;
  }
  return slot;
}

// 25AB78–25ABD8 按 PV 声明求装配预设。4DC2E0 把记录 +9C 复制到
// 演员 +80BC。59 的模式 3 读此缓存，与上一次写入的运行倍率无关。
SizePreset MountedSize(std::string_view size, SizePreset current,
                       SizePreset original) {
  if (size == "PLAY_CHARA")
    return current;
  if (size == "PV_CHARA")
    return original;
  if (size == "SHORT")
    return kShort;
  if (size == "TALL")
    return kTall;
  return kNormal;
}

// 调试信息记录已钳到片段区间的实际帧。新层初始独占，遇到混合再回填权重。
rig::MotionLayer Layer(const Clip& clip, double frame, const MotionCue* cue) {
  return {clip.name,
          std::clamp(frame, 0., double(clip.frames - 1)),
          1,
          clip.frames,
          clip.motion_id,
          clip.set,
          false,
          cue ? cue->SkinFrame() : -1,
          false,
          cue ? cue->rate : 1.f,
          cue && cue->loop};
}

}  // namespace

// 每位演员独立拥有谱面和动作引用。deque 扩展时保留当前递归栈上的姿态引用。
struct MotionPlayer::Data {
  int performer;
  float sleeve_radius = 0;
  std::array<SizePreset, 4> sizes;
  Skeleton source, target;
  ChartTimeline tl;
  std::map<int, ClipPtr> clips;
  bool root_at_abdomen{};
  std::vector<int> cues;
  std::vector<int> boundaries;
  std::set<int> looping;
  using SizePivot = rig::OsageMotion::SizePivot;
  std::map<int, std::vector<SizePivot>> size_pivots;
  std::vector<std::uint8_t> keep_clock;

  // 5060F6 为 MOTHEAD 模式 1 启用正向循环。原始库的循环起点均为零，
  // 次数为 -1。44485F 在达到末帧时立即回绕，首尾重合的最后一帧不占一拍。
  double LocalFrame(const Clip& clip, double frame,
                    const MotionCue* cue) const {
    if ((cue && cue->loop) || looping.contains(clip.motion_id))
      return MotionCue::LoopFrame(frame, clip.frames);
    return frame;
  }

  // 250825 与 18F8AC33 的短路只影响动作选择。物理仍查询 SET_MOTION
  // 的原始帧，因而不能把累计的动作帧写进 lookup_frame 或 playdata_ns。
  bool KeepsClock(const MotionCue& cue) const {
    return keep_clock[&cue - tl.motions.data()];
  }

  // 251ECC → 18F8AC70 清偏置。1689FFBD–1689FFCF 以 D、0、1、0 初始化
  // 时长、进度、步长倍率和偏置。一个过渡只记录最近两次实际推进所需的值。
  struct CrossPhase {
    float elapsed{};  // 本拍的过渡年龄，单位为 60 Hz 基准帧。
    float next{};     // 下一拍的过渡年龄，不乘动作速率。
    float prior{};    // 旧动作本拍的局部帧，跟随新动作速率。
  };

  // 只记录主姿态。眼球历史、装载期预演和固定步补算都不能消费实机间隔。
  struct Phase {
    const MotionCue* cue{};  // 指向当前 Data 持有的只读时间轴。
    double seconds{};
    float frame{};
    std::optional<CrossPhase> cross;
  };

  std::optional<Phase> phase;

  // 44C460 先取当前权重再加 2B73B0。实时跨过编辑动作时才启动计时，
  // 首次定位、回退、未见的中间动作和普通 SET_MOTION 按脚本采样。
  std::optional<CrossPhase> AdvanceCross(const MotionCue* cue, double seconds,
                                         float ratio) const {
    if (!phase || !cue || (cue->transition != 1 && cue->transition != 2) ||
        cue->previous < 0 || cue->blend_seconds <= 0 ||
        seconds < phase->seconds)
      return std::nullopt;
    // 模式 2 从上一拍真实姿态冻结旧层，不能用脚本指令的时间重新采样。
    const float increment = cue->transition == 1 ? ratio * cue->rate : 0.f;
    if (phase->cue != cue) {
      if (phase->seconds >= cue->time ||
          phase->cue != &tl.motions[cue->previous])
        return std::nullopt;
      // 501E9A 先改全部层的倍率，502019 再推进各层。502033 的起帧
      // 写入只针对新首层，模式 1 的旧层仍需加上本拍增量。
      return CrossPhase{0.f, ratio, phase->frame + increment};
    }
    auto cross = phase->cross;
    if (cross && seconds > phase->seconds) {
      cross->elapsed = cross->next;
      cross->next += ratio;
      cross->prior += increment;
    }
    return cross;
  }

  // SET_MOTION 按播放起点的来源初始化，段内每次更新按单精度累加。
  // 每步从 DSC 秒数反算或延迟到最后才取 float，都会令长动作的接触点偏移。
  double RuntimeFrame(const Clip& clip, const MotionCue* cue, double seconds,
                      double exact, float ratio) {
    float frame = static_cast<float>(exact);
    if (phase && cue == phase->cue && seconds >= phase->seconds) {
      frame = phase->frame;
      if (seconds > phase->seconds)
        frame += ratio * (cue ? cue->rate : 1.f);
    } else if (cue && KeepsClock(*cue)) {
      // 同一动作的改速指令仍执行 509F10。501E9A 在 502019 本拍积分之前
      // 写入所有层的新倍率。跳转或跳过一个入口时从已积分的时间轴恢复。
      if (phase && phase->seconds < cue->time &&
          phase->cue == &tl.motions[cue->previous])
        frame = phase->frame + ratio * cue->rate;
    } else if (cue && phase && phase->seconds < cue->time &&
               cue->playdata_ns < 0 && cue->lookup_frame == 0) {
      // 2507FC → 2508D9 未找到 SET_PLAYDATA。跨过指令的这一拍只装入起帧，
      // 不把派发前的时间算作新动作。可见同 ID 的原速或变速续播已在上面处理。
      // 编辑动作没有整数查询键。首次定位和回跳也没有跨过入口，仍用绝对帧。
      frame = cue->frame;
    } else if (cue && cue->playdata_ns >= 0 && cue->lookup_frame >= 0 &&
               cue->rate == 1.f) {
      // 25082B 至 2508BA 分别换算实际经过的纳秒和指令的整数键，取较大值。
      // 已核对的是原速 PLAYDATA，变速与编辑动作仍使用各自的局部起点。
      const auto elapsed =
          cue->playdata_ns + std::llround((seconds - cue->time) * 1.e9);
      frame = std::max(float(cue->lookup_frame), float(elapsed) * 6.e-8f);
    }
    frame = static_cast<float>(LocalFrame(clip, frame, cue));
    const auto cross = AdvanceCross(cue, seconds, ratio);
    phase = Phase{cue, seconds, frame, cross};
    return frame;
  }

  std::unique_ptr<PartialTracks> tracks;
  Mat motion_model = rig::Identity();
  Values values;
  std::deque<Pose> poses;
  using Eyes = PartialTracks::EyeRotations;

  struct EyeSample {
    double time = -std::numeric_limits<double>::infinity();
    std::optional<Eyes> target;
  };

  // 仅缓存未滤波的眼球目标。0.75 的旧姿态贡献经过 64 帧衰减到约 1e-8，
  // 以固定长度重放，限制长镜头随机跳转的工作量，并保证与查询顺序无关。
  std::array<EyeSample, 64> eye_cache;
  PartialTracks::EyePhase eye_phase;
  std::vector<rig::MotionLayer> history_layers;

  // 装载期间复用动作库，完成后各片段自行持有底层字节。
  Data(const Rom& rom, const Song& song, const ChartTimeline& timeline,
       int slot, const std::string& character, Matrices& rest)
      : performer(slot),
        source(rom, "CMN"),
        target(rom, character),
        tl(timeline) {
    if (slot < 0 || slot > 5)
      throw std::invalid_argument("Performer index outside 0..5");
    // ROM 的 CMN 与十套演员骨架在控制 1..4 都无位移。自定义骨架若有
    // 任意静态偏移，腹部便不能再直接使用 MOT 根位置。
    root_at_abdomen = target.Find("n_hara") == 4;
    for (int i = 0; i <= 4; ++i) {
      const auto& root = target.controls[i];
      if (root.node != i || root.parent != i - 1 || root.auxiliary ||
          root.type != (i == 0 ? 3 : 0) ||
          (i > 0 && rig::Length2(target.positions[root.position]) != 0))
        root_at_abdomen = false;
    }
    const int owner = SizeOwner(song, slot);
    const auto current = CharacterSize(character);
    const auto original = CharacterSize(FromSlot(song.cast, owner));
    sizes = {
        current, original, kNormal,
        MountedSize(FromSlot(song.performer_sizes, owner), current, original)};
    Library library(rom, source);
    // 使用 ROM 提供的四肢伸直姿态生成当前角色的绑定矩阵。
    auto reset = library.Get("CMN_HAND_RESET");
    if (!reset)
      throw std::runtime_error("Missing CMN_HAND_RESET bind pose");
    reset->Sample(0, values);
    auto& pose = poses.emplace_back();
    pose.Primary(source, values);
    pose.Rebuild(target);
    rest = pose.world;
    LoadMotions(rom, library, song);
    boundaries = tl.PoseBoundaries(performer);
    tracks = std::make_unique<PartialTracks>(library, rom, song, tl, slot,
                                             character, source);
  }

  // 先按脚本文件匹配难度专属动作。只有第一位演员允许无动作指令时回退到槽 1。
  void LoadMotions(const Rom& rom, Library& library, const Song& song) {
    const Chart* chart = song.Choose();
    for (auto& candidate : song.charts)
      if (candidate.path.filename() == tl.script.name)
        chart = &candidate;
    for (int i = 0; i < int(tl.motions.size()); ++i) {
      const auto& cue = tl.motions[i];
      if (cue.performer != performer)
        continue;
      cues.push_back(i);
      if (!clips.contains(cue.index))
        clips[cue.index] =
            library.Get(song.Motion(performer, cue.index, chart));
    }
    if (cues.empty() && performer == 0)
      clips[1] = library.Get(song.Motion(performer, 1, chart));
    // 仅身体动作需要这个播放模式。表情、手势和物理预演仍以明确的局部帧采样。
    for (const auto& [_, clip] : clips) {
      if (!clip)
        continue;
      const auto header =
          rig::OsageMotion::Load(rom, clip->set, clip->motion_id);
      if (header.Sequential())
        looping.insert(clip->motion_id);
      const auto keys = header.SizePivots();
      if (!keys.empty())
        size_pivots.try_emplace(clip->motion_id, keys.begin(), keys.end());
    }
    LinkClocks();
  }

  // 对每一位演员在绑定实际 MOT 编号之后串接局部时钟。仅修改播放器持有
  // 的副本，调用者的时间轴仍描述脚本发出的原始参数。隐藏时的暂存与再次
  // 显示由另一条路径处理，不能从上次可见的循环片段推断起点。
  void LinkClocks() {
    keep_clock.resize(tl.motions.size());
    auto visible = [&](double time) {
      auto placement = tl.Place(performer, time);
      return !placement || placement->visible;
    };
    for (int i : cues) {
      auto& cue = tl.motions[i];
      // 251DF8 和 251EAF 只在脚本起点或显式指定起帧时强制重选。
      // 77、91 在隐藏期间也会立刻改速。同一 MOT 要继承刚播放到的局部帧。
      const bool direct = cue.resume_edit;
      if (cue.previous < 0 || cue.previous >= i ||
          (!direct && cue.lookup_frame != 0) || cue.playdata_ns > 0)
        continue;
      const auto& prior = tl.motions[cue.previous];
      if (prior.performer != performer)
        continue;
      const auto& clip = clips.at(cue.index);
      const auto& old = clips.at(prior.index);
      if (!clip || !old || old->motion_id != clip->motion_id ||
          (!direct && (!visible(prior.time) ||
                       !visible(std::nextafter(cue.time, prior.time)) ||
                       !visible(cue.time))))
        continue;
      keep_clock[i] = true;
      cue.frame = static_cast<float>(
          LocalFrame(*clip, prior.FrameAt(cue.time, clip->frames), &prior));
      cue.blend_seconds = 0;
    }
  }

  // 两侧 IK 已完成，修正前臂后只重建两侧手臂和辅助骨。静止绑定和眼球
  // 历史无需处理，加载快照和实际播放则要使用同一对挂点和碰撞体。
  void SolveSleeveContact(Pose& pose) const {
    if (rig::solver::SeparateSleeves(sleeve_radius, pose.world, pose.local))
      pose.Rebuild(target, 102, 165);
  }

  // 252706 仅保留 0–3 四种模式，其他整数按千分比直接除，不限于 0.1–4。
  float ScaleAt(double time) const {
    for (auto it = tl.sizes.rbegin(); it != tl.sizes.rend(); ++it) {
      if (it->performer != performer || it->time > time)
        continue;
      const int mode = it->mode;
      return static_cast<unsigned>(mode) < sizes.size() ? sizes[mode].scale
                                                        : mode / 1000.f;
    }
    return sizes[3].scale;
  }

  // 25275C 同步写 CABEE0 和 CABEF8。显式千分倍率只写比例，不能抹去
  // 上一次预设的 Y 补偿。模式 3 沿用装配时的初始预设。
  float HeightOffsetAt(double seconds) const {
    for (auto it = tl.sizes.rbegin(); it != tl.sizes.rend(); ++it) {
      if (it->performer != performer || it->time > seconds ||
          static_cast<unsigned>(it->mode) >= sizes.size())
        continue;
      return sizes[it->mode].height;
    }
    return sizes[3].height;
  }

  // Cross 的所有活动层共用当前倍率。递归中 end 是上一段的结束时刻，
  // advance 累加之后各段实际走过的局部帧，rate 用于对外报告当前有效倍率。
  struct CrossClock {
    double end;
    double advance;
    float rate;
  };

  // 恢复被打断的混合。实时主层按自己的派发年龄推进，其余层仍按演出时间。
  // 旧层先分别解算 IK，再混合局部旋转。冻结和普通 SET_MOTION 保留各自语义。
  void Prior(const MotionCue& cue, double time, CrossClock clock,
             std::vector<rig::MotionLayer>& layers, std::deque<Pose>& work,
             std::size_t depth = 0, const CrossPhase* cross = nullptr) const {
    const float duration = static_cast<float>(cue.blend_seconds * 60.);
    if (depth >= 32 ||
        (cross ? duration - cross->elapsed <= 1.e-6f : !cue.Blending(time)))
      return;
    const auto& previous = tl.motions.at(cue.previous);
    auto it = clips.find(previous.index);
    if (it == clips.end() || !it->second) {
      layers.resize(1);
      layers[0].weight = 1;
      return;
    }
    auto& clip = *it->second;
    double sample = cue.transition == 2 ? cue.time : time;
    Values old;
    if (cue.transition == 1) {
      // 501E9A → 44A020 统一更新列表的速度，502019 → 44A0E0
      // 再逐层推进。零倍率能停止旧层的局部帧，不会停止 Cross 权重。
      clock.advance += (clock.end - cue.time) * 60. * cue.rate;
      clock.end = cue.time;
    } else {
      clock = {sample, 0., previous.rate};
    }
    const double frame = LocalFrame(
        clip,
        cross ? cross->prior
              : previous.FrameAt(clock.end, clip.frames) + clock.advance,
        &previous);
    const double weight = cross ? cross->elapsed / duration
                                : (time - cue.time) / cue.blend_seconds;
    layers.back().weight = float(weight);
    layers.push_back(Layer(clip, frame, &previous));
    layers.back().rate = clock.rate;
    clip.Sample(frame, old);
    if (work.size() <= depth + 1)
      work.emplace_back();
    work[depth + 1].Primary(source, old);
    Prior(previous, sample, clock, layers, work, depth + 1);
    work[depth].Blend(source, work[depth + 1], float(1 - weight));
  }

  // 允许 DSC 在两个物理步之间重申同一片段。只有动作、速率、局部时钟都连续的
  // 无混合重申才能回看左端。真正的换动作、重新定位或首次出场仍按指令时刻生效。
  const MotionCue* LeftContinuation(const MotionCue& cue, const Clip& clip,
                                    double from) const {
    const MotionCue* left = &cue;
    while (left->time > from + .00001) {
      if (left->previous < 0 || left->blend_seconds > 0)
        return nullptr;
      const auto& prior = tl.motions.at(left->previous);
      const double at = left->time;
      // 两条基准时间都按 10 微秒量化，另为单精度局部帧号留一个舍入单位。
      const double tolerance =
          .0012 * cue.rate +
          std::numeric_limits<float>::epsilon() * clip.frames;
      if (prior.index != cue.index || prior.rate != cue.rate ||
          prior.Blending(at) ||
          std::abs(prior.FrameAt(at, clip.frames) -
                   left->FrameAt(at, clip.frames)) > tolerance)
        return nullptr;
      left = &prior;
    }
    return left->Blending(from) ? nullptr : left;
  }

  // 演员将在下一固定步隐藏或离散换位时，MOT 的右端数据可能是另一场的待机位置。
  // 仅在这个不完整的可见区间保留左端局部姿态，连续的外层平移另行求值。
  // 时间单位为秒。显隐、透明度、相机和物理时钟仍使用真正的显示时刻。
  double VisiblePoseTime(double seconds, const Clip& clip,
                         const MotionCue*& cue) const {
    const double tick = seconds * 60;
    const double left = std::floor(tick + 1.e-6);
    if (tick <= left + 1.e-6)
      return seconds;
    const auto visible = [&](double at) {
      const auto slot = tl.Place(performer, at);
      return (!slot || slot->visible) && tl.ActorAlpha(performer, at) > 0;
    };
    const double from = left / 60.;
    if (cue && cue->Blending(seconds))
      return seconds;
    const auto* source_cue = cue;
    if (cue && cue->time > from + .00001) {
      source_cue = LeftContinuation(*cue, clip, from);
      if (!source_cue)
        return seconds;
    }
    const bool hiding = !visible((left + 1) / 60.) && visible(from);
    const bool boundary =
        std::binary_search(boundaries.begin(), boundaries.end(), int(left) + 1);
    const double first = LocalFrame(
        clip, source_cue ? source_cue->FrameAt(from, clip.frames) : left,
        source_cue);
    if (!hiding && !StraddlesCut(clip, source, first,
                                 source_cue ? source_cue->rate : 1., boundary))
      return seconds;
    // 保持姿态时同步选择左端的 OPD 和装备参数，不能只换骨骼而沿用新段的 SKP。
    cue = source_cue;
    return from;
  }

  // 只给脚本边界的右侧固定步标记换位。显隐、混合和换片段沿用各自的处理路径。
  // 左端姿态也必须来自当前片段，不能用新片段的首帧倒推出上一个动作的末帧。
  bool JumpsAtStep(double seconds, const Clip& clip,
                   const MotionCue* cue) const {
    const double tick = seconds * 60;
    const int step = static_cast<int>(std::round(tick));
    if (step < 1 || std::abs(tick - step) > 1.e-6 ||
        !std::binary_search(boundaries.begin(), boundaries.end(), step))
      return false;
    const double from = (step - 1) / 60.;
    const auto* left = cue ? LeftContinuation(*cue, clip, from) : nullptr;
    if (cue && (!left || cue->Blending(seconds)))
      return false;
    return IsolatedHeadJump(
        clip, source,
        LocalFrame(clip, left ? left->FrameAt(from, clip.frames) : step - 1,
                   left),
        left ? left->rate : 1., true);
  }

  // 同一时间戳选最后一条动作。未指定动作的主角允许从槽 1 取默认片段。
  const Clip* ClipAt(double seconds, const MotionCue*& cue,
                     const MotionCue** next = nullptr) const {
    cue = nullptr;
    if (!cues.empty()) {
      auto it = std::upper_bound(
          cues.begin(), cues.end(), seconds,
          [&](double t, int i) { return t < tl.motions[i].time; });
      if (it == cues.begin())
        return nullptr;
      cue = &tl.motions[*std::prev(it)];
      if (next && it != cues.end())
        *next = &tl.motions[*it];
    }
    auto it = clips.find(cue ? cue->index : 1);
    return it == clips.end() ? nullptr : it->second.get();
  }

  // 首条指令前和缺失动作都保持隐藏。
  std::optional<PartialTracks::EyeState> SamplePose(
      std::vector<rig::MotionLayer>& layers, double seconds,
      float merged_ratio = 0.f) {
    const MotionCue* cue = nullptr;
    const MotionCue* next = nullptr;
    const Clip* selected = ClipAt(seconds, cue, &next);
    if (!selected)
      return {};
    const auto& clip = *selected;
    const double requested = seconds;
    const bool runtime_pose = merged_ratio > 0.f;
    if (!runtime_pose)
      seconds = VisiblePoseTime(seconds, clip, cue);
    double frame = cue ? cue->FrameAt(seconds, clip.frames) : seconds * 60;
    if (runtime_pose)
      frame = RuntimeFrame(clip, cue, seconds, frame, merged_ratio);
    else
      frame = LocalFrame(clip, frame, cue);
    // 实机在同一 MOT 重申前停在本段最后一个完整样本。动作内的位移或
    // 演员隐藏本身不截断轨道，否则亚帧挂点会落后一整步。
    if (runtime_pose && cue && next && cue->index == next->index &&
        next->blend_seconds <= 0 && !cue->Blending(seconds) && cue->rate > 0 &&
        next->SkinFrame() > 0) {
      const double end = cue->FrameAt(next->time, 0);
      if (std::abs(end - next->SkinFrame()) < .0012 &&
          next->SkinFrame() > cue->SkinFrame())
        frame = std::min(frame, next->SkinFrame() - 1.);
    }
    clip.Sample(frame, values);
    if (requested != seconds) {
      const double displayed = LocalFrame(
          clip, cue ? cue->FrameAt(requested, clip.frames) : requested * 60,
          cue);
      FollowCarrier(clip, frame, displayed, cue ? cue->rate : 1., values);
    }
    auto& pose = poses.front();
    pose.Primary(source, values);
    layers.push_back(Layer(clip, frame, cue));
    layers.front().held = seconds != requested;
    layers.front().head_jump =
        !layers.front().held && JumpsAtStep(seconds, clip, cue);
    if (cue)
      Prior(*cue, seconds, {seconds, 0., cue->rate}, layers, poses, 0,
            runtime_pose && phase->cross ? &*phase->cross : nullptr);
    auto eyes =
        tracks->Apply(pose, source, values, seconds, clip, frame, merged_ratio);
    pose.Rebuild(target);
    return eyes;
  }

  // 445A80 的外层变换采用列向量 T * Rz * Ry * Rx。多轴旋转不能套用相机的偏航顺序，
  // 否则 PV604 等曲目在房间翻转时会将演员转到镜头后方。位移以米计，除去后续身高倍率。
  static Mat OuterTransform(const Values& channels, float height_scale) {
    return rig::Mul(rig::Translate(Read(channels, 576) / height_scale),
                    Rotation(Read(channels, 579)));
  }

  // 历史样本和当前帧必须按各自的 DSC 位置、朝向、身高变换到同一舞台空间。
  Mat ModelTransform(float height_scale,
                     const std::optional<Placement>& placement) const {
    auto model = rig::Scale({height_scale, height_scale, height_scale});
    if (placement) {
      auto xyz = rig::Translate({placement->x, placement->y, placement->z});
      model = rig::Mul(xyz, rig::Mul(rig::RotY(placement->yaw), model));
    }
    return model;
  }

  // 4DDC20 使用未缩放的根骨 P。60 开启时只给根骨加预设高度，关闭时按
  // 505E71 的缺省支点或 MOTHEAD 0x48 算 Q。将 Q−sP 写回显示矩阵 B×A，
  // 令眼球、服装和关联道具共享一次修正，物理仍使用原来的运动根。
  Mat DisplayModel(double seconds, float scale,
                   const std::optional<Placement>& placement,
                   const rig::MotionLayer& layer, const Mat& outer,
                   const Mat& root,
                   const EditCameraClock* clock = nullptr) const {
    auto model = ModelTransform(scale, placement);
    const auto enabled = tl.HeightAdjustment(performer, seconds);
    const auto keys = size_pivots.find(layer.motion_id);
    // 505E71 未收到支点键时仍锁定 XZ。直接返回会让高矮角色随根骨侧移。
    const float height = enabled.value_or(false) ? HeightOffsetAt(seconds) : 0;
    if (scale == 1.f && height == 0.f)
      return model;
    const auto base =
        ModelTransform(1.f, tl.MotionPlacement(performer, seconds, clock));
    const auto p = rig::TransformPoint(base, rig::Pos(rig::Mul(outer, root)));
    auto q = p;
    if (enabled.value_or(false)) {
      q.y += height;
    } else {
      SizePivot pivot;
      if (keys != size_pivots.end()) {
        for (const auto& key : keys->second) {
          if (key.frame > layer.frame)
            break;
          pivot = key;
        }
      }
      const auto scaled = pivot.center + (p - pivot.center) * scale;
      q = {pivot.locked[0] ? p.x : scaled.x, pivot.locked[1] ? p.y : scaled.y,
           pivot.locked[2] ? p.z : scaled.z};
    }
    // model 已含 62 的世界轴偏移，不能再对它缩放或以它为支点。
    const auto delta = (q - p * scale) + rig::Pos(base) * (scale - 1.f);
    model[12] += delta.x;
    model[13] += delta.y;
    model[14] += delta.z;
    return model;
  }

  // 回看镜头仰角不能消费动作相位、上帧眼球或碰撞状态。常见的非混合片段只
  // 需 9 个 MOT 标量。发生混合或骨架带非零腹部偏移时，用局部工作区重建。
  std::optional<Vec> CameraAnchorAt(double seconds) const {
    if (!std::isfinite(seconds))
      return {};
    const MotionCue* cue = nullptr;
    const auto* clip = ClipAt(seconds, cue);
    if (!clip)
      return {};
    const double time = VisiblePoseTime(seconds, *clip, cue);
    auto local = [&](double t) {
      const double raw = cue ? cue->FrameAt(t, clip->frames) : t * 60.;
      return LocalFrame(*clip, raw, cue);
    };
    const double frame = local(time);
    const bool simple = root_at_abdomen && (!cue || !cue->Blending(time));
    Values channels{};
    if (simple)
      clip->SampleRoot(frame, channels);
    else
      clip->Sample(frame, channels);
    if (time != seconds)
      FollowCarrier(*clip, frame, local(seconds), cue ? cue->rate : 1.f,
                    channels);
    const float scale = ScaleAt(seconds);
    const auto outer = OuterTransform(channels, scale);
    const auto layer = Layer(*clip, frame, cue);
    auto root = rig::Translate(Read(channels, 0));
    auto abdomen = root;
    if (!simple) {
      const int node = target.Find("n_hara");
      if (node < 0)
        return {};
      std::deque<Pose> work(1);
      auto& pose = work.front();
      pose.Primary(source, channels);
      if (cue && cue->Blending(time)) {
        std::vector<rig::MotionLayer> layers{layer};
        Prior(*cue, time, {time, 0., cue->rate}, layers, work);
      }
      pose.Rebuild(target);
      root = pose.world[0];
      abdomen = pose.world[node];
    }
    const auto model = DisplayModel(
        seconds, scale, tl.Place(performer, seconds), layer, outer, root);
    const auto world = rig::Pos(rig::Mul(model, rig::Mul(outer, abdomen)));
    return std::isfinite(rig::Length2(world)) ? std::optional(world)
                                              : std::nullopt;
  }

  // 在最终采样前复用姿态工作区。隐藏、动作缺失或相机无效时中断该演员的历史。
  std::optional<Eyes> EyeTargetAt(double seconds,
                                  PartialTracks::HeadState& head) {
    auto placement = tl.Place(performer, seconds);
    if ((placement && !placement->visible) ||
        tl.ActorAlpha(performer, seconds) <= 0)
      return {};
    history_layers.clear();
    if (!SamplePose(history_layers, seconds))
      return {};
    float height_scale = ScaleAt(seconds);
    const auto outer = OuterTransform(values, height_scale);
    auto to_world = rig::Mul(
        DisplayModel(seconds, height_scale, placement, history_layers.front(),
                     outer, poses.front().world[0]),
        outer);
    return tracks->CameraRotations(poses.front(), target, tl, seconds, to_world,
                                   head, 1);
  }

  struct EyeHistory {
    std::optional<Eyes> previous;
    float step{1};
    PartialTracks::HeadState head{};
  };

  // 头部拒绝域和相机死区不会像眼球滤波一样在 64 帧内衰减。检查点只提交整步，
  // 显示插值使用副本，防止暂停、重复绘制或不同呈现帧率改变下一步结果。
  struct HeadReplay {
    double start{};
    int count{};
    EyeHistory history{};
    double last{};
  } head_replay;

  // 头部按开启时刻重放。切镜只重置眼球平滑，低权重转头仍参与眼球父空间计算。
  EyeHistory ReplayHead(double seconds, double start) {
    double elapsed = (seconds - start) * 60;
    if (!(elapsed > 0) || elapsed > std::numeric_limits<int>::max())
      return {};
    const int count = int(std::ceil(elapsed - 1e-9));
    auto& replay = head_replay;
    if (start != replay.start || count < replay.count)
      replay = {start};
    auto& prior = replay.history;
    while (replay.count < count) {
      const double time = start + replay.count / 60.;
      const auto smooth = tracks->HistoryStart(tl, time);
      auto target_eyes = EyeTargetAt(time, prior.head);
      if (smooth && *smooth <= replay.last && prior.previous && target_eyes)
        target_eyes =
            PartialTracks::FilterEyes(*prior.previous, *target_eyes, 1);
      prior.previous = target_eyes;
      ++replay.count;
      replay.last = time;
    }
    auto result = prior;
    const auto smooth = tracks->HistoryStart(tl, seconds);
    if (!smooth || *smooth > replay.last)
      result.previous.reset();
    result.step = float(elapsed - count + 1);
    return result;
  }

  // 从本次开关过渡结束或最近切镜点开始按 60 Hz 取样。只回放严格早于当前时刻
  // 的整帧，最后一段以真实分数帧步长混合。缓存命中与否都得到同一组目标。
  EyeHistory ReplayEyes(double seconds) {
    if (auto start = tracks->HeadStart(seconds))
      return ReplayHead(seconds, *start);
    auto start = tracks->HistoryStart(tl, seconds);
    if (!start)
      return {};
    double elapsed = (seconds - *start) * 60;
    if (!(elapsed > 0) || elapsed > std::numeric_limits<int>::max())
      return {};
    int count = int(std::ceil(elapsed - 1e-9));
    std::optional<Eyes> prior;
    for (int i = std::max(0, count - int(eye_cache.size())); i < count; ++i) {
      double time = *start + i / 60.;
      auto& sample = eye_cache[i % eye_cache.size()];
      if (sample.time != time) {
        PartialTracks::HeadState head;
        sample = {time, EyeTargetAt(time, head)};
      }
      if (prior && sample.target)
        prior = PartialTracks::FilterEyes(*prior, *sample.target, 1);
      else
        prior = sample.target;
    }
    return {prior, float(elapsed - count + 1)};
  }

  // 所有轨道从同一歌曲时间重求，隐藏或跳转后不沿用上一帧的动作层。
  bool Sample(MotionPlayer& player, double seconds, float merged_ratio,
              const EditCameraClock* camera_clock) {
    player.layers.clear();
    if (!std::isfinite(seconds))
      return false;
    auto placement = tl.Place(performer, seconds, camera_clock);
    player.opacity = tl.ActorAlpha(performer, seconds);
    player.visible = (!placement || placement->visible) && player.opacity > 0;
    // 隐藏的替身也可作为 81 的跟随目标，单点定位同样需要此骨架。
    if (merged_ratio <= 0.f && !player.visible && !tl.camera_follows)
      return false;
    auto history = ReplayEyes(seconds);
    auto eyes = SamplePose(player.layers, seconds, merged_ratio);
    if (!eyes)
      return false;

    auto& pose = poses.front();
    float height_scale = ScaleAt(seconds);
    auto outer = OuterTransform(values, height_scale);
    player.model =
        DisplayModel(seconds, height_scale, placement, player.layers.front(),
                     outer, pose.world[0], camera_clock);
    // 直接取运动根的平移，避免从舞台大坐标减去显示偏移产生额外舍入误差。
    motion_model = ModelTransform(
        height_scale, tl.MotionPlacement(performer, seconds, camera_clock));
    auto* live_eyes = merged_ratio > 0.f ? &eye_phase : nullptr;
    if (auto target_eyes = tracks->CameraRotations(
            pose, target, tl, seconds, rig::Mul(player.model, outer),
            history.head, history.step, camera_clock, live_eyes)) {
      if (history.previous && !(live_eyes && live_eyes->transitioning))
        *target_eyes = PartialTracks::FilterEyes(*history.previous,
                                                 *target_eyes, history.step);
      PartialTracks::ApplyEyes(pose, target, *target_eyes);
    }
    SolveSleeveContact(pose);
    tracks->Finish(pose.world, player.rest, seconds, *eyes);
    for (std::size_t i = 0; i < player.world.size(); ++i)
      player.world[i] = rig::Mul(outer, pose.world[i]);
    return true;
  }
};

MotionPlayer::MotionPlayer(const Rom& rom, const Song& song,
                           const ChartTimeline& timeline, int performer,
                           std::string_view character)
    : data_(std::make_unique<Data>(
          rom, song, timeline, performer,
          mot::Upper(character.substr(0, character.find(':'))), rest)) {
  // 直接使用角色代号的工具不隐式选择服装。完整造型按角色及服装号读取一次。
  data_->sleeve_radius = rig::solver::SleeveRadius(rom, character);
  world = rest;
}

MotionPlayer::~MotionPlayer() = default;
MotionPlayer::MotionPlayer(MotionPlayer&&) noexcept = default;
MotionPlayer& MotionPlayer::operator=(MotionPlayer&&) noexcept = default;

const rig::Mat& MotionPlayer::MotionModel() const {
  return data_->motion_model;
}

void MotionPlayer::SetSinging(double seconds, bool enabled) {
  data_->tracks->SetSinging(seconds, enabled);
}

void MotionPlayer::ResetPhase() {
  data_->phase.reset();
  data_->eye_phase = {};
  data_->tracks->ResetSinging();
}

bool MotionPlayer::Sample(double seconds, float merged_ratio,
                          const EditCameraClock* camera_clock) {
  if (!(merged_ratio > 0 && std::isfinite(merged_ratio))) {
    data_->phase.reset();
    data_->eye_phase = {};
    merged_ratio = 0;
  }
  if (data_->Sample(*this, seconds, merged_ratio, camera_clock))
    return true;
  data_->phase.reset();
  data_->eye_phase = {};
  visible = false;
  return false;
}

rig::MotionLayer MotionPlayer::PhysicsLayer(int index) const {
  const auto it = data_->clips.find(index);
  if (it == data_->clips.end() || !it->second)
    return {};
  return Layer(*it->second, 0., nullptr);
}

std::optional<rig::Vec> MotionPlayer::CameraAnchorAt(double seconds) const {
  return data_->CameraAnchorAt(seconds);
}

// clips 的键为 DSC 槽号，物理快照的键使用 mot_db 的动作编号。只在预演时
// 查找已加载的只读曲线，临时姿态沿用常规 CMN 解算和角色骨架重建。
bool MotionPlayer::SamplePhysicsClip(int motion_id, double frame,
                                     double seconds, Matrices& joints,
                                     Mat& placement) const {
  if (motion_id < 0 || !std::isfinite(frame) || frame < 0 ||
      !std::isfinite(seconds))
    return false;
  const auto& data = *data_;
  const auto it = std::find_if(
      data.clips.begin(), data.clips.end(), [motion_id](const auto& entry) {
        return entry.second && entry.second->motion_id == motion_id;
      });
  if (it == data.clips.end() || frame > it->second->frames - 1)
    return false;
  Values channels;
  it->second->Sample(frame, channels);
  Pose pose;
  pose.Primary(data.source, channels);
  pose.Rebuild(data.target);
  data.SolveSleeveContact(pose);
  const float scale = data.ScaleAt(seconds);
  const auto outer = Data::OuterTransform(channels, scale);
  placement = data.ModelTransform(
      scale, data.tl.MotionPlacement(data.performer, seconds));
  for (std::size_t i = 0; i < joints.size(); ++i)
    joints[i] = rig::Mul(outer, pose.world[i]);
  return true;
}

int MotionPlayer::Find(std::string_view bone) const {
  return data_->target.Find(bone);
}

std::string_view MotionPlayer::Name(int node) const {
  if (static_cast<unsigned>(node) >= world.size())
    return {};
  return data_->target.names[node];
}

void MotionPlayer::Hierarchy(std::array<int, 201>& parents) const {
  for (const auto& control : data_->target.controls) {
    int j = control.node;
    parents[j] = control.parent;
    if (control.type < 4)
      continue;
    int last = j + (control.type == 4 ? 2 : 3);
    for (int i = j + 1; i <= last; ++i)
      parents[i] = i - 1;
  }
}

void MotionPlayer::IkGoals(std::vector<rig::IkGoal>& output) const {
  output.clear();
  if (!visible)
    return;
  // 由根节点恢复 MOT 外层变换，再应用 DSC 放置。类型 4 仅有朝向，不输出末端目标。
  const auto outer =
      rig::Mul(world[0], rig::Inverse(data_->poses.front().world[0]));
  const auto placement = rig::Mul(model, outer);
  for (const auto& c : data_->source.controls)
    if (c.type > 4 && !c.auxiliary)
      output.push_back(
          {c.node + 3,
           rig::TransformPoint(placement, mot::Read(data_->values, c.offset))});
}

}  // namespace anydiva
