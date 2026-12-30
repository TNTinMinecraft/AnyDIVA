#include "sprites/titles.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <utility>

#include "menu/menu_locale.h"
#include "platform/number.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "sprites/sprite_cache.h"
#include "sprites/sprites_canvas.h"

namespace anydiva {
namespace fs = std::filesystem;
using namespace sprites;

namespace {

// 统一大小写以匹配 AET 节点与 SPR 名称，不移除原始空格。
std::string Get(const TableRow& row, const std::string& key) {
  auto it = row.find(key);
  return it == row.end() ? std::string{} : Lower(it->second);
}

// 区分缺省值、0 帧重播和 -1 帧延续，只有完整的整数才有效。
std::optional<int> Integer(const std::string& s) {
  int value = 0;
  auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (e == std::errc{} && p == s.data() + s.size())
    return value;
  return {};
}

// 允许 PV 使用其他歌曲的演出图集，仅接受命名规范内的主合成标识。
std::string Channel(const std::string& id, const std::string& base) {
  if (id.size() >= 14 && id.size() <= 60 && id.starts_with("aet_gam_") &&
      id.ends_with("_main") &&
      id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") ==
          std::string::npos)
    return id.substr(4, id.size() - 9);
  return base;
}

// 低优先级前景与普通前景都在三维场景之后绘制，不能误归入背景。
enum class Plane { kBack, kFrontLow, kFront };

// 同一合成可由不同通道独立播放。调度和实播必须用相同的实例键。
using FieldKey = std::pair<Plane, const Layer*>;

// start/end 是场景区间，origin 是图层的播放起点，三者均以 MUSIC_PLAY 为零点，单位秒。
struct Shot {
  double start{}, end{}, origin{};
  Plane plane = Plane::kFront;
  const Bank* bank = nullptr;
  const Layer* layer = nullptr;
  const Layer* separate = nullptr;
  const Tile* background = nullptr;
  double
      created{};  // 当前场次实例首次出现的秒数。正帧偏移只改变播放起点，不会提前创建实例。
};

// 曲名、预取及无历史的定位按音乐秒恢复。DSC 时间会截到十微秒，
// 只在这一条路径修复接近整帧的截断，不能改写实播中的小数进位。
float AbsoluteFrame(const Shot& shot, double seconds) {
  double frame = (seconds - shot.origin) * shot.bank->fps;
  if (std::abs(frame - std::round(frame)) < .001)
    frame = std::round(frame);
  return shot.layer->start + static_cast<float>(frame);
}

// 2DAUTH_TASK 槽 4 先提交，槽 5 再推进。场次实例保留各自的浮点帧，
// 互不借用其他图层的进度。曲名和 EDIT_EFFECT 走独立的时钟。
class FieldClock {
 public:
  // step 是本拍提交结束后推进的 60 Hz 步数。首次进入实播要重建实例，
  // 即使离线定位在同一秒已生成了图像。暂停重绘保留待推进量。
  bool Begin(double seconds, float step) {
    if (time_ && seconds == *time_)
      return false;
    const bool rebuild = !time_ || seconds < *time_ || step <= 0.f;
    if (rebuild) {
      frames_.clear();
      previous_ = seconds;
      advance_ = 0.f;
    } else {
      previous_ = *time_;
      advance_ = pending_;
    }
    pending_ = step;
    time_ = seconds;
    return rebuild;
  }

  // 0x28EC94–0x28ED17 依次乘场景帧率和 1/60，再加到实例的 +8C。
  // 第一次跨过场次边界时从首帧提交，后续沿用上一拍的进位。
  float Sample(const Shot& shot, double seconds, bool predicting) {
    // 0x11454249 给场次对象设置 0x20000。越过末帧时停留，直到换层。
    const float last = std::max(shot.layer->start, shot.layer->end - 1.f);
    if (!time_ || predicting)
      return std::min(AbsoluteFrame(shot, seconds), last);
    auto& state = frames_[{shot.plane, shot.layer}];
    if (!state.time || state.created != shot.created || advance_ <= 0.f) {
      // 中段定位没有前一拍的步长，首段按实际经过的音乐秒接续。
      const double start = shot.created > previous_ ? shot.created : seconds;
      state.frame = AbsoluteFrame(shot, start);
      state.created = shot.created;
    } else if (*state.time != seconds) {
      state.frame += (advance_ * shot.bank->fps) * (1.f / 60.f);
    }
    state.time = seconds;
    state.frame = std::min(state.frame, last);
    return state.frame;
  }

  // 显式定位即使落在同一秒，也不能沿用原来的连续推进相位。
  bool Reset() {
    if (!time_)
      return false;
    time_.reset();
    frames_.clear();
    return true;
  }

 private:
  struct Instance {
    std::optional<double> time;
    double created{};
    float frame{};
  };

  std::optional<double> time_;
  double previous_{};
  float pending_{}, advance_{};
  std::map<FieldKey, Instance> frames_;
};

// 单曲索引持有所有图层和压缩图块。Shot、sources 和解码缓存只借用这些长期稳定的地址。
struct TitleResources {
  std::map<std::string, std::unique_ptr<Bank>> banks;
  std::map<std::string, Atlas> atlases;
  std::map<std::string, const Tile*> sources;

