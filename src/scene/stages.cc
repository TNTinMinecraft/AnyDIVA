#include "scene/stages.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <map>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "actors/props.h"
#include "app/load_cancel.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/monitor_binding.h"
#include "scene/stage_clock.h"
#include "scene/stage_memory.h"

namespace anydiva {
namespace {

// 与 SteamRomLoader/Scene.cs 桌面缓存预算一致。另为角色、视频和 UI 留出 bgfx 句柄。
constexpr std::size_t kMaxSets = 37;
constexpr std::size_t kDefaultBytes = 512u << 20;
constexpr std::size_t kMaxBytes = 1024u << 20;
constexpr double kOpeningWindow = 5.0;
constexpr std::size_t kMaxBuffers = 6144;
constexpr std::size_t kMaxTextures = 3072;

struct Cost {
  std::size_t bytes{}, buffers{}, textures{};

  // 每个场景只在进入驻留表时计入一次，尚未接管的预取结果不参与统计。
  void Add(const Cost& c) {
    bytes += c.bytes;
    buffers += c.buffers;
    textures += c.textures;
  }

  // 已上传的网格和静态纹理可清空 CPU 数组，释放时须使用原始计费快照。
  void Remove(const Cost& c) {
    bytes -= c.bytes;
    buffers -= c.buffers;
    textures -= c.textures;
  }

  // 同时检查字节数和句柄数，避免许多小网格在显存充足时耗尽句柄。
  bool Fits(std::size_t limit) const {
    return bytes <= limit && buffers <= kMaxBuffers && textures <= kMaxTextures;
  }
};

// 句柄数按最终批次和图像槽数计算，字节数与静态图升级预算共用一份估算。
Cost Estimate(const StageScene& scene) {
  return {stage_memory::Bytes(scene), scene.batches.size(),
          scene.images.size()};
}

struct Cue {
  double time;
  std::string stage;
  int monitor_id;
};

// 同一包可对应多条 CHANGE_FIELD 或多个舞台别名。切包才重置舞台局部时钟。
// 表中没有可读取文件的场次沿用前一个可解析舞台，原始缺失记录仍由审计保留。
std::vector<Cue> ResolveCuts(const Rom& rom, const Song& song,
                             const ChartTimeline& timeline,
                             std::vector<std::string_view>& field_names) {
  std::vector<Cue> cuts;
  std::map<std::string, std::filesystem::path> paths;
  std::map<std::filesystem::path, std::string> aliases;
  std::string_view active;
  auto add = [&](double t, int field) {
    auto it = song.fields.find(field);
    if (it == song.fields.end() || it->second.empty())
      return;
    auto [path, first] = paths.try_emplace(it->second);
    if (first)
      path->second = rom.StagePath(it->second);
    if (path->second.empty())
      return;
    active = it->second;
    const auto& stage =
        aliases.try_emplace(path->second, it->second).first->second;
    if (cuts.empty() || cuts.back().stage != stage) {
      const auto* info = rom.FindStage(stage);
      cuts.push_back({t, stage, info ? info->monitor_texture_id : -1});
    }
  };
  // 247DF6 按场次的舞台 ID 选槽。保留实际名称，归档别名只用于复用资源。
  field_names.reserve(timeline.fields.size());
  for (const auto& cue : timeline.fields) {
    add(cue.time, cue.index);
    field_names.push_back(active);
  }
  if (cuts.empty()) {
    for (const auto& [field, stage] : song.fields) {
      add(0, field);
      if (!cuts.empty())
        break;
    }
  }
  return cuts;
}

struct Entry {
  StageFrame frame;
  std::string_view sampled_name;
  Cost cost;
  std::uint64_t used;
};

// 当两个大舞台不能同时驻留时，允许暂存一个已解码、尚未上传的紧邻舞台。
struct Prepared {
  std::string stage;
  StageScene scene;
  Cost cost;
  material::MipBuffers mips;
};

}  // namespace

struct Stages::State {
  StageClock playback;
  const Rom& rom;
  const Song& song;
  const ChartTimeline& timeline;
  const CastEffects effects;
  const StageFormats formats;
  std::vector<std::string_view> field_names;  // 借用 song，与 timeline.fields 同序。
  const std::vector<Cue> cuts;
  const bool has_monitors;
  const FrameSizes capture_sizes;
  std::map<std::string, Entry> cache;
  std::map<std::string, std::string> failures;
  Cost total;
  std::uint64_t clock{};
  std::string current, requested, loading;
  // 仅交给紧随取景的同刻主画面。暂停时下一帧仍可用相同秒数重新收取后台结果。
  std::optional<double> pending_monitor_sample;
  std::optional<Prepared> deferred;
  std::size_t limit = kDefaultBytes;
  bool streaming = false;
  // 当前异步请求独占。只有 pending.get() 收回旧任务之后，才允许下一次 request 清除此标记。
  std::atomic_bool cancelled{};
  // 最后声明，最先析构。future 等待异步解码退出后才可销毁其引用的阵容和时间轴。
  std::future<Prepared> pending;

