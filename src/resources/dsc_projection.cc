#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "actors/ageage.h"
#include "resources/dsc.h"
#include "resources/dsc_internal.h"
#include "resources/edit_effect.h"
#include "resources/rom.h"

// 每次装载分支时按文件顺序构造稀疏轨道。装备和编辑特效也在这里复用相同的指令规则。
namespace anydiva {
namespace {

using dsc_internal::operator-;
using dsc_internal::kPi;

constexpr float kRadiansPerMillidegree = kPi / 180000.f;

// DSC 坐标先换算距离单位，再沿场景的 Y 轴转到当前朝向。
DscVector RotateAboutY(DscVector a, float angle) {
  float c = std::cos(angle), s = std::sin(angle);
  return {a.x * c + a.z * s, a.y, a.z * c - a.x * s};
}

// 仅显式传递演出位置的指令更新当前角色，其他指令沿用上下文。
int SelectPerformer(int current, int op, int value) {
  switch (op) {
    case 2:
    case 3:
    case 4:
    case 5:
    case 7:
    case 8:
    case 18:
    case 19:
    case 20:
    case 21:
    case 22:
    case 23:
    case 29:
    case 33:
    case 37:
    case 46:
    case 47:
    case 50:
    case 56:
    case 57:
    case 59:
    case 60:
    case 61:
    case 62:
    case 64:
    case 69:
    case 70:
    case 71:
    case 72:
    case 85:
    case 87:
    case 90:
    case 96:
    case 101:
      return value;
    default:
      return current;
  }
}

// 105 自带目标槽，并不改变其他 EDIT 指令的当前演员。保留未知通道供调试，不生成伪事件。
bool IsValidAgeAgeTarget(std::span<const int> args) {
  return static_cast<unsigned>(args[0]) < 6 &&
         static_cast<unsigned>(args[1]) <= 2;
}

// 0x2538AF → 0x509F80 → 0x4E1BC0 直接写入 p2/1000，p1 不指定渐变时长。
// 负值恢复角色默认步长。原始谱面均为非负，当前求解器的缺省步长是 1 帧。
float OsageStepScale(int value) {
  return value < 0 ? 1.f : value * .001f;
}

// 将口型、眼神、表情和眨眼指令投影到面部事件，保留各自的过渡时间与权重。
bool ProjectFace(ChartTimeline& timeline, double now, int performer, int op,
                 std::span<const int> args) {
  auto add = [&](int cmd, int index, int ms = 0, int weight = 1000,
                 int secondary = 0) {
    if (static_cast<unsigned>(performer) >= 6)
      return;
    if (ms == -1 && (cmd == 18 || cmd == 19 || cmd == 21))
      ms = 100;
    if (weight < 0 || weight > 1000)
      weight = 1000;
    // 252DA8 的编辑口型显式传入毫秒。负数也不表示 MOUTH_ANIM 的默认 100 ms。
    if (cmd != 78 && cmd != 80)
      ms = std::max(0, ms);
    timeline.faces.push_back(
        {now, performer, cmd, index, ms, weight, secondary});
  };
  auto camera_weight = [](int value) {
    return value == -1 ? 1000 : std::clamp(value, 0, 1000);
  };
  switch (op) {
    case 18:
      add(18, args[1], args[2]);
      break;
    case 19:
      add(19, args[2], args[3], args[4]);
      break;
    case 21:
    case 22:
      add(op, args[1], args[2], args[3]);
      break;
    case 23:
      add(23, args[1] == 1, args[2], camera_weight(args[3]),
          camera_weight(args[4]));
      break;
    case 30:
    case 78:
      add(op, args[0], op == 78 ? args[1] : 0);
      if (op == 30 && args.size() == 2)
        add(36, args[1], 100);
      break;
    case 36:
    case 80:
      add(op, args[0], op == 80 ? args[1] : 100);
      break;
    case 40:
      // 509B50 与 509B40 先写自动眨眼，再由 509620 立即采用眼睑码。
      add(56, args[0] == 0);
      add(18, args[0] == 0 || args[0] == 1 ? 2 : 1);
      break;
    case 41:
    case 79:
      add(op, args[0], op == 79 ? args[2] : 0, 1000, std::max(0, args[1]));
      break;
    case 56:
      add(56, args[1] != 0);
      break;
    case 75:
      if (args[0] != 2 && args[0] != 3)
        add(56, args[0] != 1);
      // 252FA4 直接换算帧数，不进入 18 的 -1 默认时长分支。5097CA 遇到
      // 非正的局部闭眼权重则释放回表情，超过片段末帧按末帧采样。
      add(18,
          args[0] == 2   ? 1
          : args[0] == 3 ? 3
                         : 2,
          std::max(0, args[1]), std::clamp(args[2], 0, 1000));
      break;
    default:
      return false;
  }
  return true;
}

// 只更新当前指令指定的画面通道。切换混合模式不改变已有渐变的起点和进度。
bool UpdateVisual(DscVisual& state, double now, int op,
                  std::span<const int> args) {
  auto triple = [&](int i) {
    return DscVector{args[i] * .001f, args[i + 1] * .001f, args[i + 2] * .001f};
  };
  switch (op) {
    case 52:
      state.fade = DscVisual::Fade{now,
                                   args[0] * .001,
                                   args[1] * .001f,
                                   args[2] * .001f,
                                   triple(3),
                                   state.fade ? state.fade->mode : 0};
      break;
    case 53: {
      auto low = triple(0), width = triple(3) - low;
      if (std::min({std::abs(width.x), std::abs(width.y), std::abs(width.z)}) <
          .0001f)
        state.tone = DscVisual::Tone{{1, 1, 1}, {}};
      else
        state.tone = DscVisual::Tone{
            {1 / width.x, 1 / width.y, 1 / width.z},
            {-low.x / width.x, -low.y / width.y, -low.z / width.z}};
      break;
    }
    case 54:
      state.saturation = args[0] * .001f;
      break;
    case 55:
      // 原版 0x4A0660 对越界模式直接返回，不切换到脚本槽。
      if (static_cast<unsigned>(args[0]) > 2)
        return false;
      if (!state.fade)
        state.fade.emplace();
      state.fade->mode = args[0];
      break;
    case 88:
      if (args[3] == 0)
        state.chara_position = triple(0);
      else if (args[3] == 1)
        state.stage_position = triple(0);
      else
        return false;
      break;
    case 103:
      state.chara = args[0];
      state.chara_position.reset();
      break;
    case 104:
      state.stage = args[0];
      state.stage_position.reset();
      break;
    case 106:
      if (args[0] < 0 && args[1] < 0)
        state.pse.reset();
      else
        state.pse = std::array{args[0] * .001f, args[1] * .001f};
      break;
    default:
      return false;
  }
  return true;
}

// 原版 0x24B416 使用效果文件号查询 0xBEA050 的 84 项标志，与曲目内的槽号无关。
// 扩展文件没有原版循环标记，按单次动画处理。速度为零时仍停在设定帧。
constexpr bool EditEffectLoops(int id) {
  return (id >= 0 && id <= 17) || (id >= 26 && id <= 54) ||
         (id >= 56 && id <= 60) || (id >= 62 && id <= 70);
}

// 现有谱面中 -1 只用于停止，速度单位是千分比，零值保留当前帧。负速仍留作诊断。
bool IsSupportedEditEffect(std::span<const int> args) {
  return args[0] >= -1 && args[1] >= 0;
}

// MOVIE_PLAY、MOVIE_DISP 与 MOVIE_CUT_CHG 共用事件表，保留同一帧内启播、选槽和切层的顺序。
// 返回值只表示已识别指令，越界槽位或无效参数仍通过 routed 留给调试器检查。
bool ProjectPresentation(ChartTimeline& timeline, std::size_t command_index,
                         double now, std::span<const int> args) {
  const auto& command = timeline.script.commands[command_index];
  switch (command.op) {
    case 43:  // AET 载入时按该曲谱的 edit_effect 表绑定。-1 是显式停止。
      timeline.routed[command_index] = IsSupportedEditEffect(args);
      break;
    case 67:
      // 0x25368D 的零参数直接跳过，不会暂停已经播放的视频。
      if (args[0])
        timeline.movies.push_back({now, true, args[0]});
      else
        timeline.routed[command_index] = false;
      break;
    case 68:
      timeline.movies.push_back(
          {now, false, args[0] == 1 || args[0] == 2 ? args[0] : 0});
      break;
    case 102:
      // 2540C7 记录原始编号。-1 仅清显示，其他无效槽在采样时按 455540 回退槽零。
      timeline.movies.push_back({now, false, args[1], args[0]});
      break;
    case 73:
      break;  // SE_EFFECT 由音频模块在加载时按分支处理。
    // RenderParamTrack 在加载预设表后绑定这些轨道。现有 ROM 的 93 / 94 全部为瞬时切换。
    case 86:
      break;
    case 93:
      timeline.routed[command_index] = args[1] == 0;
      break;
    case 94:
      timeline.routed[command_index] = args[0] == 1 && args[2] == 0;
      break;
    case 95:
      timeline.dof.push_back({now, args[0] == 1, args[1], args[2]});
      break;
    case 97:
      timeline.monitors.push_back({now, args[0] == 1});
      break;
    case 98:
      if (static_cast<unsigned>(args[0]) < 5)
        timeline.captures.push_back({now, args[0]});
      // 253F1B 对无效槽也设置暂停标志，下一条 TIME 的位置由投影主循环记录。
      break;
    case 99:
      timeline.toon.push_back({now, args[0], args[1], args[2], command.offset});
      break;
    case 24:
      timeline.lyrics.push_back({now, args[0]});
      break;
    case 34:
      // 244CE0 先清旧文本。先比较再减一，负键和最小有符号数均只清屏。
      timeline.lyrics.push_back({now, args[0] > 0 ? args[0] - 1 : -1, args[1]});
      break;
    case 14:
      timeline.fields.push_back({now, std::max(0, args[0]), command.offset});
      break;
    default:
      return false;
  }
  return true;
}

// 构建期间的局部时钟。每个数据镜头通道有独立起点，角色动作按演出位置和动作编号分别计时。
struct CueOrigins {
  struct Anchor {
    int index, tick;
    bool set;
  };