  // 图块所有权转入稳定的 map 节点后才登记借用地址，整套资源失败时不会留下无效来源。
  void Bind(const std::string& stem, const Atlas& atlas) {
    for (auto& [name, tile] : atlas)
      sources.try_emplace(stem + "_" + name, &tile);
  }

  // 一个图集仅尝试解析一次。缺失或损坏时留下空条目，缺项由调度器统一统计。
  const Atlas& GetAtlas(const Rom& rom, const std::string& stem) {
    auto [it, first] = atlases.try_emplace(stem);
    if (first) {
      try {
        it->second = Load(rom.root, stem);
      } catch (const std::runtime_error&) {
        return it->second;
      }
      Bind(stem, it->second);
    }
    return it->second;
  }

  // AET 和对应 SPR 均可用时才绑定合成。场景缺失只影响引用这一组资源的层。
  const Bank* FindBank(const Rom& rom, const std::string& stem,
                       const MenuLocale* locale = nullptr) {
    auto [it, first] = banks.try_emplace(stem);
    if (first) {
      try {
        // 教学动画可按场次使用不同图集。先在临时对象中完整解析，翻译缺件时整对回退。
        auto open = [&](const Rom& source) {
          auto f = Read(AnimationPath(source.root, stem), 64u << 20);
          if (f.data.empty())
            throw std::runtime_error("Missing AET " + stem);
          auto bank = std::make_unique<Bank>(f);
          auto tiles = Load(source.root, stem);
          if (tiles.empty())
            throw std::runtime_error("Missing SPR " + stem);
          auto [atlas, inserted] = atlases.try_emplace(stem, std::move(tiles));
          if (inserted)
            Bind(stem, atlas->second);
          return bank;
        };
        it->second = locale ? locale->OpenPair(stem, open) : open(rom);
      } catch (const std::runtime_error&) {
        return nullptr;
      }
    }
    return it->second.get();
  }
};

// EDIT_EFFECT 由 DSC 43 独立调度，切换 field 不会使它从头播放。每个资源号只绑定一次。
struct EffectTrack {
  struct Source {
    const Layer* layer;
    Affine viewport;
  };

  std::map<int, Source> sources;
  std::vector<EditEffectCue> keys;
  double end_time = 0;

  // 一个呈现时刻及其累计秒数。若定位恰好落在指令和它的首次派发之间，
  // 原有实例仍按变速前的倍率推进；新建实例则停在第零帧。
  struct Phase {
    double time = 0;
    float elapsed = 0, incoming_speed = 0;

    float At(double seconds, float speed) const {
      const float rate = seconds < time ? incoming_speed : speed;
      return std::max(0.f, elapsed + float(seconds - time) * rate);
    }

    // 实播每拍以单精度累计秒数。一次乘完整段长度有时会让循环或图案跨过换帧点。
    // 仅在无历史定位及建索引时补齐当前变速段，音乐起点前的余量在零秒结算。
    float OnGrid(double seconds, float speed) const {
      if (seconds <= time || seconds <= 0 || speed == 0.f)
        return At(seconds, speed);
      const double frames = (seconds - std::max(time, 0.)) * 60.;
      const double whole = std::floor(frames);
      const float step = (1.f / 60.f) * speed;
      float position = time < 0 ? At(0., speed) : elapsed;
      for (std::int64_t i = 0; i < static_cast<std::int64_t>(whole); ++i)
        position += step;
      return position + static_cast<float>((frames - whole) / 60.) * speed;
    }
  };

  // 0x292050 分配递增实例 ID，0x291C70 依 ID 遍历。相同优先级的请求由 0x5BCC90 依次追加。
  // 只索引当前分支的 CHANGE_FIELD 与 EDIT_EFFECT，保留同一时间戳中的脚本顺序。
  struct Commands {
    int field = -1, effect = -1, loop_start = -1;
    Phase nominal;
    std::vector<Phase> observed;

    // 回到曾呈现的时刻时沿用当时的累计结果；两拍之间从最近的左端点继续。
    float Position(double seconds, float speed) const {
      if (observed.empty())
        return nominal.OnGrid(seconds, speed);
      auto right = std::upper_bound(
          observed.begin(), observed.end(), seconds,
          [](double t, const Phase& point) { return t < point.time; });
      const auto& left =
          right == observed.begin() ? observed.front() : right[-1];
      return left.At(seconds, speed);
    }
  };

  std::map<double, Commands> commands;
  bool has_history = false;

  // 24B380 保存实例累计秒数和下一拍使用的速度。只有亲历派发才记录历史，
  // 不把定位时补算的结果作为下一次定位的实测起点。
  struct Clock {
    std::optional<double> time;
    int instance = -1;
    float elapsed = 0, speed = 0;
    bool recording = false;
  } clock;