  // 解析结果按值归本场演出所有。Live 试穿可随时销毁传入的临时 CastEffects。
  State(const Rom& r, const Song& s, const ChartTimeline& tl,
        const CastEffects* selected, StageFormats supported,
        const std::atomic_bool* stop)
      : rom(r),
        song(s),
        timeline(tl),
        effects(selected ? *selected : CastEffects(r, s, {})),
        formats(supported),
        cuts(ResolveCuts(r, s, tl, field_names)),
        has_monitors(!scene_detail::DeclaredMonitors(r, s).empty()),
        capture_sizes(ReadCaptureSizes(r, s, stop)) {}

  // 切换时刻归新舞台，首条脚本指令之前沿用首个可读场景。
  auto CutAt(double seconds) const {
    if (cuts.empty() || !std::isfinite(seconds))
      return cuts.end();
    const auto it =
        std::upper_bound(cuts.begin(), cuts.end(), seconds,
                         [](double t, const Cue& cut) { return t < cut.time; });
    return it == cuts.begin() ? it : it - 1;
  }

  // 显式声明可以直接查表，负值只允许从该场景已解析的材质反查，不能沿用上一场。
  int Monitor(const Cue& cut) const {
    if (cut.monitor_id >= 0 || !has_monitors)
      return cut.monitor_id;
    const auto it = cache.find(cut.stage);
    if (it == cache.end())
      return -1;
    const auto& scene = it->second.frame.scene;
    if (scene.stage_monitor_image < 0)
      return -1;
    return static_cast<int>(
        scene.images[scene.stage_monitor_image].rom_texture_id);
  }

  // 解码依赖 rom 与 timeline，future 在其余成员前析构并等待退出。
  ~State() { cancelled.store(true, std::memory_order_relaxed); }

  // 最少保留当前舞台。按最近使用顺序释放其他场景，连同各自的 GPU 资源一起回收。
  void Trim(const std::string& protect) {
    while (cache.size() > 1 &&
           (!total.Fits(limit) || cache.size() > kMaxSets)) {
      auto victim = cache.end();
      for (auto it = cache.begin(); it != cache.end(); ++it) {
        if (it->first == protect)
          continue;
        if (victim == cache.end() || it->second.used < victim->second.used)
          victim = it;
      }
      total.Remove(victim->second.cost);
      cache.erase(victim);
    }
  }

  // 接管解码结果。首次显示新场景时，允许在实际上传之前腾出原舞台所占的预算。
  void Publish(Prepared&& item, const std::string& protect) {
    auto [it, inserted] = cache.try_emplace(item.stage);
    if (!inserted)
      return;
    auto& entry = it->second;
    entry.frame.scene = std::move(item.scene);
    entry.frame.mips = std::move(item.mips);
    entry.cost = item.cost;
    entry.used = ++clock;
    total.Add(it->second.cost);
    Trim(protect);
  }

  // 同步定位和异步预取共用同一套 ROM 装载逻辑，后台不读写缓存或调用图形 API。
  Prepared Decode(const std::string& stage, bool prepare, std::size_t budget,
                  const std::atomic_bool& stop) const {
    Prepared result{stage,
                    StageScene::Load(rom, song, stage, &timeline, &effects,
                                     &stop, budget, formats),
                    {},
                    {}};
    // 先记录实际驻留成本，生成 mip 后静态材质的原图已经交出所有权。
    result.cost = Estimate(result.scene);
    if (prepare)
      result.mips = material::PrepareMips(result.scene, stop);
    CheckLoadCancelled(&stop);
    return result;
  }

  // 仅在没有其他任务时发起一次读取。若系统拒绝创建工作线程，只让真正需要的请求同步回退。
  bool Request(const std::string& stage) {
    if (pending.valid() || cache.contains(stage) || failures.contains(stage) ||
        deferred)
      return false;
    loading = stage;
    cancelled.store(false, std::memory_order_relaxed);
    try {
      pending = std::async(std::launch::async,
                           [this, stage, prepare = streaming, budget = limit] {
                             return Decode(stage, prepare, budget, cancelled);
                           });
      return true;
    } catch (const std::system_error&) {
      return false;
    }
  }