  Anchor camera_start[3]{};
  std::map<int, std::map<int, int>> motion_start;
  std::map<std::pair<int, int>, std::array<std::vector<double>, 3>> item_syncs;
  std::array<bool, 6> item_slots{};
  std::array<double, 6> smooth;
  std::array<bool, 6> edit_display{};
  std::array<bool, 6> hidden{};
  std::array<std::optional<MotionCue>, 6> pending;

  // 44 从当前演员取槽，可能和显式 4 交替出现。只给实际使用编辑显隐的槽
  // 建暂存队列，普通 4 另有 2505AD 的时间处理，继续使用原有播放时间轴。
  explicit CueOrigins(const ChartTimeline& timeline) {
    smooth.fill(.2);
    const auto& script = timeline.script;
    if (std::none_of(
            script.commands.begin(), script.commands.end(),
            [](const auto& cmd) { return cmd.op == 44 || cmd.op == 61; }))
      return;
    int slot = 0;
    for (const auto& cmd : script.commands) {
      if (cmd.Control() || (cmd.op != 61 && !cmd.Enabled(timeline.branch)))
        continue;
      auto args = script.Args(cmd);
      std::array<int, 24> storage{};
      if (!script.modern)
        args = dsc_internal::AdaptLegacyArguments(cmd.op, args, storage);
      // 1047CF58 先按演员预扫所有模式 2。未选分支也可限制公共段，
      // 但不能改变当前演员、局部帧、显示状态或真正派发指令。
      if (cmd.op == 61 && args[2] == 2 && args[1] >= 0 &&
          static_cast<unsigned>(args[0]) < 6) {
        auto& gates = item_syncs[{args[0], args[1]}];
        const auto time = script.AudioTime(cmd, timeline.branch);
        gates[0].push_back(time);
        if (cmd.branch != 0)
          gates[cmd.branch].push_back(time);
      }
      if (!cmd.Enabled(timeline.branch))
        continue;
      if (cmd.op == 61 && static_cast<unsigned>(args[0]) < 6 && args[1] >= 0)
        item_slots[args[0]] = true;
      if (!args.empty())
        slot = SelectPerformer(slot, cmd.op, args[0]);
      if (cmd.op == 44 && static_cast<unsigned>(slot) < 6)
        edit_display[slot] = true;
    }
  }