  // 无历史时，复算自 MUSIC_PLAY 起按 60 Hz 连续呈现的首次派发时刻。
  // 开场预演从脚本零点起步，最迟在音乐启动时派发。用整数刻度处理恰好落格的 TIME。
  static double NominalTime(int tick, int music) {
    constexpr std::int64_t kTicksPerSecond = 100000;
    constexpr std::int64_t kRate = 60;
    const bool opening = tick < music;
    const std::int64_t local = opening ? tick : tick - music;
    const auto frame = (local * kRate + kTicksPerSecond - 1) / kTicksPerSecond;
    const double seconds = double(frame) / kRate;
    return opening ? std::min(0., seconds - double(music) / kTicksPerSecond)
                   : seconds;
  }

  // 每段的起始位置只在建索引时算一次。同一呈现拍跨过多次变速，只用进入该拍前的倍率。
  void IndexPhases() {
    Phase previous;
    int last = -1;
    float speed = 0;
    for (const auto& key : keys) {
      auto& phase = commands.at(key.time).nominal;
      const int instance = Instance(key);
      if (instance >= 0 && instance == last) {
        phase.elapsed = previous.OnGrid(phase.time, speed);
        phase.incoming_speed =
            phase.time == previous.time ? previous.incoming_speed : speed;
      }
      previous = phase;
      last = instance;
      speed = float(key.speed);
    }
  }

  void IndexOrder(const ChartTimeline& timeline) {
    if (keys.empty())
      return;
    int slot = -1, created = -1;
    for (const auto& command : timeline.script.commands) {
      if ((command.op != 14 && command.op != 43) ||
          !command.Enabled(timeline.branch))
        continue;
      auto& event =
          commands[timeline.script.AudioTime(command, timeline.branch)];
      if (command.op == 14) {
        event.field = command.offset;
        continue;
      }
      // 0x24B420 仅在同槽循环时沿用旧对象。停止或更换槽位都会打断复用。
      auto args = timeline.script.Args(command);
      if (args[0] < -1 || args[1] < 0)
        continue;
      if (slot != args[0])
        created = command.offset;
      slot = args[0];
      event.effect = command.offset;
      event.loop_start = created;
      event.nominal.time = NominalTime(
          command.tick.value_or(0), timeline.script.MusicTick(timeline.branch));
    }
    IndexPhases();
  }

  // 同槽循环沿用创建偏移，同刻停止后重启或切走再切回仍算新实例。
  int Instance(const EditEffectCue& key) const {
    const auto edit = commands.find(key.time);
    if (edit == commands.end())
      return -1;
    return key.loop ? edit->second.loop_start : edit->second.effect;
  }

  // 0x27B47F 的前景优先级先于创建顺序。缺少脚本偏移时沿用场景先提交的兼容顺序。
  bool Before(const EditEffectCue& key, const Shot& shot) const {
    if (shot.plane == Plane::kBack)
      return false;
    if (key.low != (shot.plane == Plane::kFrontLow))
      return key.low;
    const auto field = commands.find(shot.created);
    const int offset = Instance(key);
    return field != commands.end() && offset >= 0 &&
           offset < field->second.field;
  }

  // 0x27A8C0 优先使用保留小数坐标的 eff__f，缺少时采用 eff。本机两种画幅均按场景头缩放。
  void Load(const Rom& rom, const Song& song, const ChartTimeline& timeline,
            TitleResources& resources, int& missing) {
    keys = timeline.EditEffects(song);
    IndexOrder(timeline);
    end_time = timeline.end_time;
    std::set<int> attempted, unknown;
    for (const auto& key : keys) {
      if (key.id < 0) {
        // 负槽号是停止命令，非负槽号却没有资源映射时才计作缺失。
        if (key.index >= 0 && unknown.insert(key.index).second)
          ++missing;
        continue;
      }
      if (!attempted.insert(key.id).second)
        continue;
      const auto* bank = resources.FindBank(rom, "gam_eff" + PvCode(key.id));
      if (bank) {
        auto root = bank->roots.find("eff__f");
        if (root == bank->roots.end())
          root = bank->roots.find("eff");
        if (root != bank->roots.end() &&
            root->second->end > root->second->start) {
          sources.emplace(key.id, Source{root->second, bank->viewport});
          continue;
        }
      }
      ++missing;
    }
  }

  // 同一时刻最后一项生效，包括停止指令。缺失资源也应替换掉上一项，禁止继续显示旧效果。
  const EditEffectCue* At(double time) const {
    if (keys.empty() || time >= end_time)
      return nullptr;
    auto it = std::upper_bound(
        keys.begin(), keys.end(), time,
        [](double t, const EditEffectCue& key) { return t < key.time; });
    if (it == keys.begin())
      return nullptr;
    --it;
    return sources.contains(it->id) ? &*it : nullptr;
  }

