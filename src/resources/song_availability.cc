#include "resources/song_availability.h"

#include <cstddef>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/song_backdrop.h"

namespace anydiva {
namespace {

// 每首曲目内按资源名去重。没有库记录的别名、仅含占位舞台的场次仍走原有回退。
// 只查挂载索引，不为选曲列表解包任何动作或模型。
class MissingFiles {
 public:
  explicit MissingFiles(const Rom& rom) : rom_(rom) {}

  // 同组动作共用一个归档，保留无组和未注册名称的原有处理。
  bool Motion(const std::string& name) {
    const auto* entry = rom_.Motion(name);
    if (!entry || entry->set.empty())
      return false;
    auto [it, inserted] = banks_.try_emplace(entry->set);
    if (inserted) {
      const std::string base = "rob/mot_" + entry->set;
      it->second = !AssetAvailable(rom_.Local(base + ".farc")) &&
                   !AssetAvailable(rom_.Local(base + ".bin"));
    }
    return it->second;
  }

  // 舞台需同时有 stage_data 记录和物件集，不能从未知昵称猜测依赖。
  bool Stage(const std::string& name) {
    if (name.empty() || name == "STGTST")
      return false;
    auto [it, inserted] = stages_.try_emplace(name);
    if (inserted) {
      const auto* stage = rom_.FindStage(name);
      const auto* set = stage ? rom_.FindObjectSet(stage->object_id) : nullptr;
      it->second = set && !AssetAvailable(rom_.Local("objset/" + set->archive));
    }
    return it->second;
  }

 private:
  const Rom& rom_;
  std::map<std::string, bool> banks_, stages_;
};

// 先查当前谱的静态声明。没有可见缺件时不读取 DSC，也不复制整个曲目。
struct Candidates {
  std::set<std::pair<int, int>> motions;
  std::set<int> stages, backdrops;

  bool Empty() const {
    return motions.empty() && stages.empty() && backdrops.empty();
  }

  // 同名槽的难度覆盖只对第一位演员生效，按实际动作载入顺序判断。
  void Collect(const Rom& rom, const Song& song, const Chart& chart,
               MissingFiles& files) {
    for (const auto& [actor, slots] : song.parts) {
      for (const auto& [slot, name] : slots) {
        if (actor == 0 && chart.motion_overrides.contains(slot))
          continue;
        if (files.Motion(name))
          motions.emplace(actor, slot);
      }
    }
    for (const auto& [slot, name] : chart.motion_overrides)
      if (files.Motion(name))
        motions.emplace(0, slot);
    for (const auto& [id, stage] : song.fields)
      if (files.Stage(stage))
        stages.insert(id);
    for (const auto& [id, row] : song.field_data)
      if (row.contains("spr_set_back") && MissingSongBackdrop(rom, song, id))
        backdrops.insert(id);
  }

  // 复用播放端的演员切换、隐藏期暂存和分支投影，不能只看表内有哪些动作。
  void Inspect(const ChartTimeline& timeline, FilteredSong& missing) const {
    bool primary = false;
    for (const auto& cue : timeline.motions) {
      primary |= cue.performer == 0;
      if (motions.contains({cue.performer, cue.index}))
        missing.missing_motion = true;
    }
    // MotionPlayer::LoadMotions 在主角没有动作指令时仍装载其 1 号槽。
    if (!primary && motions.contains({0, 1}))
      missing.missing_motion = true;
    for (std::size_t i = 0; i < timeline.fields.size(); ++i) {
      const auto& field = timeline.fields[i];
      missing.missing_stage |= stages.contains(field.index);
      // 与标题层一致，后一个同刻场次会覆盖前一个零时长背景。
      const double end = i + 1 < timeline.fields.size()
                             ? timeline.fields[i + 1].time
                             : timeline.end_time;
      if (end > field.time)
        missing.missing_backdrop |= backdrops.contains(field.index);
    }
  }
};

// 脚本内容本身有误不等同于 DLC 缺失，仍交给正常加载和审计报告。
bool Required(const Candidates& candidates, const Song& song,
              const Chart& chart, FilteredSong& missing) {
  if (candidates.Empty())
    return false;
  FilteredSong result;
  try {
    auto script = DscScript::Load(chart.path);
    if (script.has_alternates)
      candidates.Inspect(ChartTimeline::Project(script, 2, song.edit), result);
    candidates.Inspect(ChartTimeline::Project(std::move(script), 1, song.edit),
                       result);
  } catch (const std::runtime_error&) {
    return false;
  }
  missing.missing_motion |= result.missing_motion;
  missing.missing_stage |= result.missing_stage;
  missing.missing_backdrop |= result.missing_backdrop;
  return result.missing_motion || result.missing_stage ||
         result.missing_backdrop;
}
}  // namespace

std::optional<FilteredSong> CheckSceneDependencies(const Rom& rom, Song& song) {
  const auto* current = song.Choose();
  if (!current)
    return std::nullopt;
  MissingFiles files(rom);
  std::vector<Chart*> rejected;
  FilteredSong missing;
  for (auto& chart : song.charts) {
    if (!chart.exists)
      continue;
    // 默认版已解析好。只有专用场次表不同时才为该难度创建单独视图。
    std::optional<Song> variant;
    if (&chart != current &&
        (chart.field_length >= 0 || current->field_length >= 0))
      variant = song.ForChart(chart);
    const Song& view = variant ? *variant : song;
    if (view.MusicOnly())
      continue;
    Candidates candidates;
    candidates.Collect(rom, view, chart, files);
    if (Required(candidates, view, chart, missing))
      rejected.push_back(&chart);
  }
  // 所有难度检查完才能修改默认谱，避免早期淘汰影响后续的场次表选择。
  for (auto* chart : rejected)
    chart->exists = false;
  if (rejected.empty() || song.Choose())
    return std::nullopt;
  missing.id = song.id;
  missing.title = song.title;
  return missing;
}
}  // namespace anydiva
