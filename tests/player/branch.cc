#include "player/branch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>

#include "gameplay/hud.h"
#include "gameplay/rhythm.h"
#include "pipeline/pipeline.h"
#include "player/checks.h"
#include "player/show.h"
#include "player/show_load.h"

namespace anydiva::player {
namespace {
// 保留测试失败时的第一个条件，诊断输出由 main 统一记录。
void Require(bool ok, const std::string& issue) {
  if (!ok)
    throw std::runtime_error("Branch: " + issue);
}

// 依次命中分支目标前的音符，避免只跳到目标判定而漏掉先前的 HOLD 或连续滑动。
void PerformTo(RhythmGame& game, size_t stop) {
  for (size_t i = 0; i < stop; ++i) {
    const auto& group = game.chart.groups[i];
    const int mask = group.Mask();
    game.Advance(group.hit, mask, mask);
    game.Advance(group.hit + .001, 0, 0);
  }
}

// 与实际会话相同地轮询后台结果，只在离线检查暂停音轨以获得可重复的判定时间。
void Prepare(BranchSwitch& branch, std::unique_ptr<Show>& show,
             const Rom& rom) {
  using Clock = std::chrono::steady_clock;
  const auto started = Clock::now();
  const auto limit = started + std::chrono::seconds(50);
  double peak = 0, total = 0;
  size_t polls = 0;
  do {
    const auto before = Clock::now();
    branch.Update(show, rom, false);
    const auto after = Clock::now();
    const auto elapsed =
        std::chrono::duration<double, std::milli>(after - before).count();
    peak = std::max(peak, elapsed);
    total += elapsed;
    ++polls;
    Require(show->warning.empty(), show->warning);
    if (branch.Ready()) {
      // 峰值只统计主线程轮询及上传，墙钟时间还包含解码、任务等待与测试轮询间隔。
      std::cout
          << "Branch preparation polls " << polls << "  main_ms " << total
          << "  peak_ms " << peak << "  wall_ms "
          << std::chrono::duration<double, std::milli>(after - started).count()
          << std::endl;
      return;
    }
    SDL_Delay(2);
  } while (Clock::now() < limit);
  throw std::runtime_error("Branch preparation timed out");
}
}  // namespace

void TestBranch(const Rom& rom, const Options& opts, Renderer& renderer,
                Scores& scores) {
  const auto* source = rom.Find(opts.pv ? opts.pv : 600);
  Require(source && source->Choose(), "missing chart");
  Request request{source->ForChart(*source->Choose()),
                  Mode::kPractice,
                  opts.cast,
                  3,
                  false,
                  opts.toon,
                  1};
  request.auto_branch = true;
  auto show = std::make_unique<Show>(request, rom, opts, 0);
  BranchSwitch branch;
  auto* clock = show->audio.get();
  const auto group = show->game->BranchGroup();
  Require(group.has_value(), "no special group in this chart");
  const auto& note = show->game->chart.groups.at(*group);
  const double gate = note.hit;
  const int mask = note.Mask();
  const double inspect = opts.start > 0 ? opts.start : gate + 1.5;
  auto capture = [&](const char* label) {
    const auto path = ShowLoad::PathText(opts.output / label);
    for (int frame = 0; frame < 2; ++frame) {
      Require(renderer.begin(), "empty window");
      show->Draw(renderer, scores, inspect);
      if (frame) {
        show->ExportFrame(path, inspect, renderer);
        renderer.Graphics().Log(path);
      }
      renderer.end(frame ? path : std::string{});
    }
  };
  show->Seek(gate - 1.);
  Prepare(branch, show, rom);
  auto* normal = show.get();
  Require(show->timeline.branch == 1 && show->mixed_sounds == 0,
          "normal branch changed while loading");
  PerformTo(*show->game, *group);
  show->Seek(gate);
  show->hud->use_rom = false;
  show->hud->dim = .15f;
  show->hud->Activate(2);
  show->hud->PauseKey(SDLK_DOWN, show->offset, show->lyrics);
  show->hud->song_offset = 12;
  show->down = mask;
  show->game->Advance(gate, mask, mask);
  Require(show->game->BranchSuccess(), "target did not trigger");
  auto* game = show->game.get();
  const auto state = game->code_counts;
  const int points = game->score, combo = game->combo, life = game->life;
  branch.Update(show, rom, true);
  Require(show.get() == normal, "changed while editor open");
  branch.Update(show, rom, false);
  Require(show.get() != normal && show->timeline.branch == 2 &&
              show->mixed_sounds > 0,
          "success stage or SE");
  Require(show->audio.get() == clock && clock->Paused() &&
              std::abs(clock->Time() - gate) < .0001,
          "audio clock restarted");
  Require(show->game.get() == game && game->score == points &&
              game->combo == combo && game->life == life &&
              game->code_counts == state && show->down == unsigned(mask),
          "score, combo or input restarted");
  Require(!show->hud->use_rom && show->hud->dim == .15f, "HUD changed");
  Require(show->hud->PauseKey(SDLK_RIGHT, show->offset, show->lyrics) &&
              show->hud->song_offset == 13 && show->hud->timing_adjusted,
          "Branch lost song calibration submenu");
  show->hud->PauseKey(SDLK_ESCAPE, show->offset, show->lyrics);
  show->Seek(inspect);
  capture("branch-success");
  std::cout << "PV " << source->id << "  target " << gate << "  combo " << combo
            << "  score " << points << "  success sounds " << show->mixed_sounds
            << std::endl;

  show->Retry();
  branch.Update(show, rom, false);
  TestRestart(show, renderer, nullptr, true);
  Require(show.get() == normal && show->timeline.branch == 1 &&
              !show->mixed_sounds && !show->game->BranchSuccess() &&
              !show->game->score &&
              std::abs(clock->Time() + show->game->chart.music_start) < .1,
          "retry did not restore normal");
  show->Seek(gate);
  Prepare(branch, show, rom);
  show->game->Advance(gate + .5, 0, 0);
  show->Seek(inspect);
  branch.Update(show, rom, false);
  Require(show.get() == normal && !show->game->BranchSuccess() &&
              !show->mixed_sounds,
          "miss triggered success");
  capture("branch-normal");
  renderer.VerifyCaptures(2);

  // 切歌时即使后台刚开始解码，也必须回收未交付的备用分支。
  branch.Reset();
  show->Seek(gate - 1.);
  branch.Update(show, rom, false);
  branch.Reset();
  Require(!branch.Ready() && show->audio.get() == clock,
          "cancel replaced current show");
  std::cout << "Automatic branch passed on " << renderer.Backend() << std::endl;
}
}  // namespace anydiva::player