  // 24EC48 先更新原有对象，24EFBA 再派发 DSC。新实例在 24B44D 清零，
  // 24B4A0 取相邻脚本时刻的秒差。丢拍时演员本拍的倍率不能代表跨过的时长。
  void Begin(double seconds, bool rebuild) {
    if (keys.empty() || clock.time == seconds)
      return;
    const auto* key = At(seconds);
    if (!key) {
      clock = {};
      return;
    }
    const int instance = Instance(*key);
    auto& command = commands.at(key->time);
    if (rebuild) {
      clock.elapsed = command.Position(seconds, float(key->speed));
      clock.recording = false;
    } else {
      const bool continuing = clock.time && instance == clock.instance;
      const float incoming = continuing ? clock.speed : 0.f;
      if (continuing)
        clock.elapsed += float(seconds - *clock.time) * incoming;
      else
        clock.elapsed = 0;
      const bool dispatched = !clock.time || key->time > *clock.time;
      if (dispatched) {
        // 再次从指令之前连续播过，替换该段旧轨迹，避免同一条命令重复积累多次。
        command.observed.clear();
        clock.recording = true;
      } else if (!clock.recording && *clock.time == key->time &&
                 command.observed.empty()) {
        // 曲首第一拍恰好位于指令上。等下一拍确认是连续播放，再开始记录。
        clock.recording = true;
      }
      if (clock.recording && (dispatched || incoming > 0.f)) {
        command.observed.push_back({seconds, clock.elapsed, incoming});
        has_history = true;
      }
    }
    clock.time = seconds;
    clock.instance = instance;
    clock.speed = float(key->speed);
  }

  // 歌曲、难度和分支各有独立的轨道，只有同一轨道内定位可沿用先前派发。
  void Reset(bool keep_history) noexcept {
    clock = {};
    // 关闭 AET 图层后每拍都会触发重置，只有首拍需要遍历历史。
    if (keep_history || !has_history)
      return;
    for (auto& [_, event] : commands)
      event.observed.clear();
    has_history = false;
  }

  // 24B4D9–24B52A 用累计秒数换算相对帧后才循环或钳制。预取不能消耗实播步长。
  float Frame(const EditEffectCue& key, double seconds, float last,
              bool predicting) const {
    if (predicting || clock.time != seconds)
      return float(key.FrameAt(seconds, last));
    const float frame = clock.elapsed * 60.f;
    return key.loop ? std::fmod(frame, last + 1.f) : std::min(frame, last);
  }
};

// 只在加载阶段借用 ROM 和字段表。切场的继承关系在这里展开，播放时可直接跳至任意秒。
class Schedule {
  const Rom& rom_;
  const MenuLocale& locale_;
  TitleResources& resources_;
  std::vector<Shot>& shots_;
  int& missing_;
  std::map<FieldKey, std::size_t> previous_;
  std::set<std::string> missing_backgrounds_;

  // title_image.time 是相对 MUSIC_PLAY 的秒数。曲名可跨越多个 field，也可能从中段开始，
  // 不能混入按不重叠场次反向查询的 shots。无效引用只跳过曲名，不影响其他前景。
  std::optional<Shot> TitleImage(const Song& song, const std::string& base) {
    const auto name = Get(song.display, "title_image.aet_name");
    if (name.empty())
      return {};
    double start = 0.;
    if (auto it = song.display.find("title_image.time");
        it != song.display.end()) {
      const auto& text = it->second;
      const auto end = text.data() + text.size();
      auto [p, error] = platform::FromChars(text.data(), end, start);
      if (error != std::errc{} || p != end || !std::isfinite(start) ||
          start < 0.) {
        ++missing_;
        return {};
      }
    }
    if (const auto* bank = resources_.FindBank(rom_, base, &locale_)) {
      if (auto root = bank->roots.find(name); root != bank->roots.end()) {
        const auto* layer = root->second;
        const double end =
            start + (double(layer->end) - layer->start) / bank->fps;
        return Shot{start, end, start, Plane::kFront, bank, layer};
      }
    }
    ++missing_;
    return {};
  }

  // 编辑背景不经过 AET 合成，取该 SPR 组面积最大的静态图铺满整个设计视口。
  void AddBackground(const TableRow& row, double start, double end) {
    auto background = Get(row, "spr_set_back");
    if (!background.starts_with("spr_edit_"))
      return;
    const auto& all = resources_.GetAtlas(rom_, background.substr(4));
    auto largest = std::max_element(all.begin(), all.end(),
                                    [](const auto& a, const auto& b) {
                                      return a.second.width * a.second.height <
                                             b.second.width * b.second.height;
                                    });
    if (largest != all.end())
      shots_.push_back({start, end, start, Plane::kBack, nullptr, nullptr,
                        nullptr, &largest->second});
    else if (missing_backgrounds_.insert(background).second)
      ++missing_;
  }

  // 个别显式背景实际挂在前景根节点内，移动这个直接子层后不可在前景通道重复绘制。
  static const Layer* Resolve(const Bank& bank, const TableRow& row,
                              const std::string& name, bool back,
                              const Layer*& separate) {
    if (auto it = bank.roots.find(name); it != bank.roots.end())
      return it->second;
    if (!back)
      return nullptr;
    auto front = bank.roots.find(Get(row, "aet_front"));
    if (front == bank.roots.end() || !front->second->children)
      return nullptr;
    for (const auto& child : *front->second->children) {
      if (child.active && child.name == name) {
        separate = &child;
        return &child;
      }
    }
    return nullptr;
  }