  // 在渲染线程接收异步结果。跳转使目标过期时丢弃过时结果，保护正在显示的场景与下个场景。
  void Collect(const std::string& need, const std::string* next, bool wait) {
    if (!pending.valid())
      return;
    // 过期请求即使仍在解码也立即发出取消。连跳回原包时仍须先收回旧 future，不能复活旧任务。
    if (loading != need && (!next || loading != *next || !cache.contains(need)))
      cancelled.store(true, std::memory_order_relaxed);
    const bool discard = cancelled.load(std::memory_order_relaxed);
    if (!wait && pending.wait_for(std::chrono::milliseconds(0)) !=
                     std::future_status::ready)
      return;
    try {
      auto item = pending.get();
      if (discard)
        return;
      if (loading != need) {
        auto pair = cache.at(need).cost;
        pair.Add(item.cost);
        if (!pair.Fits(limit)) {
          deferred.emplace(std::move(item));
          return;
        }
      }
      Publish(std::move(item), need);
    } catch (const std::exception& e) {
      if (!discard)
        failures[loading] = e.what();
    }
  }

  // 常规播放期间不逐帧重试损坏包。手动同步定位或离开再进入时允许读取修复后的归档。
  void Ensure(const std::string& need, const std::string* next, bool sync,
              const std::atomic_bool* stop) {
    const bool wait = sync || current.empty();
    if (requested != need || sync) {
      requested = need;
      failures.erase(need);
    }
    if (deferred && deferred->stage == need) {
      Publish(std::move(*deferred), need);
      deferred.reset();
    }
    if (deferred &&
        (!next || deferred->stage != *next || !cache.contains(need)))
      deferred.reset();
    // 跳回已缓存舞台或定位另一包时，旧请求没有依赖关系。只等待真正需要的目标。
    Collect(need, next, wait && loading == need && !cache.contains(need));
    if (cache.contains(need) || failures.contains(need) ||
        (!wait && pending.valid()))
      return;
    if (!wait && Request(need))
      return;
    try {
      // 同步跳场允许与尚在退出的旧预取短暂并行，不能共享其取消标记。
      const std::atomic_bool uninterrupted{false};
      Publish(Decode(need, streaming, limit, stop ? *stop : uninterrupted),
              need);
    } catch (const LoadCancelled&) {
      throw;
    } catch (const std::exception& e) {
      CheckLoadCancelled(stop);
      failures[need] = e.what();
    }
  }

  // 仍在读取或加载失败时，只复用上次成功采样的画面，不能把新舞台的时间轴套到旧舞台。
  Entry* Previous(bool sync) {
    if (sync || current.empty())
      return nullptr;
    auto it = cache.find(current);
    return it == cache.end() ? nullptr : &it->second;
  }

