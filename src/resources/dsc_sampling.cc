#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "resources/dsc.h"
#include "resources/dsc_internal.h"
#include "resources/edit_camera_clock.h"
#include "resources/rom.h"

// 沿音频时钟查询投影后的轨道。查询不依赖上一个播放时刻，暂停、跳转和倒放共用同一计算。
namespace anydiva {
namespace {

using dsc_internal::operator-;
using dsc_internal::kPi;

DscVector operator+(DscVector a, DscVector b) {
  return {a.x + b.x, a.y + b.y, a.z + b.z};
}

DscVector operator*(DscVector a, float b) {
  return {a.x * b, a.y * b, a.z * b};
}

float Dot(DscVector a, DscVector b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

DscVector Cross(DscVector a, DscVector b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

DscVector Normalize(DscVector a) {
  return a * (1 / std::sqrt(Dot(a, a)));
}

DscVector Lerp(DscVector a, DscVector b, float t) {
  return a + (b - a) * t;
}

// 零时长过渡立即取终值，避免镜头和渐变在同一时刻出现除零。
float TimeFraction(double seconds, double start, double duration) {
  return duration <= 0
             ? 1.f
             : std::clamp(static_cast<float>((seconds - start) / duration), 0.f,
                          1.f);
}

// MOVE_CAMERA 将距离和方向分开插值。无有效旋转轴时保持起始朝向。
DscVector InterpolateOrbit(DscVector from, DscVector to, float t) {
  if (t <= 0)
    return from;
  if (t >= 1)
    return to;
  float r0 = std::sqrt(Dot(from, from)), r1 = std::sqrt(Dot(to, to));
  if (r0 < 1e-6f || r1 < 1e-6f)
    return Lerp(from, to, t);
  DscVector a = from * (1 / r0), b = to * (1 / r1);
  float cosine = std::clamp(Dot(a, b), -1.f, 1.f);
  float radius = r0 + (r1 - r0) * t;
  // 255B10 初始为单位旋转，只有方向有可分辨夹角且叉积非零时才建旋转轴。
  const auto axis = Cross(a, b);
  const float sine = std::sqrt(Dot(axis, axis));
  if (std::abs(1.f - cosine) <= 1.e-6f || sine <= 1.e-6f)
    return a * radius;
  // 1A6F80 用叉积长度和点积取 atan2，避免小角度的消减误差。
  // 再从单位旋转到目标旋转做归一化线性插值，等价于混合半角的正余弦。
  const float half = .5f * std::atan2(sine, cosine);
  const float angle =
      2.f * std::atan2(t * std::sin(half), 1.f - t + t * std::cos(half));
  const auto tangent = Cross(axis * (1.f / sine), a);
  return (a * std::cos(angle) + tangent * std::sin(angle)) * radius;
}

// 右开二分让时刻相等的最后一条指令立即生效。在首条指令之前返回空指针。
template <class T>
const T* FindLastKey(const std::vector<T>& track, double time) {
  auto it =
      std::upper_bound(track.begin(), track.end(), time,
                       [](double t, const T& key) { return t < key.time; });
  return it == track.begin() ? nullptr : &*std::prev(it);
}

// 多角色共用一条稀疏轨道。先限制时间上界，再向前寻找目标角色，避免读到未来状态。
template <class T>
const T* FindLastSlotKey(const std::vector<T>& track, int slot, double time) {
  auto key = FindLastKey(track, time);
  while (key && key->slot != slot) {
    if (key == track.data())
      return nullptr;
    --key;
  }
  return key;
}

// 只在最终叠加二维图层时量化颜色。色调映射通路始终保留原始浮点值。
std::uint32_t PackArgb(float r, float g, float b, float alpha) {
  auto byte = [](float value) {
    return static_cast<std::uint32_t>(
        std::clamp(std::nearbyint(value * 255.f), 0.f, 255.f));
  };
  auto a = byte(alpha);
  return a ? (a << 24) | (byte(r) << 16) | (byte(g) << 8) | byte(b) : 0;
}

// 同一时刻只保留一份快照，后续指令在其上继续更新。新时刻继承上一份完整状态。
template <class Cue>
Cue& StateForWrite(std::vector<Cue>& track, double time) {
  if (track.empty() || track.back().time != time) {
    auto next = track.empty() ? Cue{} : track.back();
    next.time = time;
    track.push_back(next);
  }
  return track.back();
}

// 原表的默认值均为零。保留整数 NPR 模式，不把未知枚举折成 true。
int FieldInteger(const TableRow& row, const char* key) {
  auto it = row.find(key);
  if (it == row.end())
    return 0;
  const auto& text = it->second;
  const auto* end = text.data() + text.size();
  int value{};
  auto result = std::from_chars(text.data(), end, value);
  return result.ec == std::errc{} && result.ptr == end ? value : 0;
}

// 247DDD 直接用正场号寻址。清场不经过 247E3A，越界时也不伪造默认场记录。
void ApplyRenderField(const Song& song, int index, DscRenderState& state) {
  state.field = std::max(0, index);
  if (index <= 0) {
    state.stage_hidden = true;
    return;
  }
  auto it = song.field_data.find(index);
  if (song.field_length >= 0
          ? index > song.field_length
          : it == song.field_data.end() && !song.fields.contains(index))
    return;
  // 已声明范围内的空洞仍有初始化过的记录。它会清除前一场的模式和开关。
  const TableRow empty;
  const auto& row = it == song.field_data.end() ? empty : it->second;
  state.npr_type = FieldInteger(row, "npr_type");
  state.shadow_off = FieldInteger(row, "sdw_off") != 0;
  state.camera_blur = FieldInteger(row, "cam_blur") != 0;
  // 背景精灵也可与舞台并存。仅有背景且没有舞台名时才终止上一场的三维绘制。
  state.stage_hidden = song.SpriteBackdrop(index);
}

// 原版 252ECC–252EE1 将位置 1 写到 +5B4h，其余位置共用 +5B3h。
// 这里的编号是演出位置，换人、换装不会改变阴影组。
constexpr std::size_t ShadowGroup(int performer) {
  return performer == 1 ? 1 : 0;
}

// 0x4E06A0 读取角色的 15 项物件表。以 MIK 的 0xC12798 为例，编号 1、2 对应物件 292、291。
// 逐角色核对 obj_db 后用统一后缀绑定，避免 Live 换人后继续使用上一角色的物件编号。
constexpr std::array<std::string_view, 15> kBlushSuffixes{
    "",        "CHEEK_04", "CHEEK_03", "CHEEK_05",  "CHEEK_06",
    "TEAR_01", "TEAR_02",  "SUZI_07",  "IKARI_08",  "ASE_09",
    "ASE_10",  "KIRA_11",  "KIRA_12",  "NAMIDA_13", "KIRA_14"};
}  // namespace

// 247E3A 与 253F43 共用 4D8C70。两条轨道各自有序，按时刻和偏移归并即可。
DscRenderTrack::DscRenderTrack(const Song& song,
                               const ChartTimeline& timeline) {
  int stop = std::numeric_limits<int>::max();
  for (const auto& command : timeline.script.commands) {
    if (command.op == 32 || command.op == 0) {
      stop = command.offset;
      break;
    }
  }
  auto field = timeline.fields.begin();
  auto toon = timeline.toon.begin();
  keys_.reserve(timeline.fields.size() + timeline.toon.size());
  while (field != timeline.fields.end() || toon != timeline.toon.end()) {
    if (toon == timeline.toon.end() ||
        (field != timeline.fields.end() &&
         std::pair{field->time, field->offset} <=
             std::pair{toon->time, toon->offset})) {
      if (field->offset >= stop)
        break;
      auto& state = StateForWrite(keys_, field->time).state;
      ApplyRenderField(song, field->index, state);
      ++field;
    } else {
      if (toon->offset >= stop)
        break;
      auto& state = StateForWrite(keys_, toon->time).state;
      state.npr_type = toon->mode;
      // 253F43 之后只有模式 1 调用 433150，其他写入不能重设上次增益。
      if (toon->mode == 1)
        state.toon_gain =
            toon->value <= 0 ? 1.f : std::min(1.f, (toon->value - 1) * .1f);
      ++toon;
    }
  }
}

DscRenderState DscRenderTrack::Sample(double seconds) const {
  if (auto key = FindLastKey(keys_, seconds + 1e-10))
    return key->state;
  return {};
}

// 混合区间左闭右开，过渡结束的第一帧完全采用当前动作。
bool MotionCue::Blending(double seconds) const {
  return previous >= 0 && seconds >= time && seconds < time + blend_seconds;
}

// 44485F 在恰好到达末帧时回到零，多圈只保留余量。起始比例不改变循环起点。
double MotionCue::LoopFrame(double frame, int frames) {
  if (frames > 1 && frame >= frames - 1)
    return std::fmod(frame, double(frames - 1));
  return frame;
}

// 动作片段起点由局部帧和千分比偏移共同指定，动作时间以 60 Hz 换算。
double MotionCue::FrameAt(double seconds, int frames) const {
  double first = frame + start_permille * .001 * (frames > 0 ? frames - 1 : 0);
  const double local = first + (seconds - time) * 60 * rate;
  return loop ? LoopFrame(local, frames) : local;
}

int MotionCue::SkinFrame() const {
  if (lookup_frame >= 0)
    return lookup_frame;
  // SET_PLAYDATA 和 SET_MOTION 的时差以十万分之一秒表示。9.9996 对应第 10 帧。
  // 只用指令指定的局部起点，播放游标越过同名参数的帧号不会触发切换。
  if (start_permille || !std::isfinite(frame) || frame < 0 || frame > 65535)
    return -1;
  return int(std::lround(frame));
}

// 速度拐点两侧按各自跨度计算插值，首尾固定在原始镜头关键帧。
float EditCamera::Weight(double seconds) const {
  float x = TimeFraction(seconds, time, duration);
  if (x == 0 || x == 1 || speed == 1)
    return x;
  float span = x < pivot ? pivot : 1 - pivot;
  float phase = x < pivot ? x : x - pivot;
  float gain = pivot == 1 ? -std::abs(static_cast<int>(1 - speed))
                          : (x < pivot ? -1 : 1) * (speed - 1);
  return std::min(1.f, x + gain * span * std::sin(kPi * phase / span) / kPi);
}

// 252D0D 以实际派发时间加毫秒数，24F3E3 定位则以 TIME 加截断至纳秒的帧数。
// 相同时间戳取最后一条。重复采样同一句时不延长截止时间，暂停亦不会超时。
void LyricClock::Advance(std::span<const LyricCue> track, double seconds,
                         int mode) {
  if (!std::isfinite(seconds))
    return;
  const auto next = std::upper_bound(
      track.begin(), track.end(), seconds,
      [](double time, const LyricCue& cue) { return time < cue.time; });
  const auto count = static_cast<std::size_t>(next - track.begin());
  const bool seek = !last_ || seconds < *last_;
  last_ = seconds;
  // 原始 TIME 是有符号 32 位的十万分之一秒，歌曲秒数和截止值均在该转换范围内。
  const auto ns = [](double time) {
    return std::llround(std::clamp(time, -1e6, 1e6) * 1e9);
  };
  if (seek || count != count_) {
    count_ = count;
    key_ = count ? next[-1].id : -1;
    deadline_.reset();
    if (count && next[-1].duration) {
      const std::int64_t duration = *next[-1].duration;
      deadline_ = seek ? ns(next[-1].time) + duration * 1000000000 / 60
                       : ns(seconds) + duration * 1000000;
    }
  }
  if (mode >= 5 && deadline_ && ns(seconds) >= *deadline_)
    key_ = -1;
}

// 254060 遍历可用槽清除显示，随后才尝试恢复视频。隐藏或切走不重启计时，
// 从中途定位与从曲首按顺序执行使用相同的局部时钟。
MovieSlots ChartTimeline::MovieSlotsAt(double seconds,
                                       std::array<bool, 2> loaded,
                                       bool allow_display) const {
  MovieSlots state;
  std::array<double, 2> start{};
  auto& slots = state.slots;
  slots[0].running = loaded[0] && movies.empty();
  slots[0].display = 1;
  for (const auto& e : movies) {
    if (e.time > seconds)
      break;
    if (e.play) {
      if (loaded[0] && e.value) {
        state.selected = 0;
        if (!slots[0].running)
          start[0] = e.time;
        slots[0].running = true;
      }
      continue;
    }
    for (auto& slot : slots) {
      slot.display = 0;
      slot.update_only = false;
    }
    const int display = e.value == 1 || e.value == 2 ? e.value : 0;
    if (e.cut) {
      const int slot = *e.cut == 1 ? 1 : 0;
      if (*e.cut == -1 || !loaded[slot])
        continue;
      state.selected = *e.cut;
      if (!slots[slot].running)
        start[slot] = e.time;
      slots[slot].running = true;
      slots[slot].display = display;
      slots[slot].update_only = display == 2;
    } else if (static_cast<unsigned>(state.selected) < slots.size()) {
      // MOVIE_DISP 逐槽比较原始编号，与 102 的槽访问器回退规则不同。
      slots[state.selected].display = display;
    }
  }
  for (std::size_t i = 0; i < slots.size(); ++i) {
    if (slots[i].running)
      slots[i].seconds = seconds - start[i];
    if (!allow_display || !slots[i].running) {
      slots[i].display = 0;
      slots[i].update_only = false;
    }
  }
  return state;
}

// Steam 曲表的 movie_file_name 只建立一个解码器。没有实际资源时不借用槽零冒充槽一。
std::pair<double, int> ChartTimeline::MovieAt(double seconds) const {
  const auto slot = MovieSlotsAt(seconds, {true, false}).slots[0];
  return {slot.seconds, slot.display};
}

// 只识别下一拍内同一 DSC 时间戳上的 MOVIE_DISP(1) 与 DATA_CAMERA。
// 是否发生了视频硬切要由解码器对照前后两帧决定，不在此处修正播放时钟。
double ChartTimeline::MovieCutDelay(double seconds) const {
  const auto next = std::upper_bound(
      movies.begin(), movies.end(), seconds,
      [](double time, const MovieCue& cue) { return time < cue.time; });
  if (next == movies.begin() || next == movies.end() || next->play ||
      next->cut || next->value != 1 || next[-1].play || next[-1].cut ||
      next[-1].value != 1 || next->time - seconds >= 1. / 60.)
    return 0.;
  if (next + 1 != movies.end() && next[1].time == next->time)
    return 0.;
  const auto camera = std::lower_bound(
      cameras.begin(), cameras.end(), next->time,
      [](const CameraCue& cue, double time) { return cue.time < time; });
  return camera != cameras.end() && camera->time == next->time
             ? next->time - seconds
             : 0.;
}

// 0x24B505–0x24B52A 循环以末帧加一为周期，单次效果保持末帧直到下一条指令。
double EditEffectCue::FrameAt(double seconds, double last_frame) const {
  if (id < 0 || !std::isfinite(seconds) || !std::isfinite(last_frame) ||
      last_frame <= 0)
    return 0;
  double local = frame + std::max(0., seconds - time) * 60. * speed;
  if (std::abs(local - std::round(local)) < 1e-8)
    local = std::round(local);
  return loop ? std::fmod(local, last_frame + 1.) : std::min(local, last_frame);
}

std::array<float, 4> DscVisual::Fade::Sample(double seconds) const {
  float progress = TimeFraction(seconds, start, duration);
  return {rgb.x, rgb.y, rgb.z, from + (to - from) * progress};
}

std::uint32_t ChartTimeline::Fade(double seconds) const {
  if (!std::isfinite(seconds))
    return 0;
  auto visual = VisualAt(seconds);
  if (!visual.fade)
    return 0;
  auto rgba = visual.fade->Sample(seconds);
  return PackArgb(rgba[0], rgba[1], rgba[2], rgba[3]);
}

// 原版 0x43DEB0 每帧先采样再递增计数。用音频时刻复算，暂停和回跳无需额外状态。
std::uint32_t ChartTimeline::EndFadeAt(double seconds) const {
  auto cue = FindLastKey(end_fades_, seconds);
  if (!cue || !std::isfinite(seconds))
    return 0;
  double frame = std::floor((seconds - cue->time) * 60. + 1e-8);
  float alpha = cue->frames > 0
                    ? static_cast<float>(std::min(frame / cue->frames, 1.))
                    : 1.f;
  float channel = cue->white ? 1.f : 0.f;
  return PackArgb(channel, channel, channel, alpha);
}

double ChartTimeline::PlaybackEnd() const {
  if (!(end_time > 0) || !std::isfinite(end_time))
    return 0;
  // 终场淡出以 60 Hz 计帧。仅延续已触发的最后一条，不执行 PV_END 后的新指令。
  if (auto cue = FindLastKey(end_fades_, end_time))
    return std::max(end_time, cue->time + cue->frames / 60.);
  return end_time;
}

std::optional<ToonCue> ChartTimeline::ToonAt(double seconds) const {
  if (auto key = FindLastKey(toon, seconds + .000001))
    return *key;
  return std::nullopt;
}

// 场次切换可能分别重置灯光预设和位置，不能把上一场的覆盖值带到新场次。
DscVisual ChartTimeline::VisualAt(double seconds,
                                  std::size_t first_light_field) const {
  const auto* key = FindLastKey(visual_, seconds + 1e-10);
  if (!key)
    return {};
  auto state = key->state;
  if (key->chara.preset < first_light_field)
    state.chara.reset();
  if (key->chara.position < first_light_field)
    state.chara_position.reset();
  if (key->stage.preset < first_light_field)
    state.stage.reset();
  if (key->stage.position < first_light_field)
    state.stage_position.reset();
  return state;
}

bool ChartTimeline::UsesEdit(double seconds, const CameraCue* data) const {
  auto edit = FindLastKey(edit_cameras, seconds);
  return edit && (!data || edit->offset > data->offset);
}

std::optional<DscVector> CameraTargets::Lookup(int slot, int point) const {
  if (slot < 0 || slot >= static_cast<int>(actors.size()))
    return std::nullopt;
  return actors[slot][point == 0 ? 0 : point == 1 ? 1 : 2];
}

// 相机上方向与视线近似平行时换用稳定的参考轴，避免归一化零向量。
std::optional<DscCamera> ChartTimeline::CameraAt(
    double seconds, const EditCameraClock* clock,
    const CameraTargets* targets) const {
  auto c = FindLastKey(edit_cameras, seconds);
  if (!c)
    return std::nullopt;
  DscCamera view;
  const auto live = clock ? clock->Weight(*c, seconds) : std::nullopt;
  const float t = live ? *live : c->Weight(seconds);
  view.target = Lerp(c->target, c->to_target, t);
  // 256118 的跟随只写注视点，机位和滚转仍由 EDIT_CAMERA 插值。
  if (!c->orbit && targets) {
    if (auto point = targets->Lookup(c->follow, c->follow_point))
      view.target = *point;
  }
  view.eye = c->orbit ? InterpolateOrbit(c->eye - c->target,
                                         c->to_eye - c->to_target, t) +
                            view.target
                      : Lerp(c->eye, c->to_eye, t);
  view.up = c->orbit ? InterpolateOrbit(c->up, c->to_up, t)
                     : Lerp(c->up, c->to_up, t);
  ApplyLens(seconds, view.near_plane, view.fov);
  auto direction = view.target - view.eye;
  if (Dot(direction, direction) < 1e-8f)
    return std::nullopt;
  auto axis = Normalize(direction), right = Cross(axis, view.up);
  if (Dot(right, right) < 1e-8f)
    view.up =
        std::abs(axis.y) > .9999f ? DscVector{0, 0, 1} : DscVector{0, 1, 0};
  return view;
}

// 镜头轨道中的视野角由度转换为弧度。未指定视野角时保留调用方的值。
void ChartTimeline::ApplyLens(double seconds, float& near_plane,
                              float& fov) const {
  if (auto key = FindLastKey(lenses_, seconds)) {
    near_plane = key->near_plane;
    if (key->fov > 0)
      fov = key->fov * (kPi / 180);
  }
}

// 4DC800 用角色 +2190 的基础位置建立运动根。移动段只覆盖较早的位置或朝向。
std::optional<Placement> ChartTimeline::MotionPlacement(
    int slot, double seconds, const EditCameraClock* clock) const {
  auto p = FindLastSlotKey(positions_, slot, seconds);
  auto r = FindLastSlotKey(rotations_, slot, seconds);
  auto v = FindLastSlotKey(visibility_, slot, seconds);
  auto m = FindLastSlotKey(moves_, slot, seconds);
  if (!p && !r && !v && !m)
    return std::nullopt;
  DscVector pos = p ? p->value : DscVector{};
  float yaw = r ? r->value : 0;
  constexpr double no_timestamp = -std::numeric_limits<double>::infinity();
  double stamp =
      std::max(p ? p->time : no_timestamp, r ? r->time : no_timestamp);
  if (m) {
    const auto age =
        clock ? clock->MoveAge(slot, m->time, seconds) : std::nullopt;
    const float t = age && m->duration > 0
                        ? std::min(1.f, *age / static_cast<float>(m->duration))
                        : TimeFraction(seconds, m->time, m->duration);
    if (!p || p->time <= m->time)
      pos = Lerp(m->from, m->to, t);
    if (!r || r->time <= m->time)
      yaw = dsc_internal::ActorYaw(
          t == 1.f ? m->to_degrees
                   : m->from_degrees + t * (m->to_degrees - m->from_degrees));
    stamp = std::max(stamp, m->time);
  }
  if (v)
    stamp = std::max(stamp, v->time);
  return Placement{stamp, slot, pos.x, pos.y, pos.z, yaw, !v || v->value};
}

// 4E24B0 单独写入 +2230。4DDD01 在缩放和旋转之后按世界轴累加到显示矩阵。
std::optional<Placement> ChartTimeline::Place(
    int slot, double seconds, const EditCameraClock* clock) const {
  auto result = MotionPlacement(slot, seconds, clock);
  if (const auto* key = FindLastSlotKey(adjustments_, slot, seconds)) {
    if (!result)
      result = Placement{key->time, slot, 0, 0, 0, 0, true};
    result->time = std::max(result->time, key->time);
    result->x += key->value.x;
    result->y += key->value.y;
    result->z += key->value.z;
  }
  return result;
}

// 与身高倍率分开取值。同刻同一槽最后一次写入有效，回跳到首条之前恢复默认支点。
std::optional<bool> ChartTimeline::HeightAdjustment(int performer,
                                                    double seconds) const {
  const auto* key = FindLastSlotKey(height_adjustments_, performer, seconds);
  if (!key)
    return std::nullopt;
  return key->value;
}

float ChartTimeline::WindScale(int performer, double seconds) const {
  auto key = FindLastSlotKey(winds_, performer, seconds);
  return key ? key->value : 1;
}

// 与风力分开查询，快进与物理回放在各自的采样时刻读取倍率。
float ChartTimeline::OsageStep(int performer, double seconds) const {
  const auto* key = FindLastSlotKey(osage_steps, performer, seconds);
  // 单独查询脚本没有 MOT 动作层，撤销覆盖时按默认速率显示。
  return key && key->scale >= 0 && std::isfinite(key->scale) ? key->scale : 1.f;
}

// 只返回可能导致骨骼跳变的 60 Hz 帧号，真正的回放与状态恢复由物理模块判断。
std::vector<int> ChartTimeline::PoseBoundaries(int performer) const {
  std::vector<int> steps;
  // 以和实际播放相同的边界收集候选。若指令比整帧晚一个 DSC 时间单位，
  // 也保留紧邻的动作整帧作候选。是否确有跳变仍取决于关节，单独切相机不参与。
  auto add = [&](double t) {
    if (!(t > 0 && t <= 36000))
      return;
    const int actual = int(std::ceil(t * 60. - 1.e-6));
    const int nearest = int(std::ceil(t * 60. - .00061));
    steps.push_back(actual);
    if (nearest != actual)
      steps.push_back(nearest);
  };
  for (const auto& field : fields)
    add(field.time);
  for (const auto& cue : motions)
    if (cue.performer == performer && cue.blend_seconds <= 0)
      add(cue.time);
  for (const auto& placement : placements)
    if (placement.performer == performer)
      add(placement.time);
  std::sort(steps.begin(), steps.end());
  steps.erase(std::unique(steps.begin(), steps.end()), steps.end());
  return steps;
}

std::optional<double> ChartTimeline::CharaColorTime(int performer,
                                                    double seconds) const {
  const auto* key = FindLastSlotKey(chara_colors_, performer, seconds);
  if (key)
    return key->time;
  return std::nullopt;
}

// 0x4E0CAD 初始化为 1。0x460C76 在绘制条目开关、灯光类型和高光 alpha 均有效时才使用映射。
bool ChartTimeline::CharaColorEnabled(int performer, double seconds) const {
  const auto* key = FindLastSlotKey(chara_colors_, performer, seconds);
  return !key || key->value;
}

// 0x4E0E59 在提交装备时使用 +F0 的湿润度，0x4E0F81 随即清零，不会传给下一个演员。
float ChartTimeline::ClothWet(int performer, double seconds) const {
  const auto* key = FindLastSlotKey(wetness_, performer, seconds);
  return key ? key->value : 0.f;
}

// 0x253615 使用无符号比较，因此负值与大于 14 的值一样都被清零。
bool ChartTimeline::SetEditBlush(double time, int performer, int id) {
  if (static_cast<unsigned>(performer) >= 6)
    return false;
  auto& state = StateForWrite(blushes_, time);
  state.ids[performer] = static_cast<unsigned>(id) < kBlushSuffixes.size()
                             ? static_cast<std::uint8_t>(id)
                             : 0;
  return true;
}

int ChartTimeline::EditBlush(int performer, double seconds) const {
  const auto* key = FindLastKey(blushes_, seconds);
  if (!key || static_cast<unsigned>(performer) >= key->ids.size())
    return 0;
  return key->ids[performer];
}

std::vector<EditBlushPart> ChartTimeline::EditBlushParts(int performer) const {
  std::vector<EditBlushPart> result;
  if (static_cast<unsigned>(performer) >= 6)
    return result;
  std::array<bool, kBlushSuffixes.size()> seen{};
  for (const auto& key : blushes_) {
    const auto id = key.ids[performer];
    if (!id || seen[id])
      continue;
    result.push_back({id, kBlushSuffixes[id]});
    seen[id] = true;
  }
  return result;
}

void ChartTimeline::SetShadow(double time, int performer, bool edit_group,
                              bool enabled) {
  auto& state = StateForWrite(shadows_, time);
  if (edit_group)
    state.group_off[ShadowGroup(performer)] = !enabled;
  else
    state.actor_off[performer] = !enabled;
}

bool ChartTimeline::CastsShadow(int performer, double seconds) const {
  const auto* state = FindLastKey(shadows_, seconds);
  if (!state || static_cast<unsigned>(performer) >= state->actor_off.size())
    return true;
  return !state->actor_off[performer] &&
         !state->group_off[ShadowGroup(performer)];
}

// 0x4E390D–0x4E399A 的批量循环从 1 开始，位置 0 只能由单件指令改变。
bool ChartTimeline::SetPartVisible(double time, int performer, int runtime_part,
                                   bool visible) {
  if (static_cast<unsigned>(performer) >= 6 ||
      static_cast<unsigned>(runtime_part) > 31)
    return false;
  auto& state = StateForWrite(parts_, time);
  const bool bulk = runtime_part == 31;
  constexpr std::uint32_t outfit = 0x7ffffffeu;  // 第 1 至 30 位。
  const auto mask = bulk ? outfit : std::uint32_t{1} << runtime_part;
  if (bulk)
    state.costume_off[performer] = !visible;
  if (visible)
    state.hidden[performer] &= ~mask;
  else
    state.hidden[performer] |= mask;
  return true;
}

bool ChartTimeline::CostumeVisible(int performer, double seconds) const {
  const auto* state = FindLastKey(parts_, seconds);
  return !state ||
         static_cast<unsigned>(performer) >= state->costume_off.size() ||
         !state->costume_off[performer];
}

bool ChartTimeline::PartVisible(int performer, int runtime_part,
                                double seconds) const {
  const auto* state = FindLastKey(parts_, seconds);
  if (!state || static_cast<unsigned>(performer) >= state->hidden.size() ||
      static_cast<unsigned>(runtime_part) > 30)
    return true;
  return (state->hidden[performer] & (std::uint32_t{1} << runtime_part)) == 0;
}

float ChartTimeline::OpacityOrigin(const std::vector<AlphaCue>& track, int slot,
                                   double seconds) {
  const auto* key = FindLastSlotKey(track, slot, seconds);
  if (!key)
    return 1.f;
  // 268CF0 严格超过总步数才更新起值。同一拍多条命令只派发最后一个终值。
  const double elapsed = (seconds - key->time) * 60.;
  return elapsed > std::max(key->steps, 0) + 1e-8 ? key->to : key->from;
}

// 绝对定位不持有播放历史。与实播共用起点语义，限幅发生在插值之后。
float ChartTimeline::Opacity(const std::vector<AlphaCue>& track, int slot,
                             double seconds) {
  auto key = FindLastSlotKey(track, slot, seconds);
  if (!key)
    return 1;
  const float t = key->steps == 0
                      ? 1.f
                      : std::clamp(static_cast<float>((seconds - key->time) *
                                                      60 / key->steps),
                                   0.f, 1.f);
  return std::clamp(t * key->to + (1.f - t) * key->from, 0.f, 1.f);
}

double CaptureClock::Advance(std::span<const CaptureBoundary> boundaries,
                             double seconds) {
  if (!requested_ || seconds < *requested_) {
    // 定位的历史照片由 FrameTextures 逐槽补齐，不能让它们拖慢实际播放。
    next_ = std::upper_bound(
                boundaries.begin(), boundaries.end(), seconds,
                [](double t, const CaptureBoundary& b) { return t < b.time; }) -
            boundaries.begin();
  } else if (seconds == *requested_) {
    return visible_;
  } else if (next_ < boundaries.size() && boundaries[next_].time <= seconds) {
    // 2501D9 恢复旧脚本时刻。没跨越 TIME 时本拍仍可正常推进，下拍清标记。
    const auto& cue = boundaries[next_++];
    if (seconds >= cue.next_time) {
      requested_ = seconds;
      visible_ = cue.time;
      return visible_;
    }
  }
  requested_ = visible_ = seconds;
  return visible_;
}

bool ChartTimeline::AutoCaptureAt(double seconds) const {
  const auto* key = FindLastKey(monitors, seconds);
  return key && key->on;
}

float ChartTimeline::ActorAlpha(int performer, double seconds) const {
  return Opacity(actors_, performer, seconds);
}

float ChartTimeline::ItemAlpha(int performer, double seconds) const {
  return Opacity(items_, performer, seconds);
}

void DscAlphaClock::Advance(const ChartTimeline& timeline, double seconds,
                            float step) {
  if (!std::isfinite(seconds) || !std::isfinite(step) || step < 0.f ||
      (last_ && *last_ == seconds))
    return;
  const bool seek = !last_ || seconds < *last_;
  if (seek)
    Reset();
  last_ = seconds;
  Update(actors_, timeline.actors_, seconds, step, seek);
  Update(items_, timeline.items_, seconds, step, seek);
}

void DscAlphaClock::Update(Track& state,
                           const std::vector<ChartTimeline::AlphaCue>& commands,
                           double seconds, float step, bool seek) {
  if (commands.empty())
    return;
  while (state.next < commands.size() && commands[state.next].time <= seconds) {
    const auto& cue = commands[state.next++];
    auto& slot = state.slots[cue.slot];
    if (seek)
      slot.from = cue.from;
    slot.to = cue.to;
    slot.total = float(cue.steps);
    slot.output.mode = cue.mode;
    slot.progress = seek ? float((seconds - cue.time) * 60.) : 0.f;
  }
  // 268C00 和 268D30 先按旧进度写装备，再加本拍步长。负时长只提交起值。
  for (auto& slot : state.slots) {
    if (slot.progress < 0.f)
      continue;
    const float t = slot.total == 0.f
                        ? 1.f
                        : std::clamp(slot.progress / slot.total, 0.f, 1.f);
    slot.output.value =
        std::clamp(t * slot.to + (1.f - t) * slot.from, 0.f, 1.f);
    slot.progress += step;
    if (slot.progress > slot.total) {
      slot.progress = -1.f;
      slot.from = slot.to;
    }
  }
}

DscAlpha DscAlphaClock::Actor(int slot) const {
  return static_cast<unsigned>(slot) < actors_.slots.size()
             ? actors_.slots[slot].output
             : DscAlpha{};
}

DscAlpha DscAlphaClock::Item(int slot) const {
  return static_cast<unsigned>(slot) < items_.slots.size()
             ? items_.slots[slot].output
             : DscAlpha{};
}

}  // namespace anydiva