  // 返回播放起点和创建时刻，单位为秒。显式 -1 可以回用非相邻场次的起点，
  // 0x247B20 按名称与通道匹配，不因到达末帧而重播。
  // 只有同通道相邻且延续的图层才继承旧实例的提交顺序。
  std::pair<double, double> Timing(const Layer& layer, Plane plane,
                                   double start, double fps,
                                   std::optional<int> offset) const {
    if (auto old = previous_.find({plane, &layer}); old != previous_.end()) {
      const auto& last = shots_[old->second];
      const bool adjacent = std::abs(last.end - start) < .00001;
      if ((!offset && adjacent) || offset == -1)
        return {last.origin, adjacent ? last.created : start};
    }
    return {start - double(std::max(0, offset.value_or(0))) / fps, start};
  }

  // 同一类别的首项与列表共享 AET 文件，但每个图层有独立帧偏移。保留 ROM 原始提交次序。
  void AddChannel(const TableRow& row, const std::string& category,
                  const std::string& base, double start, double end,
                  const Layer*& separate) {
    const auto count = std::clamp(
        Integer(Get(row, category + "_list.length")).value_or(0), 0, 128);
    const auto root = Get(row, category);
    if (root.empty() && count == 0)
      return;
    const auto stem = Channel(Get(row, "aet_id_" + category.substr(4)), base);
    const auto* bank = resources_.FindBank(rom_, stem, &locale_);
    const bool back = category == "aet_back";
    const auto plane = back                          ? Plane::kBack
                       : category == "aet_front_low" ? Plane::kFrontLow
                                                     : Plane::kFront;
    for (int k = -1; k < count; ++k) {
      auto suffix = k < 0 ? std::string{} : "_list." + std::to_string(k);
      auto name = k < 0 ? root : Get(row, category + suffix);
      if (name.empty())
        continue;
      auto layer = bank ? Resolve(*bank, row, name, back, separate) : nullptr;
      if (!layer) {
        ++missing_;
        continue;
      }
      const auto offset = Integer(Get(row, category + "_frame" + suffix));
      const auto [zero, created] =
          Timing(*layer, plane, start, bank->fps, offset);
      previous_[{plane, layer}] = shots_.size();
      shots_.push_back({start, end, zero, plane, bank, layer,
                        plane == Plane::kFront ? separate : nullptr, nullptr,
                        created});
    }
  }

 public:
  // 只保存对本次加载过程的引用，构建结束后不把临时 ROM 或曲目对象带入运行时。
  Schedule(const Rom& source, const MenuLocale& locale, TitleResources& index,
           std::vector<Shot>& output, int& errors)
      : rom_(source),
        locale_(locale),
        resources_(index),
        shots_(output),
        missing_(errors) {}

  // 同一个 field 中各层共享 [start,end) 秒区间。曲名使用相同图集，单独返回其播放区间。
  std::optional<Shot> Build(const Song& song, const ChartTimeline& timeline) {
    const auto id = Integer(Get(song.display, "set_name")).value_or(song.id);
    const auto base = "gam_pv" + PvCode(id >= 0 ? id : song.id);
    const auto& cues = timeline.fields;
    for (std::size_t i = 0; i < cues.size(); ++i) {
      const double start = cues[i].time;
      const int field = cues[i].index;
      double end = i + 1 < cues.size() ? cues[i + 1].time : timeline.end_time;
      auto data = song.field_data.find(field);
      if (data == song.field_data.end() || end <= start)
        continue;
      const auto& row = data->second;
      AddBackground(row, start, end);
      const Layer* separate = nullptr;
      for (const auto* category : {"aet_back", "aet_front_low", "aet_front"})
        AddChannel(row, category, base, start, end, separate);
    }
    return TitleImage(song, base);
  }
};

}  // namespace

struct Titles::State {
  Canvas::Output output = Canvas::Output::kStraight;
  TitleResources resources;
  std::vector<Shot> shots;
  std::optional<Shot> title;
  EffectTrack effects;
  FieldClock field_clock;
  float aet_opacity = 1.f;
  SpriteCache cache;
  bool streaming{}, predicting{}, front_plane{}, playback{};
  double previous_time = -1e10, horizon{}, prediction_time{};
  int visits = 0;

  // 加载时只创建调度和压缩图集索引，像素解码推迟到实际可见的帧。
  State(const Rom& rom, const Song& song, const ChartTimeline& timeline,
        int& missing, std::string_view language = {}) {
    MenuLocale locale(rom, language);
    title =
        Schedule{rom, locale, resources, shots, missing}.Build(song, timeline);
    effects.Load(rom, song, timeline, resources, missing);
  }

  // 没有场景图层的曲目也可能使用独立曲名或 DSC 特效。
  bool empty() const {
    return shots.empty() && !title && effects.sources.empty();
  }

  // 预测遍历仅收集真实可见图块，不分配画布、不改变本帧命令，未命中时保留同步路径。
  const SceneImage* GetPixels(const Tile& tile, Pixels usage) {
    if (!predicting)
      return cache.GetPixels(tile, usage);
    cache.Predict(tile, usage, prediction_time, front_plane);
    return nullptr;
  }