  // 252D01 写入当前分支门。256EDF 在公共段接受全部门，其余只接受相同门。
  std::optional<double> NextSync(int slot, int key, int gate,
                                 double now) const {
    const auto found = item_syncs.find({slot, key});
    if (found != item_syncs.end()) {
      const auto& times = found->second[gate];
      const auto next = std::upper_bound(times.begin(), times.end(), now);
      if (next != times.end())
        return *next;
    }
    return std::nullopt;
  }

  // 250BCA、251E73 都先清旧列表再追加一条。77 和 91 直接提交且不清暂存。
  void Submit(ChartTimeline& timeline, MotionCue cue) {
    const int slot = cue.performer;
    if (static_cast<unsigned>(slot) < 6 && hidden[slot] && !cue.loop)
      pending[slot] = cue;
    else
      timeline.motions.push_back(cue);
  }

  // 2533A0–253459 用保存的起帧、过渡及倍率恢复动作，只消费一次。
  // 暂存时的脚本时间不参与局部帧推进，显示同刻的后续动作仍可覆盖它。
  void Display(ChartTimeline& timeline, int slot, double now, bool visible) {
    if (!edit_display[slot])
      return;
    hidden[slot] = !visible;
    if (visible && pending[slot]) {
      pending[slot]->time = now;
      timeline.motions.push_back(*pending[slot]);
      pending[slot].reset();
    }
  }

