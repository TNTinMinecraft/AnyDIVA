#include "player/branch.h"

#include <chrono>
#include <stdexcept>
#include <utility>

#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "media/hitsound.h"
#include "player/scene_upload.h"
#include "player/show.h"
#include "player/show_load.h"
#include "scene/stages.h"

namespace anydiva::player {
namespace {
// 本机分支目标早于分支演出，按音轨而非输入补偿时刻预读。预读失败不暂停主时钟。
constexpr double kPreloadSeconds = 15.;
constexpr double kMissedGrace = 1.;

// 自动模式只允许替换演出。若将来的谱面变体改变了判定，继续沿原分支完成本局。
bool SameTargets(const RhythmChart& a, const RhythmChart& b) {
  if (a.groups.size() != b.groups.size() || a.targets != b.targets ||
      a.music_start != b.music_start)
    return false;
  for (size_t i = 0; i < a.groups.size(); ++i) {
    const auto& g = a.groups[i];
    const auto& h = b.groups[i];
    if (g.hit != h.hit || g.spawn != h.spawn || g.flags != h.flags ||
        g.flight_seconds != h.flight_seconds || g.bonus != h.bonus ||
        g.notes.size() != h.notes.size() || g.chain_head != h.chain_head ||
        g.chain_end != h.chain_end || g.continuation != h.continuation ||
        g.from_bar != h.from_bar)
      return false;
    for (size_t j = 0; j < g.notes.size(); ++j) {
      const auto& x = g.notes[j];
      const auto& y = h.notes[j];
      if (x.kind != y.kind || x.lane != y.lane || x.x != y.x || x.y != y.y ||
          x.angle != y.angle || x.distance != y.distance ||
          x.amplitude != y.amplitude || x.frequency != y.frequency)
        return false;
    }
  }
  return true;
}

// 调试器的事件索引与 DSC 游标按分支独立保留，界面开关和已记录的性能帧跟随正在演奏的一局。
void TransferControls(Show& to, Show& from) noexcept {
  to.down = from.down;
  to.frame_input = from.frame_input;
  to.rhythm_clock = from.rhythm_clock;
  to.offset = from.offset;
  to.pause_choice = from.pause_choice;
  to.toon = from.toon;
  to.request.toon = to.toon;
  to.lyrics = from.lyrics;
  to.fixed = from.fixed;
  to.debug = from.debug;
  to.pipeline = from.pipeline;
  to.show_panels = from.show_panels;
  to.reset_input = from.reset_input;
  to.restart_pending = std::exchange(from.restart_pending, false);
  if (to.restart_pending)
    to.ResetTimelineHistory();
  to.hud->CopyPlayState(*from.hud);
  auto& d = to.playback;
  auto& s = from.playback;
  d.tab = s.tab;
  d.dock = s.dock;
  d.overlay = s.overlay;
  d.magnifier = s.magnifier;
  d.draw_stage = s.draw_stage;
  d.draw_aet = s.draw_aet;
  d.draw_video = s.draw_video;
  d.draw_monitor = s.draw_monitor;
  d.show_fps = s.show_fps;
  d.show_events = s.show_events;
  d.show_clock = s.show_clock;
  d.record = s.record;
  d.guides = s.guides;
  d.frames.swap(s.frames);
  std::swap(d.rig, s.rig);
}
}  // namespace

BranchSwitch::BranchSwitch() = default;

BranchSwitch::~BranchSwitch() {
  Reset();
}

void BranchSwitch::Reset() noexcept {
  if (progress_)
    progress_->cancelled = true;
  if (pending_.valid()) {
    pending_.wait();
    pending_ = {};
  }
  progress_.reset();
  uploading_.reset();
  standby_.reset();
  failed_cast_.reset();
  round_ = nullptr;
}

void BranchSwitch::begin(const Show& active, const Rom& rom, double gate) {
  auto request = active.request;
  request.branch = 3 - active.timeline.branch;
  request.start = *request.branch == 2 ? gate : 0.;
  preparing_cast_ = request.cast;
  const auto& options = active.opts;
  auto job = std::make_shared<ShowLoad>(++serial_, request, options);
  pending_ = std::async(
      std::launch::async, [request = std::move(request), &rom, &options,
                           offset = active.offset, job]() mutable {
        auto next =
            std::make_unique<Show>(std::move(request), rom, options, offset,
                                   job.get(), Show::Purpose::kAlternateBranch);
        return std::make_unique<PreparedShow>(std::move(next), job);
      });
  progress_ = std::move(job);
}

void BranchSwitch::Accept(const Show& active,
                          std::unique_ptr<PreparedShow> result) {
  const auto& next = *result->show;
  if (!next.game || !SameTargets(active.game->chart, next.game->chart))
    throw std::runtime_error("两路谱面不同，已保留当前分支");
  if (!next.warning.empty() && next.warning != active.warning)
    throw std::runtime_error("备用分支载入异常  " + next.warning);
  uploading_ = std::move(result);
}

void BranchSwitch::Activate(std::unique_ptr<Show>& active) {
  auto& from = *active;
  auto& to = *standby_;
  if (!from.audio->SwitchMix(*to.audio))
    throw std::runtime_error("备用音轨格式不匹配，已保留当前分支");
  // 两个 Show 均不能移动，各自的时间轴被许多组件借用。只转移不含此类引用的运行时对象。
  from.audio.swap(to.audio);
  from.hit.swap(to.hit);
  from.game.swap(to.game);
  from.movie.swap(to.movie);
  from.second_movie.swap(to.second_movie);
  to.uploaded_slot = -1;
  to.uploaded = -1;
  to.title_time = -999;
  to.InvalidateCast();
  TransferControls(to, from);
  active.swap(standby_);
}

void BranchSwitch::Update(std::unique_ptr<Show>& active, const Rom& rom,
                          bool editing) {
  if (!active || !active->request.auto_branch || !active->game ||
      active->finished || active->leave || editing)
    return;
  auto& current = *active;
  const auto group = current.game->BranchGroup();
  if (!group)
    return;
  if (round_ != current.game.get()) {
    round_ = current.game.get();
    failed_cast_.reset();
  }
  const double gate = current.game->chart.groups.at(*group).hit;
  const double now = current.audio->Time();
  const int wanted = current.game->BranchSuccess() ? 2 : 1;
  const bool change = wanted != current.timeline.branch;
  // 成功后保留普通分支供重试。错过目标时及时释放候选，不在整首歌中常驻第二份资源。
  const bool need =
      change || wanted == 2 ||
      (now >= gate - kPreloadSeconds && now <= gate + kMissedGrace);
  const auto& cast = current.request.cast;
  if (standby_ && (!need || standby_->request.cast != cast))
    standby_.reset();
  if (uploading_ && (!need || preparing_cast_ != cast))
    uploading_.reset();
  try {
    if (pending_.valid()) {
      if (!need || preparing_cast_ != cast)
        progress_->cancelled = true;
      if (pending_.wait_for(std::chrono::seconds(0)) !=
          std::future_status::ready)
        return;
      auto job = std::move(progress_);
      if (job->cancelled)
        pending_ = {};
      else
        Accept(current, pending_.get());
    }
    if (!need || failed_cast_ == cast)
      return;
    // 把 60 Hz 帧预算中的 1.5 毫秒留给后台资源提交，粒度为单张材质或单个子网格。
    if (uploading_) {
      auto& next = uploading_->show;
      if (!uploading_->Advance(std::chrono::microseconds(1500),
                               PreparedShow::Output::kBuffered))
        return;
      standby_ = std::move(next);
      uploading_.reset();
    }
    if (!standby_)
      begin(current, rom, gate);
    else if (change)
      Activate(active);
  } catch (const std::exception& error) {
    failed_cast_ = cast;
    uploading_.reset();
    standby_.reset();
    progress_.reset();
    current.Warn(error.what());
    current.Announce("自动分支未切换，继续当前演出");
  }
}

}  // namespace anydiva::player