  // 前景与遮罩共用帧序列采样。缺少末尾下划线的别名必须与原图尺寸一致。
  bool Bind(Quad& quad, const Layer& layer, float frame, Pixels usage) {
    if (!quad.Visible())
      return false;
    auto source = layer.Source(frame);
    if (!source)
      return false;
    const auto& key = *source;
    const auto& sources = resources.sources;
    auto it = sources.find(key);
    if (it == sources.end() && key.ends_with('_')) {
      it = sources.find(key.substr(0, key.size() - 1));
      const auto& v = *layer.video;
      if (it != sources.end() &&
          (it->second->width != v.width || it->second->height != v.height))
        return false;
    }
    if (it == sources.end())
      return false;
    auto image = GetPixels(*it->second, usage);
    if (!image)
      return false;
    quad.Bind(*image);
    return true;
  }

  // 进入子合成时统一传递投影、帧、透明度与精度，避免遮罩和被裁剪图像使用不同的时间轴。
  struct Frame {
    Affine matrix;
    float time;
    float alpha;
    PixelGrid grid;
    int depth = 0;
    bool edit_effect = false;

    // 同一实例内的子合成和遮罩使用相同的变换顺序，预取与正式绘制也共用此路径。
    Affine Project(const Layer& layer) const {
      return matrix * (edit_effect ? layer.ProjectEffect(time, grid)
                                   : layer.Project(time, grid));
    }
  };

  // 普通精灵与精灵遮罩只有两次采样，提交同一条 Draw。子合成必须先各自合成，再按覆盖率合并。
  void RenderMasked(Canvas& canvas, const Layer& child, const Layer& source,
                    const Frame& frame) {
    const float time = frame.time;
    // 隐藏来源仍参与遮罩，只有被裁剪图像需要检查可见状态。
    if (!child.active || !child.Contains(time) || !source.Contains(time))
      return;
    if (child.video && source.video) {
      // 0x5B9588、0x5B96E8 只从链首取一份顶点色。0x28F76C 写到链尾的
      // 两层透明度乘积不参与双纹理提交，精灵自身的像素透明度仍由着色器采样。
      const float opacity = frame.alpha * source.Opacity(time);
      if (!(opacity > .001f))
        return;
      Quad art(frame.Project(child), child.video->width, child.video->height);
      Quad cut(frame.Project(source), source.video->width,
               source.video->height);
      // 0x28F779–0x28F79B 将内容挂在遮罩请求后。0x5B949B 从链首取混合，
      // 因此内容按遮罩的混合方式预乘，遮罩自身始终保留原始 alpha。
      if (!art.Visible() || !cut.Visible())
        return;
      const bool ready = Bind(art, child, time, PixelsFor(source.blend));
      if ((ready || predicting) &&
          Bind(cut, source, time, PixelsFor(source.blend, child.matte)))
        canvas.Draw(art, source.blend, opacity, &cut);
      return;
    }
    SceneImage front, stencil;
    Canvas content{front, nullptr, canvas.output}, cover{stencil};
    Render(content, child, frame);
    if (!predicting && !content.drawn && content.pending.empty())
      return;
    // 父级透明度已由内容继承，不能在遮罩上再次相乘。
    auto mask_frame = frame;
    mask_frame.alpha = 1;
    Render(cover, source, mask_frame, child.matte);
    if (!predicting)
      canvas.Composite(content, cover);
  }

  // 按 AET 栈从后至前展开。separate 是在背景通道单独提交过的直接子层。
  void Render(Canvas& canvas, const Layer& layer, const Frame& frame,
              TrackMatte mask = TrackMatte::kNone,
              const Layer* separate = nullptr) {
    if (frame.depth >= 32 || ++visits > 100000 || !layer.Contains(frame.time) ||
        (!layer.active && mask == TrackMatte::kNone))
      return;
    float alpha = frame.alpha * layer.Opacity(frame.time);
    if (!(alpha > .001f))
      return;
    auto matrix = frame.Project(layer);
    if (layer.video) {
      Quad quad(matrix, layer.video->width, layer.video->height);
      if (Bind(quad, layer, frame.time, PixelsFor(layer.blend, mask)))
        canvas.Draw(quad, mask == TrackMatte::kNone ? layer.blend : 3, alpha);
      return;
    }
    if (!layer.children)
      return;
    const auto& children = *layer.children;
    Frame next{matrix,     layer.Time(frame.time), alpha,
               frame.grid, frame.depth + 1,        frame.edit_effect};
    for (int i = int(children.size()) - 1; i >= 0; --i) {
      const auto& child = children[i];
      if (&child == separate)
        continue;
      if (child.matte == TrackMatte::kNone || i == 0)
        Render(canvas, child, next);
      else
        RenderMasked(canvas, child, children[--i], next);
    }
  }

