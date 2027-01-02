#include <chrono>
#include <iostream>
#include <stdexcept>

#include <imgui.h>
#include <imgui_internal.h>

#include "gameplay/hud.h"
#include "gameplay/progression.h"
#include "gameplay/rhythm.h"
#include "gameplay/scores.h"
#include "menu/gallery.h"
#include "player/player.h"

namespace {
using namespace anydiva;
namespace fs = std::filesystem;

// Release 下也执行检查，避免断言宏去掉定位、切页等带状态的测试步骤。
void Check(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

struct Fixture {
  fs::path dir;
  std::string output;

  // 独占新建的临时目录。禁用 ImGui 配置文件，无需窗口、GPU 或音频设备。
  Fixture()
      : dir(fs::temp_directory_path() /
            ("AnyDIVA-rhythm-ui-" +
             std::to_string(std::chrono::steady_clock::now()
                                .time_since_epoch()
                                .count()))) {
    Check(fs::create_directory(dir), "Cannot create test directory");
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280, 720};
    io.DeltaTime = 1.f / 60;
    // End() 会清空内部日志。将本上下文的日志接收端绑定到内存，不读写系统剪贴板。
    auto& platform = ImGui::GetPlatformIO();
    platform.Platform_ClipboardUserData = &output;
    platform.Platform_SetClipboardTextFn = [](ImGuiContext* ctx,
                                              const char* text) {
      *static_cast<std::string*>(ctx->PlatformIO.Platform_ClipboardUserData) =
          text;
    };
    unsigned char* pixels;
    int w, h;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
  }

  // 异常退出也只清理本测试独占的目录。
  ~Fixture() {
    ImGui::DestroyContext();
    std::error_code ignored;
    fs::remove_all(dir, ignored);
  }
};

// 使用实际四押和两份 DSC 投影，验证命中记录不会冒充播放器当前加载的演出路线。
void CheckBranchHud(const Rom& rom, Fixture& fixture) {
  const auto path = rom.root / "script/pv_600_extreme.dsc";
  const auto normal = ChartTimeline::Load(path, 1);
  const auto success = ChartTimeline::Load(path, 2);
  RhythmHud playing(normal), preview(success);
  const auto game = RhythmGame::Replay(RhythmChart::Read(normal.script), 3);
  Check(game.BranchSuccess(), "Missing PV600 special group");
  const auto index = *game.BranchGroup();
  const auto time = game.chart.groups.at(index).hit;
  const std::string label = "分支目标 #" + std::to_string(index + 1);
  int offset = 0;
  double seek = -1;
  auto frame = [&](bool mv, bool activate) {
    fixture.output.clear();
    ImGui::NewFrame();
    ImGui::LogToClipboard();
    ImGui::SetNextWindowSize({640, 660});
    ImGui::Begin("Branch target");
    if (mv)
      preview.InspectMv(1., seek);
    else
      playing.Inspect(game, time, 0, offset);
    if (activate)
      ImGui::ActivateItemByID(ImGui::GetID("定位分支目标"));
    ImGui::End();
    ImGui::Render();
    Check(fixture.output.find(label) != std::string::npos &&
              fixture.output.find("164.50580 s") != std::string::npos,
          "Branch target label or timestamp");
  };
  frame(false, false);
  Check(fixture.output.find("演出路线 普通") != std::string::npos &&
            fixture.output.find("首次命中") != std::string::npos &&
            fixture.output.find("COOL [0]") != std::string::npos &&
            fixture.output.find("定位分支目标") == std::string::npos,
        "Judgement branch status");
  frame(true, true);
  Check(seek < 0, "MV jumped before activating the button");
  frame(true, false);
  Check(seek == time &&
            fixture.output.find("演出路线 成功") != std::string::npos &&
            fixture.output.find("首次命中") == std::string::npos,
        "MV branch jump or route");
}

// 两条路径共用开场的十个普通判定组，只平移音轨时间，保留原有组间距和飞行时长。
// 直接在保护期末截取可能切进连滑，纯续点既不扣血也不参与漏键统计。
RhythmGame MissedIntro(const ChartTimeline& tl, bool after_safety) {
  auto chart = RhythmChart::Read(tl.script);
  Check(chart.groups.size() >= 10, "Insufficient notes for result fixture");
  chart.groups.resize(10);
  chart.targets = 0;
  for (const auto& group : chart.groups)
    chart.targets += static_cast<int>(group.notes.size());
  RhythmGame game(std::move(chart), 2, false);
  Check(game.JudgementCount() == 10, "Expected ten ordinary groups");
  if (after_safety) {
    for (auto& group : game.chart.groups) {
      group.spawn += game.SafetyDuration();
      group.hit += game.SafetyDuration();
    }
  }
  game.Finish();
  if (after_safety)
    Check(
        game.failed && game.life == 0 && game.counts[5] == 7 && game.next == 7,
        "Seventh miss after protection must end HARD");
  else
    Check(!game.failed && !game.Cleared() && game.life == 76 &&
              game.counts[5] == 10,
          "Safety should keep an unsuccessful run alive");
  return game;
}

// 失败结果中的剩余三组不能补入漏键。
void CheckFailedResult(const Rom& rom, Fixture& fixture) {
  const auto tl = ChartTimeline::Load(rom.root / "script/pv_832_hard.dsc");
  auto game = MissedIntro(tl, true);
  RhythmHud hud(tl);
  hud.use_rom = false;
  int choice = 0, offset = 0;
  bool lyrics = false;
  auto frame = [&](const char* button) {
    fixture.output.clear();
    ImGui::NewFrame();
    ImGui::LogToClipboard();
    int action = hud.Draw(game, 0, 0, "HARD", false, false, true, true, choice,
                          offset, lyrics);
    auto* window = ImGui::FindWindowByName("演奏结果###RhythmResult");
    Check(window && window->Active, "ImGui result not active");
    if (button)
      ImGui::ActivateItemByID(window->GetID(button));
    ImGui::Render();
    return action;
  };
  Check(frame("重新开始  R") == 0, "Unexpected result action");
  Check(fixture.output.find("70.00%") != std::string::npos &&
            fixture.output.find("WRONG + WORST") != std::string::npos &&
            fixture.output.find("未通过 · 不计成绩") != std::string::npos &&
            fixture.output.find("新纪录") == std::string::npos,
        "Failed result statistics");
  Check(frame("返回曲库  Enter") == 2 && frame(nullptr) == 3,
        "Result retry and return");
}

// 音轨保持不变，只推进 ImGui 时钟。检查完整演出、主动跳过、鼠标单击与重试复位。
void CheckRomResults(const Rom& rom) {
  const auto* song = rom.Find(832);
  Check(song != nullptr, "Missing result song");
  const auto tl = ChartTimeline::Load(rom.root / "script/pv_832_hard.dsc");
  auto game = MissedIntro(tl, false);
  RhythmHud hud(rom, *song, tl);
  auto& io = ImGui::GetIO();
  int choice = 0, offset = 0;
  bool lyrics = false;
  auto frame = [&](float elapsed) {
    io.DeltaTime = elapsed;
    ImGui::NewFrame();
    const int action = hud.Draw(game, game.last_hit, 0, "HARD", false, true,
                                true, false, choice, offset, lyrics);
    ImGui::Render();
    return action;
  };
  constexpr float kStep = 1.f / 60;
  // 未达线但仍有生命时只播四秒的评级，零血才需要额外的 FAILED 动画。
  Check(frame(kStep) == 0 && hud.ResultPage() == 0 && frame(4) == 0 &&
            hud.ResultPage() == 1,
        "A protected run should skip the failure banner");
  hud.Reset();
  game = MissedIntro(tl, true);
  Check(frame(kStep) == 0 && hud.ResultPage() == 0 && frame(4) == 0 &&
            hud.ResultPage() == 0 && frame(3) == 0 && hud.ResultPage() == 1,
        "Frozen audio prevented ROM result progression");
  io.AddMousePosEvent(640, 310);
  io.AddMouseButtonEvent(0, true);
  Check(frame(kStep) == 0 && hud.ResultPage() == 2,
        "The opening click activated a result action");
  io.AddMouseButtonEvent(0, false);
  Check(frame(kStep) == 0 && hud.ResultKey(SDLK_RETURN) == 3,
        "Default result action must return to song selection");
  Check(hud.ResultKey(SDLK_UP) == 0 && frame(kStep) == 0 &&
            hud.ResultKey(SDLK_KP_ENTER) == 2 &&
            hud.ResultKey(SDLK_DOWN) == 0 && frame(kStep) == 0 &&
            hud.ResultKey(SDLK_RETURN) == 3,
        "Static mouse overrode keyboard navigation");
  io.AddMouseButtonEvent(0, true);
  Check(frame(kStep) == 2, "Result retry click missed");
  io.AddMouseButtonEvent(0, false);
  hud.Reset();
  Check(frame(kStep) == 0 && hud.ResultPage() == 0 &&
            hud.ResultKey(SDLK_ESCAPE) == 3 && hud.ResultKey(SDLK_R) == 2,
        "Retry did not reset the result state");
  Check(hud.ResultKey(SDLK_SPACE) == 0 && hud.ResultPage() == 1 &&
            hud.ResultKey(SDLK_RETURN) == 0 && hud.ResultPage() == 2 &&
            hud.ResultKey(SDLK_SPACE) == 3,
        "Result skip and default return");
  hud.Reset();
  hud.SetVpResult(10, 15870);
  Check(hud.ResultKey(SDLK_RETURN) == 0 && hud.ResultPage() == 1 &&
            hud.ResultKey(SDLK_RETURN) == 0 && hud.ResultPage() == 3 &&
            frame(kStep) == 0 && frame(2) == 0 && hud.ResultPage() == 3 &&
            hud.ResultKey(SDLK_RETURN) == 0 && hud.ResultPage() == 2,
        "VP presentation must not skip the detail or retry screen");
}

// 只给本局经验，不发放 VP。用独立界面时钟推进结算，音轨、成绩及本机档案均保持不变。
void CheckRankResult(const Rom& rom, Fixture& fixture) {
  const auto* song = rom.Find(832);
  Check(song != nullptr, "Missing rank result song");
  const auto tl = ChartTimeline::Load(rom.root / "script/pv_832_hard.dsc");
  const auto game = RhythmGame::Replay(RhythmChart::Read(tl.script), 2);
  const auto table = RankTable::Load(rom.root);
  const RankChange rank{table.At(65), table.At(85)};
  RhythmHud hud(rom, *song, tl);
  constexpr float kStep = 1.f / 60;
  int choice = 0, offset = 0;
  bool lyrics = false;
  auto frame = [&](float elapsed) {
    ImGui::GetIO().DeltaTime = elapsed;
    ImGui::NewFrame();
    if (!hud.use_rom) {
      fixture.output.clear();
      ImGui::LogToClipboard();
    }
    const int action = hud.Draw(game, 10., 0, "HARD", false, false, true, false,
                                choice, offset, lyrics);
    ImGui::Render();
    Check(action == 0, "Drawing rank triggered a result action");
  };
  auto silent = [&] { return !hud.RankGrowing() && hud.RankEffectFrame() < 0; };
  auto advance = [&] {
    Check(hud.ResultKey(SDLK_RETURN) == 0 && hud.ResultPage() == 1 &&
              hud.ResultKey(SDLK_KP_ENTER) == 0,
          "Rank results skipped the detail page");
  };

  hud.SetRank(rank);
  advance();
  Check(hud.ResultPage() == 3 && silent(), "Rank-only page not selected");
  frame(kStep);
  Check(silent(), "Entry animation started the gauge early");
  frame(66 * kStep);
  Check(hud.RankGrowing() && hud.RankEffectFrame() < 0,
        "Missing growth before the first level threshold");

  // F7 临时改画 ImGui，不丢失已提交的等级，不重播奖励入场，也不重复播放音效。
  hud.use_rom = false;
  frame(kStep);
  Check(silent() && hud.ResultPage() == 3 &&
            fixture.output.find("玩家等级") != std::string::npos &&
            fixture.output.find("+20") != std::string::npos &&
            fixture.output.find("获得 VP") == std::string::npos,
        "ImGui lost rank-only result or played hidden effects");
  hud.use_rom = true;
  frame(.5f);
  const float effect = hud.RankEffectFrame();
  Check(hud.ResultPage() == 3 && effect > 0 && hud.RankGrowing(),
        "F7 restarted the rank page instead of resuming it");
  frame(1.f);
  Check(!hud.RankGrowing() && hud.RankEffectFrame() > effect,
        "Rank effect stopped with growth or restarted");
  Check(hud.ResultKey(SDLK_SPACE) == 0 && hud.ResultPage() == 2 && silent() &&
            hud.ResultKey(SDLK_RETURN) == 3,
        "Leaving rewards must silence the gauge and return to selection");

  // 从正在播放升级效果的页面重开，下一局没有奖励时应从明细直接到操作页。
  hud.Reset();
  hud.SetRank(rank);
  advance();
  frame(kStep);
  frame(2.f);
  Check(hud.RankEffectFrame() >= 0 && hud.ResultKey(SDLK_R) == 2,
        "Retry during rank animation");
  hud.Reset();
  Check(hud.ResultPage() == 0 && silent(), "Rank state survived reset");
  advance();
  Check(hud.ResultPage() == 2 && hud.ResultKey(SDLK_ESCAPE) == 3,
        "Retry retained the previous rank-only page");
  hud.use_rom = false;
  frame(kStep);
  Check(fixture.output.find("玩家等级") == std::string::npos &&
            hud.ResultKey(SDLK_RETURN) == 3,
        "ImGui kept a previous rank after retry");
  hud.modifier = 1;
  frame(kStep);
  Check(fixture.output.find("音符选项已开启 · 不计成绩和经验") !=
            std::string::npos,
        "An unranked clear looked like a save failure");
}

// 同一演奏实例来回切换 F7，检查两套界面、暂停子菜单和结算共用一份局内状态。
void CheckHud(const Rom& rom) {
  auto song = rom.Find(832);
  Check(song != nullptr, "Missing PV832");
  auto tl = ChartTimeline::Load(rom.root / "script/pv_832_easy.dsc");
  auto chart = RhythmChart::Read(tl.script);
  RhythmGame game(chart, 0, false);
  RhythmHud hud(rom, *song, tl);
  int choice = 0, offset = 0;
  bool lyrics = true;
  // 比较 ImGui 背景层顶点数，确认切换确实改变绘制路径，避免两套界面一起回退。
  auto frame = [&](bool rom_mode, bool paused, bool finished) {
    hud.use_rom = rom_mode;
    ImGui::NewFrame();
    auto action = hud.Draw(game, 3., 0, "EASY", true, paused, finished, false,
                           choice, offset, lyrics);
    int vertices = ImGui::GetBackgroundDrawList()->VtxBuffer.Size;
    ImGui::Render();
    Check(action == 0, "Unrequested HUD action");
    return vertices;
  };
  int rom_vertices = 0;
  for (bool use : {true, false, true, false}) {
    int vertices = frame(use, false, false);
    if (use)
      rom_vertices = vertices;
    else
      Check(vertices > rom_vertices, "ImGui gameplay fallback not drawn");
    frame(use, true, false);
    Check(hud.Activate(2) == 0, "Timing menu requested a playback action");
    frame(use, true, false);
    Check(hud.PauseKey(SDLK_RIGHT, offset, lyrics) &&
              hud.PauseKey(SDLK_ESCAPE, offset, lyrics),
          "Timing menu");
    Check(hud.Activate(3) == 0, "Options menu requested a playback action");
    frame(use, true, false);
    // 模拟同一批按键中修改歌词、退出子菜单、立即继续。中间没有绘制帧。
    const bool before = lyrics;
    Check(hud.PauseKey(SDLK_DOWN, offset, lyrics) &&
              hud.PauseKey(SDLK_RIGHT, offset, lyrics) &&
              hud.PauseKey(SDLK_ESCAPE, offset, lyrics) &&
              !hud.PauseKey(SDLK_SPACE, offset, lyrics),
          "Pause options must release the resume shortcut");
    hud.Reset();
    Check(lyrics != before, "Resuming lost the lyric switch");
    frame(use, false, false);
    Check(lyrics != before, "Drawing repeated the lyric switch");
  }
  Check(offset == 4 && game.next == 0 && game.score == 0,
        "Pause changed timing or judged groups");
  // 两项各自按毫秒钳制，不能将合计再次钳到单项上限。暂停恢复保留本曲值与辅助选择。
  auto key = [&](int code) { return hud.PauseKey(code, offset, lyrics); };
  Check(hud.Activate(2) == 0 && hud.song_offset == 0, "Default song offset");
  for (int i = 0; i < 170; ++i)
    key(SDLK_RIGHT);
  Check(hud.timing_adjusted && offset == 150 && hud.song_offset == 0,
        "Global calibration limit");
  hud.timing_adjusted = false;
  Check(key(SDLK_RIGHT) && hud.timing_adjusted && offset == 150,
        "An adjustment beyond the upper limit must still freeze result scores");
  hud.timing_adjusted = false;
  Check(key(SDLK_DOWN) && !hud.timing_adjusted,
        "Selecting a timing row changed scores");
  for (int i = 0; i < 170; ++i)
    key(SDLK_RIGHT);
  Check(hud.timing_adjusted && hud.song_offset + offset == 300 &&
            key(SDLK_UP) && key(SDLK_LEFT) && offset == 149 &&
            hud.song_offset == 150 && key(SDLK_DOWN),
        "Calibration channels must stay independent");
  for (int i = 0; i < 320; ++i)
    key(SDLK_LEFT);
  Check(hud.song_offset == -150 && key(SDLK_ESCAPE),
        "Song calibration lower bound");
  hud.timing_adjusted = false;
  Check(hud.Activate(3) == 0 && hud.assist && key(SDLK_UP) && key(SDLK_LEFT) &&
            !hud.assist && !hud.timing_adjusted,
        "Assistance option navigation");
  hud.Reset();
  Check(!hud.assist && hud.song_offset == -150,
        "Resume lost assistance or calibration");
  game = RhythmGame::Replay(std::move(chart), 0);
  int score = game.score;
  for (bool use : {true, false, true, false})
    frame(use, false, true);
  Check(game.Cleared() && game.score == score,
        "Results changed during F7 switching");
}

// 选曲回传须以 PV 和难度为准。用不同分数与达成率反转排序，覆盖翻页和首末行。
void CheckGallery(const Rom& rom, const fs::path& dir) {
  Options opts;
  opts.check = opts.muted = true;
  Scores scores(dir / "fixture.json");
  auto charts = scores.List(rom.songs, ScoreView::kAll);
  Check(charts.size() > 18, "Not enough charts for paging");
  for (int i = 0; i < 16; ++i) {
    const auto& row = charts.at(2 + i);
    Check(scores.Save(row.pv, row.level, {1000 + i, 102. - i, "GREAT"}),
          "Fixture score commit failed");
  }
  Gallery gallery(rom, opts, scores);
  // 只绘制列表，不加载影片或启动音频。
  auto frame = [&] {
    Check(gallery.Active() && !gallery.Playing(),
          "Unexpected gallery playback");
    std::string error;
    ImGui::NewFrame();
    gallery.Draw(error);
    ImGui::Render();
    Check(error.empty(), "Gallery reported an error");
  };
  using Page = Gallery::Page;
  for (auto page : {Page::kRecords, Page::kRanking}) {
    gallery.Open(page, 0);
    for (bool alternate : {false, true}) {
      if (alternate)
        gallery.Key(SDLK_F);
      frame();
      const bool all = page == Page::kRecords && !alternate;
      const int last = all ? int(charts.size()) - 1 : 15;
      for (int i : {0, 1, 9, last}) {
        gallery.Key(i == 0   ? SDLK_HOME
                    : i == 1 ? SDLK_DOWN
                    : i == 9 ? SDLK_PAGEDOWN
                             : SDLK_END);
        frame();
        gallery.Key(SDLK_RETURN);
        auto picked = gallery.Take();
        int index = all                                    ? i
                    : page == Page::kRanking && !alternate ? 17 - i
                                                           : i + 2;
        const auto& expected = charts.at(index);
        Check(picked && !picked->tutorial && picked->pv == expected.pv &&
                  picked->level == expected.level,
              "Wrong chart selected from gallery");
        Check(!gallery.Take(), "Gallery returned a duplicate selection");
      }
    }
    gallery.Close();
  }
  std::cout << "Gallery: " << charts.size()
            << " charts, 4 views and 16 selections\n";
}
}  // namespace

// 唯一参数是只读 ROM 根目录，测试成绩与游戏存档隔离。
int main(int argc, char** argv) try {
  Check(argc == 2, "Expected ROM folder");
  Fixture fixture;
  auto rom = anydiva::Rom::Open(argv[1]);
  CheckHud(rom);
  CheckRomResults(rom);
  CheckRankResult(rom, fixture);
  CheckBranchHud(rom, fixture);
  CheckFailedResult(rom, fixture);
  CheckGallery(rom, fixture.dir);
  std::cout
      << "Rhythm UI: F7 HUD, branch, rank, failed result and ROM actions passed\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