  // TIME 的单位为十万分之一秒，乘 0.0006 后得到 60 Hz 局部帧。通道 2 总是从首帧播放。
  bool Project(ChartTimeline& timeline, std::size_t command_index, double now,
               int performer, std::span<const int> args) {
    const auto& c = timeline.script.commands[command_index];
    const int op = c.op, tick = c.tick.value_or(0);
    switch (op) {
      case 13:
      case 66: {
        int channel = args[0], index = args[1];
        if (static_cast<unsigned>(channel) >= 3)
          break;
        auto& anchor = camera_start[channel];
        if (op == 66 || !anchor.set || anchor.index != index)
          anchor = {index, tick, true};
        if (op == 13)
          timeline.cameras.push_back(
              {now, index, c.offset,
               channel == 2
                   ? 0.f
                   : static_cast<float>((tick - double(anchor.tick)) * .0006)});
        break;
      }
      case 64:
        if (static_cast<unsigned>(args[0]) < 6)
          smooth[args[0]] = args[1] < 0 ? .2 : args[1] * .001;
        else
          timeline.routed[command_index] = false;
        break;
      case 7:
      case 8: {
        int index = args[1];
        auto& starts = motion_start[args[0]];
        if (op == 8) {
          if (index < 0)
            starts.clear();
          else
            starts[index] = tick;
          break;
        }
        auto start = starts.find(index);
        float rate = args[3] == -1 ? 1.f : std::max(0, args[3]) * .001f;
        double elapsed =
            start == starts.end() ? 0. : tick - double(start->second);
        MotionCue cue{now,
                      args[0],
                      index,
                      rate,
                      static_cast<float>(elapsed * .0006 * rate),
                      0,
                      0,
                      std::max(0, args[2]) * .001};
        // 250845 / 257B3E 先把纳秒差转为单精度，再换算到 60 Hz。
        // 播放帧可以带倍率或已向前推进，查询 SKP 和发链快照都使用独立起点。
        if (start != starts.end() && elapsed >= 0)
          cue.playdata_ns = static_cast<std::int64_t>(elapsed) * 10000;
        const float local = static_cast<float>(elapsed * 10000.) * 6.e-8f;
        if (local >= 0 && local <= 65535)
          cue.lookup_frame = static_cast<int>(local + .5f);
        Submit(timeline, cue);
        break;
      }
      case 27:
      case 77:
      case 91: {
        if (static_cast<unsigned>(performer) >= 6)
          break;
        double blend = args[2] == 1 || args[2] == 2 ? smooth[performer] : 0;
        MotionCue cue{now,
                      performer,
                      std::max(0, args[0]),
                      args[1] < 0 ? 1.f : args[1] * .001f,
                      0,
                      std::clamp(args[3], 0, 1000),
                      args[2],
                      blend};
        // 251E55–251EF9 的同一判定同时决定隐藏期直发和 508440 的循环设置。
        cue.loop = op == 77 || op == 91;
        // 251DF8 依据未扣除 MUSIC_PLAY 的 TIME 和起帧参数设置强制重选位。
        cue.resume_edit = tick != 0 && cue.start_permille == 0;
        Submit(timeline, cue);
        smooth[performer] = .2;
        break;
      }
      default:
        return false;
    }
    return true;
  }
};

// 同一角色在同一时刻的多条指令共享前一段，避免过渡混入被同帧覆盖的动作。
void LinkMotions(std::vector<MotionCue>& motions) {
  std::array<int, 6> prior;
  prior.fill(-1);
  for (std::size_t i = 0; i < motions.size(); ++i) {
    auto& cue = motions[i];
    if (static_cast<unsigned>(cue.performer) >= 6)
      continue;
    auto& last = prior[cue.performer];
    cue.previous = last >= 0 && motions[last].time == cue.time
                       ? motions[last].previous
                       : last;
    last = static_cast<int>(i);
  }
}
}  // namespace

// 在装载 AET 时才知道当前难度的槽表。按脚本顺序预积累局部帧，播放和跳转均只需二分。
std::vector<EditEffectCue> ChartTimeline::EditEffects(const Song& song) const {
  std::vector<EditEffectCue> out;
  for (const auto& cmd : script.commands) {
    if (cmd.op != 43 || !cmd.Enabled(branch))
      continue;
    auto args = script.Args(cmd);
    if (!IsSupportedEditEffect(args))
      continue;
    EditEffectCue cue;
    cue.time = script.AudioTime(cmd, branch);
    cue.index = args[0];
    cue.speed = args[1] * .001;
    auto slot = song.edit_effects.find(cue.index);
    if (cue.index >= 0 && slot != song.edit_effects.end() &&
        CanResolveEditEffect(slot->second, song.mod_definition)) {
      cue.id = slot->second;
      cue.low = song.edit_effect_low.contains(cue.index);
      cue.loop = EditEffectLoops(cue.id);
    }
    // 0x24B420 仅当循环且槽号未变时延续时钟。非循环重触发、切槽、停止均从零开始。
    if (!out.empty() && cue.loop && cue.index == out.back().index) {
      const auto& previous = out.back();
      cue.frame =
          previous.frame + (cue.time - previous.time) * 60. * previous.speed;
    }
    if (!out.empty() && cue.time == out.back().time)
      out.back() = cue;
    else
      out.push_back(cue);
  }
  return out;
}

// 只有装备专用发型时才构建此轨道。显隐与 AGEAGE_CTRL 写同一开关，必须按文件偏移处理。
std::vector<AgeAgeCue> AgeAgeCues(const ChartTimeline& timeline, int slot) {
  std::vector<AgeAgeCue> events;
  if (static_cast<unsigned>(slot) >= 6)
    return events;
  int performer = 0;
  const auto& script = timeline.script;
  for (const auto& cmd : script.commands) {
    if (cmd.Control() || !cmd.Enabled(timeline.branch))
      continue;
    auto args = script.Args(cmd);
    std::array<int, 24> storage{};
    if (!script.modern)
      args = dsc_internal::AdaptLegacyArguments(cmd.op, args, storage);
    if (!args.empty())
      performer = SelectPerformer(performer, cmd.op, args[0]);
    if ((cmd.op == 105 ? args[0] : performer) != slot)
      continue;
    AgeAgeCue cue;
    switch (cmd.op) {
      case 105:
        if (!IsValidAgeAgeTarget(args))
          continue;
        // 0x256A30 只有 0/1 可改布尔值。p4 只检测是否为 -1，p6 和 p7 直接跳过。
        cue.channel = args[1];
        if (args[2] == 0 || args[2] == 1)
          cue.opaque = args[2] != 0;
        if (args[3] != -1)
          cue.drift = args[3] * .001f;
        cue.prewarm = args[4] != -1;
        if (args[5] == 0 || args[5] == 1)
          cue.visible = args[5] != 0;
        break;
      case 4:
      case 44:
        cue.visible = args[cmd.op == 4 ? 1 : 0] == 1;
        break;
      case 57:
        if (args[1] != 31)
          continue;
        // 0x4E3954 只有全套显隐同步两侧并触发预热，单件开关不参与。
        cue.visible = args[2] == 1;
        cue.prewarm = true;
        break;
      case 70:
        cue.step = OsageStepScale(args[2]);
        break;
      default:
        continue;
    }
    cue.time = script.AudioTime(cmd, timeline.branch);
    events.push_back(cue);
  }
  return events;
}

ChartTimeline ChartTimeline::Load(const std::filesystem::path& path, int branch,
                                  std::optional<int> edit_mode) {
  return Project(DscScript::Load(path), branch, edit_mode);
}

// 保留源指令顺序。控制指令先确定结束边界，再将当前分支的普通指令分发给对应轨道。
ChartTimeline ChartTimeline::Project(DscScript source, int selected_branch,
                                     std::optional<int> edit_mode) {
  ChartTimeline timeline;
  timeline.script = std::move(source);
  timeline.branch = selected_branch;
  const auto& script = timeline.script;
  int music = script.MusicTick(selected_branch);
  timeline.music_start = music / 100000.;
  timeline.routed.resize(script.commands.size());
  // 4B1E43 保存曲目 edit 标记。只有脱离曲库单独分析脚本时才从指令集推断。
  const bool extended =
      edit_mode
          ? *edit_mode == 2
          : std::any_of(script.commands.begin(), script.commands.end(),
                        [](const auto& c) { return c.op == 74 || c.op == 81; });
  float distance = extended ? .001f : .000227f;
  std::optional<int> end_tick;
  int max_tick = 0, performer = 0;
  CueOrigins origins(timeline);
  std::optional<double> pending_capture;
  float scene_yaw = 0;
  float scene_degrees = 0;
  for (std::size_t command_index = 0; command_index < script.commands.size();
       ++command_index) {
    const auto& c = script.commands[command_index];
    int op = c.op, tick = c.tick.value_or(0);
    if (op == 1) {
      max_tick = std::max(max_tick, tick);
      if (pending_capture) {
        timeline.capture_boundaries.push_back(
            {*pending_capture, script.AudioTime(c, selected_branch)});
        pending_capture.reset();
      }
    }
    // PV_END 发出停止信号后仍需解析到 END。无 PV_END 的脚本才用 END 的时刻。
    if ((op == 32 || op == 0) && c.tick && !end_tick)
      end_tick = tick;
    if (c.Control() || !c.Enabled(selected_branch))
      continue;
    auto args = script.Args(c);
    std::array<int, 24> storage{};
    if (!script.modern)
      args = dsc_internal::AdaptLegacyArguments(op, args, storage);
    if (!args.empty())
      performer = SelectPerformer(performer, op, args[0]);
    double now = script.AudioTime(c, selected_branch);
    if (op == 98)
      pending_capture = now;
    timeline.routed[command_index] = true;
    if (ProjectFace(timeline, now, performer, op, args))
      continue;
    if (ProjectPresentation(timeline, command_index, now, args))
      continue;
    if (origins.Project(timeline, command_index, now, performer, args))
      continue;
    auto point = [&](int i, float scale) {
      return RotateAboutY(
          {args[i] * scale, args[i + 1] * scale, args[i + 2] * scale},
          scene_yaw);
    };
    switch (op) {
      case 52:
      case 53:
      case 54:
      case 55:
      case 88:
      case 103:
      case 104:
      case 106: {
        auto key =
            timeline.visual_.empty() ? VisualKey{} : timeline.visual_.back();
        if (!UpdateVisual(key.state, now, op, args)) {
          timeline.routed[command_index] = false;
          break;
        }
        // 同帧的换场和写灯按 DSC 原始顺序生效。相同场号重复出现时不能用场号代替序号。
        key.time = now;
        if (op == 88)
          (args[3] == 0 ? key.chara : key.stage).position =
              timeline.fields.size();
        if (op == 103 || op == 104) {
          auto& lamp = op == 103 ? key.chara : key.stage;
          lamp.preset = timeline.fields.size();
          lamp.position = 0;
        }
        if (!timeline.visual_.empty() && timeline.visual_.back().time == now)
          timeline.visual_.back() = key;
        else
          timeline.visual_.push_back(key);
        break;
      }
      case 63:
        scene_degrees = args[0] * .001f;
        scene_yaw = args[0] * kRadiansPerMillidegree;
        break;
      case 31:
      case 81: {
        // 24F60D–24F89A 先按千分比换算，再单独缩放机位和注视点。
        // 两次单精度乘法不能合并。始末上向量只换单位，不乘舞台比例。
        auto camera_point = [&](int i) {
          const float scale = extended ? 1.f : .227f;
          return RotateAboutY(
              {args[i] * .001f * scale, args[i + 1] * .001f * scale,
               args[i + 2] * .001f * scale},
              scene_yaw);
        };
        if (op == 81 && args[21] && static_cast<unsigned>(args[22]) < 6)
          timeline.camera_follows = true;
        timeline.edit_cameras.push_back(
            {now, args[0] * .001f, camera_point(1), camera_point(4),
             point(7, .001f), camera_point(10), camera_point(13),
             point(16, .001f), std::clamp(args[19] * .001f, 0.f, 1.f),
             args[20] < 0 ? 1.f : std::clamp(args[20] * .001f, 0.f, 4.f),
             op == 31, c.offset, op == 81 && args[21] ? args[22] : -1,
             op == 81 ? args[23] : 0});
        break;
      }
      case 49: {
        float near_plane = args[0] * .001f, degrees = args[1] * .001f;
        timeline.lenses_.push_back(
            {now, near_plane > 0 && near_plane < 6000 ? near_plane : .05f,
             degrees > 0 && degrees < 179 ? degrees : 0});
        break;
      }
      case 83:
        // 0x253A7D 反转第二参数，0xC09370 的 AET 层依次为 black 和 white。
        timeline.end_fades_.push_back(
            {now, static_cast<int>(args[0] * .001f * 60.f), args[1] != 1});
        break;
      case 38:
      case 74: {
        int axes = op == 74 ? 3 : 2;
        // 24FB03 的编辑位移先转成米，再套用 PV 比例，和相机向量相同。
        auto pos = [&](int i) {
          const auto at = [&](int n) {
            return args[n] * .001f * (extended ? 1.f : .227f);
          };
          return RotateAboutY(
              {at(i), axes == 3 ? at(i + 1) : 0.f, at(i + axes - 1)},
              scene_yaw);
        };
        int k = 1 + 2 * axes;
        // 256AC0 独立归一化两个角度；恰好半圈时选负向弧。
        auto degrees = [&](int raw) {
          float a = std::fmod(raw * .001f + scene_degrees, 360.f);
          return a > 180.f ? a - 360.f : a < -180.f ? a + 360.f : a;
        };
        float from = degrees(args[k]);
        float to = degrees(args[k + 1]);
        if (to < from)
          to += 360.f;
        if (to >= from + 180.f)
          to -= 360.f;
        timeline.moves_.push_back(
            {now, performer, args[0] * .001, pos(1), pos(1 + axes), from, to});
        break;
      }
      case 2:
      case 3:
      case 4:
      case 44:
      case 62: {
        int slot = op == 44 ? performer : args[0];
        if (static_cast<unsigned>(slot) >= 6)
          break;
        if (op == 2)
          timeline.positions_.push_back({now, slot, point(1, distance)});
        else if (op == 62)
          timeline.adjustments_.push_back({now, slot, point(1, .001f)});
        else if (op == 3)
          timeline.rotations_.push_back(
              {now, slot,
               dsc_internal::ActorYaw(args[1] * .001f + scene_degrees)});
        else {
          const bool visible = args[op == 44 ? 0 : 1] == 1;
          timeline.visibility_.push_back({now, slot, visible});
          // 2504EA / 2505EB 向该演员的所有 61 句柄广播可见位，连重复写入
          // 都能覆盖先前的单件隐藏。-1 仅为内部广播键，脚本负键已被拒绝。
          if (op == 4 && origins.item_slots[slot])
            timeline.item_animations.push_back(
                {now, slot, -1, -1, visible, std::nullopt});
          origins.Display(timeline, slot, now, visible);
        }
        timeline.placements.push_back(timeline.Place(slot, now).value());
        if (op == 44)
          timeline.instruments.push_back({now, slot, -1, 0.f, args[0] == 1,
                                          timeline.motions.size(), true});
        break;
      }
      case 48:
        timeline.routed[command_index] =
            timeline.SetEditBlush(now, performer, args[0]);
        break;
      case 69:
        timeline.winds_.push_back({now, args[0], args[2] * .001f});
        break;
      case 50:
        // 0x25227B–0x2522CC 千分值归一化后立即生效。旧版只给数值，由 AdaptLegacyArguments 补角色槽 0。
        if (static_cast<unsigned>(args[0]) < 6)
          timeline.wetness_.push_back(
              {now, args[0], std::clamp(args[1], 0, 1000) * .001f});
        else
          timeline.routed[command_index] = false;
        break;
      case 70:
        if (static_cast<unsigned>(args[0]) < 6)
          timeline.osage_steps.push_back(
              {now, args[0], OsageStepScale(args[2])});
        else
          timeline.routed[command_index] = false;
        break;
      case 71:
        // 2538F3 依次下发两个千分系数。保留原事件顺序，使同刻的后续指令可以覆盖。
        if (static_cast<unsigned>(args[0]) < 6)
          timeline.osage_follow.push_back(
              {now, args[0], args[1] * .001f, args[2] * .001f});
        else
          timeline.routed[command_index] = false;
        break;
      case 105:
        // 具体绑定取决于当前造型，Live 换装时用相同时间轴重新生成专用轨道。
        timeline.routed[command_index] = IsValidAgeAgeTarget(args);
        break;
      case 72:
        // 0x2539ED → 0x509BF0 按角色槽写布尔值，灯光参数本身不变。
        if (static_cast<unsigned>(args[0]) < 6)
          timeline.chara_colors_.push_back({now, args[0], args[1] != 0});
        else
          timeline.routed[command_index] = false;
        break;
      case 57:
        timeline.routed[command_index] =
            timeline.SetPartVisible(now, performer, args[1], args[2] == 1);
        break;
      case 39:
      case 90:
        // EDIT_SHADOW 沿用当前演员，SHADOW_CAST 的第一个参数已由 SelectPerformer 选中。
        if (static_cast<unsigned>(performer) < 6)
          timeline.SetShadow(now, performer, op == 39,
                             args[op == 39 ? 0 : 1] == 1);
        else
          timeline.routed[command_index] = false;
        break;
      case 20:
        if (static_cast<unsigned>(args[1]) < 2)
          timeline.hands.push_back(
              {now, args[0], args[1], args[2], args[3], args[4]});
        else
          timeline.routed[command_index] = false;
        break;
      case 42:
        timeline.hand_items.push_back({now, performer, -1, args[0]});
        break;
      case 47:
        if (static_cast<unsigned>(args[1]) < 2)
          timeline.hand_items.push_back({now, args[0], args[1], args[2]});
        else
          timeline.routed[command_index] = false;
        break;
      case 87:
        timeline.hand_scales.push_back({now, args[0], args[1], args[2]});
        break;
      case 59:
        timeline.sizes.push_back({now, args[0], args[1]});
        break;
      case 60:
        // 2527D8 只写补偿开关，不改变 59 设置的倍率和 62 的位移。
        if (static_cast<unsigned>(performer) < 6)
          timeline.height_adjustments_.push_back(
              {now, performer, args[1] != 0});
        else
          timeline.routed[command_index] = false;
        break;
      case 46:
        // 253486 仅选择演员，已由 SelectPerformer 更新。其余两个值不控制朝向。
        timeline.routed[command_index] = static_cast<unsigned>(performer) < 6;
        break;
      case 61:
        // 2527E8 先选演员。负键不派发，连同附带的显隐参数一起丢弃。
        if (static_cast<unsigned>(performer) < 6 && args[1] >= 0)
          timeline.item_animations.push_back(
              {now, performer, args[1], args[2], args[3],
               origins.NextSync(performer, args[1], c.branch, now)});
        else
          timeline.routed[command_index] = false;
        break;
      case 76: {
        // 2529EC 先记请求。演员是否已装入、下标是否可用由道具装配阶段判断。
        if (static_cast<unsigned>(performer) >= 6) {
          timeline.routed[command_index] = false;
          break;
        }
        const auto position = timeline.Place(performer, now);
        timeline.instruments.push_back(
            {now, performer, args[0], args[1] * .001f,
             !position || position->visible, timeline.motions.size()});
        break;
      }
      case 85:
        // 即便键为负，SelectPerformer 也已按 p0 切换了后续编辑指令的目标。
        if (static_cast<unsigned>(args[0]) < 6 && args[1] >= 0)
          timeline.item_attachments.push_back({now, args[0], args[1], args[2]});
        break;
      case 96:
      case 101: {
        int slot = args[0];
        if (static_cast<unsigned>(slot) >= 6)
          break;
        auto& track = op == 96 ? timeline.actors_ : timeline.items_;
        track.push_back({now, slot, OpacityOrigin(track, slot, now),
                         args[1] * .001f, args[2], args[3]});
        break;
      }
      default:
        timeline.routed[command_index] = op == 25 || op == 37;
        break;
    }
  }
  timeline.end_time = (double(end_tick.value_or(max_tick)) - music) / 100000.;
  LinkMotions(timeline.motions);
  return timeline;
}

}  // namespace anydiva