  // 更新场次和动画。局部时间由最近一次切包决定，同包内场次事件仍按原始时间线切换。
  Entry* Activate(const Cue& cut, double seconds, const std::string* next) {
    auto& active = cache.at(cut.stage);
    current = cut.stage;
    active.used = ++clock;
    if (next && !streaming)
      Request(*next);
    auto& frame = active.frame;
    if (frame.sampled_at == seconds)
      return &active;
    const auto& fields = timeline.fields;
    auto f = std::upper_bound(
        fields.begin(), fields.end(), seconds,
        [](double t, const FieldCue& event) { return t < event.time; });
    int field = f == fields.begin() ? 0 : (f - 1)->index;
    frame.scene.Sample(field, std::max(0., seconds - cut.time), seconds,
                       &playback);
    active.sampled_name = f == fields.begin()
                              ? std::string_view{}
                              : field_names[f - fields.begin() - 1];
    if (active.sampled_name.empty())
      active.sampled_name = cut.stage;
    frame.sampled_at = seconds;
    return &active;
  }
};

Stages::Stages(const Rom& rom, const Song& song, const ChartTimeline& tl,
               const CastEffects* effects, StageFormats formats,
               const std::atomic_bool* stop)
    : state_(std::make_unique<State>(rom, song, tl, effects, formats, stop)) {
  if (state_->cuts.empty() && !song.fields.empty())
    error = "No stage archive resolved";
}

Stages::~Stages() = default;

const FrameSizes& Stages::CaptureSizes() const {
  return state_->capture_sizes;
}

std::size_t Stages::Cached() const {
  return state_->cache.size();
}

std::size_t Stages::Bytes() const {
  return state_->total.bytes;
}

std::size_t Stages::BudgetFor(std::int64_t capacity, std::int64_t used) {
  if (used < 0 || capacity <= 0)
    return kDefaultBytes;
  if (used >= capacity)
    return 0;
  return std::min(std::size_t((capacity - used) / 4), kMaxBytes);
}

std::size_t Stages::Budget() const {
  return state_->limit;
}

void Stages::Stream(std::size_t budget) {
  auto& s = *state_;
  if (s.streaming)
    return;
  // 在一场演出开始时固定一次。显存统计有数帧延迟，逐帧伸缩会导致相邻场景反复逐出。
  s.limit = std::min(budget, kMaxBytes);
  s.streaming = true;
}

bool Stages::Prefetch(double seconds, StageFrame*& next, bool opening,
                      bool wait) {
  next = nullptr;
  auto& s = *state_;
  if (!s.streaming || s.cuts.empty() || !std::isfinite(seconds))
    return true;
  auto it =
      std::upper_bound(s.cuts.begin(), s.cuts.end(), seconds,
                       [](double t, const Cue& cue) { return t < cue.time; });
  if (it == s.cuts.begin())
    ++it;
  if (it == s.cuts.end() || (opening && it->time - seconds > kOpeningWindow))
    return true;
  const auto& need = (it - 1)->stage;
  const auto& upcoming = it->stage;
  // 不能为还在解码的当前场景插队，也不能因拖动预览驱逐屏幕上实际使用的包。
  if (s.current != need || !s.cache.contains(need))
    return true;
  // 可能刚从 A→B 跳到另一个 A→C。先消费或等待过期的 B，
  // 不能把工作线程刚空闲误认为 C 已准备好。
  if (s.pending.valid()) {
    s.Collect(need, &upcoming, wait);
    if (s.pending.valid())
      return false;
  }
  if (s.Request(upcoming))
    s.Collect(need, &upcoming, wait);
  if (auto entry = s.cache.find(upcoming); entry != s.cache.end())
    next = &entry->second.frame;
  // 暂存但无法同时驻留的包只在切换时发布，预热不为显存不足而死等。
  return next || !s.pending.valid();
}

bool Stages::ReadyAt(double seconds) const {
  const auto& s = *state_;
  const auto cut = s.CutAt(seconds);
  if (cut == s.cuts.end())
    return true;
  if (s.current != cut->stage)
    return false;
  const auto it = s.cache.find(s.current);
  if (it == s.cache.end())
    return false;
  const auto& frame = it->second.frame;
  return frame.sampled_at == seconds && frame.gpu && !frame.upload;
}

int Stages::MonitorAt(double seconds) const {
  const auto cut = state_->CutAt(seconds);
  return cut == state_->cuts.end() ? -1 : state_->Monitor(*cut);
}

std::optional<int> Stages::PrepareMonitorAt(double seconds, bool sync) {
  auto& s = *state_;
  s.pending_monitor_sample.reset();
  const auto cut = s.CutAt(seconds);
  if (cut == s.cuts.end())
    return -1;
  if (s.has_monitors && cut->monitor_id < 0 && !s.cache.contains(cut->stage)) {
    // 与 Sample 共用解码和预算。过大的预取包可能仍在 deferred 中，先发布再查材质。
    const auto* next = cut + 1 == s.cuts.end() ? nullptr : &(cut + 1)->stage;
    s.Ensure(cut->stage, next, sync, nullptr);
    if (!sync && !s.cache.contains(cut->stage) && s.pending.valid() &&
        !s.failures.contains(cut->stage) && s.Previous(false)) {
      s.pending_monitor_sample = seconds;
      return std::nullopt;
    }
  }
  return s.Monitor(*cut);
}

void Stages::AdvancePlayback(double seconds, float measured_step) {
  state_->playback.Advance(state_->timeline, seconds, measured_step);
}

void Stages::ResetPlayback(bool keep_history) noexcept {
  if (keep_history)
    state_->playback.Seek();
  else
    state_->playback.Reset();
  for (auto& [name, entry] : state_->cache)
    entry.frame.sampled_at = std::numeric_limits<double>::quiet_NaN();
}

StageFrame* Stages::Sample(double seconds, bool sync,
                           const std::atomic_bool* stop) {
  auto& s = *state_;
  const auto pending = std::exchange(s.pending_monitor_sample, std::nullopt);
  CheckLoadCancelled(stop);
  const auto cut = s.CutAt(seconds);
  if (cut == s.cuts.end())
    return nullptr;
  const auto* next = cut + 1 == s.cuts.end() ? nullptr : &(cut + 1)->stage;
  const auto& need = cut->stage;
  // 取景已选用旧舞台时，本帧即使后台刚完成也不能把新场景和旧读面拼在一起。
  if (sync || pending != seconds)
    s.Ensure(need, next, sync, stop);

  error.clear();
  if (auto failure = s.failures.find(need); failure != s.failures.end())
    error = need + " " + failure->second;
  auto* entry = s.cache.contains(need)
                    ? s.Activate(*cut, seconds, sync ? nullptr : next)
                    : s.Previous(sync);
  name = entry ? entry->sampled_name : std::string_view{};
  return entry ? &entry->frame : nullptr;
}

}  // namespace anydiva