  // 演出乘色要求真实的目标颜色，必须把整组有序命令交给 GPU。直通 RGBA 导出维持原合成；
  // 差值、已展开的嵌套遮罩和超长批次仍由 CPU 合成，避免在两条路径间拆散图层顺序。
  static bool Finish(Canvas& canvas, std::vector<Draw>& draws, bool batch) {
    draws.clear();
    const bool scene = canvas.output == Canvas::Output::kScene;
    if (!batch || canvas.drawn || canvas.pending.empty() ||
        canvas.pending.size() > 1024 ||
        std::any_of(canvas.pending.begin(), canvas.pending.end(),
                    [scene](const Draw& d) {
                      return d.mode == 27 || (!scene && d.mode == 6);
                    }))
      return canvas.Finish();
    if (canvas.previous)
      canvas.previous->clear();
    draws.swap(canvas.pending);
    return true;
  }

  // 原版 28EB8F 在顶层实例进入子合成前应用透明度，优先级小于 3 的场次、
  // 编辑效果和曲名都使用它。零透明度时仍需预取，不能把内层 alpha 再乘一次。
  float InstanceOpacity() const {
    return predicting || !playback ? 1.f : aet_opacity;
  }

  // DSC 使用包含末帧的索引，AET 的结束帧为开界。循环末尾的小数帧不可因浮点舍入越过开界。
  void RenderEffect(Canvas& foreground, const EditEffectCue& key,
                    double seconds) {
    front_plane = true;
    const auto& [layer, viewport] = effects.sources.at(key.id);
    const float last = std::max(0.f, layer->end - layer->start - 1.f);
    float frame = layer->start +
                  effects.Frame(key, seconds, last, predicting || !playback);
    frame = std::min(frame, std::nextafter(layer->end, layer->start));
    Render(foreground, *layer,
           {viewport, frame, InstanceOpacity(), layer->EntryGrid(), 0, true});
  }

  // 帧已含根图层起点，内部合成按各自帧变换继续采样。
  void RenderShot(Canvas& canvas, const Shot& shot, float frame) {
    Frame sample{shot.bank->viewport, frame, InstanceOpacity(),
                 shot.layer->EntryGrid()};
    Render(canvas, *shot.layer, sample, TrackMatte::kNone, shot.separate);
  }

  // 音乐秒选择场次，实例时钟决定层内帧。曲名在前景与 EDIT_EFFECT 之后、歌词之前提交。
  void Evaluate(double t, Canvas& background, Canvas& foreground) {
    visits = 0;
    auto end = std::upper_bound(
        shots.begin(), shots.end(), t,
        [](double time, const Shot& s) { return time < s.start; });
    auto it = end;
    while (it != shots.begin() && (it - 1)->end > t)
      --it;
    auto effect = effects.At(t);
    for (; it != end; ++it) {
      auto& shot = *it;
      if (shot.end <= t)
        continue;
      if (effect && effects.Before(*effect, shot)) {
        RenderEffect(foreground, *effect, t);
        effect = nullptr;
      }
      front_plane = shot.plane != Plane::kBack;
      if (shot.background) {
        if (auto image = GetPixels(*shot.background, Pixels::kColor)) {
          Quad full({}, kScreenW, kScreenH);
          full.Bind(*image);
          background.Draw(full, 3, 1);
        }
        continue;
      }
      const float at = field_clock.Sample(shot, t, predicting || !playback);
      RenderShot(front_plane ? foreground : background, shot, at);
    }
    if (effect)
      RenderEffect(foreground, *effect, t);
    if (title && title->start <= t && t < title->end) {
      front_plane = true;
      RenderShot(foreground, *title, AbsoluteFrame(*title, t));
    }
  }

  // 每前进一帧只多遍历一个 AET 时刻。拖动或倒退时丢弃旧预测，重新覆盖至多 150 个时刻。
  // 预取不改变原始采样时刻，短于一帧的图层和任意浮点时间跳转仍按真实可见性绘制。
  void Forecast(double seconds) {
    constexpr double step = 1. / 60, lead = 2.5;
    if (seconds < previous_time || seconds - previous_time > .25) {
      cache.ResetForecast();
      horizon = seconds;
    }
    previous_time = seconds;
    SceneImage ignored;
    Canvas probe{ignored};
    predicting = true;
    for (int i = 0; i < 151 && horizon < seconds + lead; ++i) {
      prediction_time = horizon;
      Evaluate(horizon, probe, probe);
      horizon += step;
    }
    predicting = false;
  }

  // 保证当前 Draw 的像素地址在提交前有效，异步完成的结果只在调用线程发布。
  int Sample(double t, Titles& out, bool batch) {
    cache.begin();
    Canvas background{out.back, &cache.prev_back, output},
        foreground{out.front, &cache.prev_front, output};
    Evaluate(t, background, foreground);
    if (streaming && batch) {
      Forecast(t);
      cache.Ready(t, out.uploads_);
    } else
      out.uploads_.clear();
    int flags = Finish(background, out.back_draws, batch) ? 1 : 0;
    if (Finish(foreground, out.front_draws, batch))
      flags |= 2;
    return flags;
  }
};

Titles::Titles(const fs::path&, const Rom& rom, const Song& song,
               const ChartTimeline& timeline, std::string_view language) {
  state_ =
      std::make_shared<State>(rom, song, timeline, missing_layers_, language);
  if (state_->empty())
    state_.reset();
}

Titles::Titles(const fs::path&, const fs::path& root, int pv, int branch,
               const fs::path& chart) {
  if (chart.empty())
    return;
  auto rom = Rom::Open(root);
  auto song = rom.Find(pv);
  if (!song)
    return;
  for (auto& c : song->charts)
    if (c.exists && c.path.filename() == chart.filename()) {
      auto timeline = ChartTimeline::Load(c.path, branch, song->edit);
      state_ = std::make_shared<State>(rom, song->ForChart(c), timeline,
                                       missing_layers_);
      if (state_->empty())
        state_.reset();
      break;
    }
}

TitleStats Titles::Verify() const {
  TitleStats result;
  result.missing_layers = missing_layers_;
  if (!state_)
    return result;
  std::set<const Tile*> tiles;
  std::set<const Composition*> visited;
  std::vector<const Layer*> pending;
  for (const auto& shot : state_->shots) {
    if (shot.background) {
      ++result.backgrounds;
      tiles.insert(shot.background);
    } else {
      ++result.layers;
      pending.push_back(shot.layer);
    }
  }
  if (state_->title) {
    ++result.layers;
    pending.push_back(state_->title->layer);
  }
  // 连续变速或重播会重复引用同一特效，资源审计按实际图集入口计数。
  for (const auto& [id, source] : state_->effects.sources) {
    ++result.layers;
    pending.push_back(source.layer);
  }
  // 包含隐藏遮罩与帧序列的全部源，即使场景切换提前结束了对应图层。
  using Size = std::pair<int, int>;
  std::map<std::string, Size> references;
  while (!pending.empty()) {
    auto layer = pending.back();
    pending.pop_back();
    if (auto v = layer->video) {
      for (const auto& name : v->names)
        if (!name.empty()) {
          Size size{v->width, v->height};
          auto [it, first] = references.emplace(name, size);
          if (!first && it->second != size)
            it->second = {};
        }
    } else if (auto comp = layer->children;
               comp && visited.insert(comp).second) {
      for (const auto& child : *comp)
        pending.push_back(&child);
    }
  }
  const auto& sources = state_->resources.sources;
  for (const auto& [name, size] : references) {
    auto it = sources.find(name);
    if (it == sources.end() && name.ends_with('_')) {
      auto shorter = name.substr(0, name.size() - 1);
      auto match = sources.find(shorter);
      if (match != sources.end() && !references.contains(shorter) &&
          size == Size{match->second->width, match->second->height})
        it = match;
    }
    if (it == sources.end())
      ++result.missing_sources;
    else {
      ++result.sprites;
      tiles.insert(it->second);
    }
  }
  for (auto tile : tiles) {
    try {
      auto image = tile->Decode();
      if (image.rgba.empty())
        ++result.failed_tiles;
    } catch (const std::runtime_error&) {
      ++result.failed_tiles;
    }
  }
  return result;
}

void Titles::StartStreaming(double seconds) {
  if (!state_ || !std::isfinite(seconds))
    return;
  state_->streaming = true;
  state_->Forecast(seconds);
}

int Titles::Sample(double seconds, bool batch) {
  return SampleAs(seconds, batch, Canvas::Output::kStraight, false);
}

int Titles::SamplePlayback(double seconds, bool batch, float step,
                           float aet_opacity) {
  if (state_ && std::isfinite(seconds)) {
    const bool rebuild = state_->field_clock.Begin(seconds, step);
    state_->effects.Begin(seconds, rebuild);
    if (rebuild || state_->aet_opacity != aet_opacity) {
      state_->aet_opacity = aet_opacity;
      last_time_.reset();
    }
  }
  return SampleAs(seconds, batch, Canvas::Output::kScene, true);
}

void Titles::ResetPlayback(bool keep_history) noexcept {
  if (!state_)
    return;
  state_->effects.Reset(keep_history);
  if (state_->field_clock.Reset()) {
    state_->aet_opacity = 1.f;
    last_time_.reset();
  }
}

int Titles::SampleScene(double seconds, bool batch) {
  return SampleAs(seconds, batch, Canvas::Output::kScene, false);
}

int Titles::SampleAs(double seconds, bool batch, Canvas::Output output,
                     bool playback) {
  if (!state_)
    return 0;
  if (!std::isfinite(seconds))
    throw std::invalid_argument("Invalid AET time");
  // 单点绝对查询和实播在同一秒可能有不同相位，切换时只清图像缓存。
  if (state_->output != output || state_->playback != playback) {
    state_->cache.prev_back.clear();
    state_->cache.prev_front.clear();
    state_->output = output;
    state_->playback = playback;
    last_time_.reset();
  }
  if (last_time_ && seconds == *last_time_ && last_batch_ == batch) {
    // 暂停时继续接收后台完成的结果，不重复遍历 AET，也不改变正在显示的命令。
    if (batch && state_->streaming)
      state_->cache.Ready(seconds, uploads_);
    return flags_;
  }
  flags_ = state_->Sample(seconds, *this, batch);
  last_batch_ = batch;
  last_time_ = seconds;
  return flags_;
}

}  // namespace anydiva
