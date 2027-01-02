#include "media/menu_audio.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

#include "dummy_audio.h"
#include "media/audio_output.h"
#include "media/hitsound.h"
#include "resources/rom.h"

using namespace anydiva;

namespace {
using Clock = std::chrono::steady_clock;
using Theme = MenuAudio::ThemeStatus;
namespace fs = std::filesystem;

void Require(bool ok, const char* what) {
  if (!ok)
    throw std::runtime_error(what);
}

// 两个播放器均使用真实混音器，所有结果留在内存中。不打开设备也不导出任何游戏数据。
void TestHitChoices(const fs::path& root) {
  using enum HitCue;
  MenuAudio menu(root, true);
  menu.SetVolumes(0, 0, 1);
  auto render = [](auto& mixer, bool audible = true) {
    std::vector<std::int16_t> pcm(22050 * 2);
    Require(mixer.MixOffline(pcm), "Cannot render offline hit sound");
    bool signal = std::any_of(pcm.begin(), pcm.end(),
                              [](int sample) { return std::abs(sample) > 8; });
    Require(signal == audible, "Unexpected hit sound signal");
    return pcm;
  };
  auto preview = [&](int category, int id, std::string_view level = "NORMAL") {
    if (!menu.PreviewHit(category, id, 401, level) || !menu.HasSignal())
      throw std::runtime_error("Missing preview " + std::to_string(category) +
                               "/" + std::to_string(id));
    return render(menu);
  };
  int count = 0;
  for (int group = 0; group < int(kHitCounts.size()); ++group) {
    auto options = HitOptions(root, group);
    Require(int(options.size()) == kHitCounts[group],
            "Incomplete hit sound table");
    for (int id = 0; id < kHitCounts[group]; ++id) {
      Require(options.at(id).id == id && !options.at(id).name.empty(),
              "Invalid hit sound option");
      preview(group, id);
      ++count;
    }
  }
  // PV401 的 NORMAL 覆盖为 22_wood2，同曲 HARD 沿用 24_tambourine。
  auto normal = preview(0, 0);
  auto hard = preview(0, 0, "HARD");
  Require(normal != hard && normal == preview(0, 0) &&
              normal == preview(0, 18) && hard == preview(0, 21),
          "PV standard ignored chart override");
  Require(!menu.PreviewHit(2, 18) && !menu.Active() && !menu.DeviceId(),
          "Invalid hit preview retained the previous voice");
  menu.SetVolumes(0, 1, 0);
  Require(menu.PreviewHit(0, 1), "Muted preview rejected");
  render(menu, false);
  Require(menu.Operation("sel_button"), "Missing independent menu voice");
  menu.StopHitPreview();
  render(menu);
  menu.Stop();
  menu.SetVolumes(0, 0, 1);
  preview(2, 0);
  menu.Suspend();
  Require(!menu.PreviewHit(2, 1) && !menu.Active(), "Preview survived suspend");
  menu.Update();
  render(menu, false);

  for (int index = 0; index < kHitCounts[0]; ++index) {
    HitSelection chosen{};
    for (size_t i = 0; i < chosen.size(); ++i)
      chosen[i] = index % kHitCounts[i];
    HitSound game(root, 401, chosen, "NORMAL", true);
    auto play = [&](HitCue cue) {
      game.Stop();
      game.Tap(cue);
      return render(game);
    };
    Require(play(kButton) == preview(0, chosen[0]),
            "Button selection mismatch");
    if (index < kHitCounts[1])
      Require(play(kSlide) == preview(1, chosen[1]),
              "Slide selection mismatch");
    if (index < kHitCounts[2]) {
      auto first = play(kChainFirst);
      auto sub = play(kChainSub);
      auto success = play(kChainSuccess);
      auto failure = play(kChainFailure);
      Require(
          first != sub && success != failure && first != preview(2, chosen[2]),
          "Wrong chain event source");
      game.Stop();
      game.Tap(kChainFirst);
      game.Tap(kChainFailure);
      Require(render(game) == failure, "Chain tail continued after failure");
    }
    if (index < kHitCounts[3])
      play(kTouch);
    if (index < kHitCounts[4]) {
      Require(play(kMixLeft) == preview(4, chosen[4]),
              "Mix button selection mismatch");
      play(kMixRight);
      // 第 2 个原始循环音只有 444 ms。菜单播一遍，演奏端会按有效循环区间继续。
      auto loop = play(kMixLoop);
      auto once = preview(5, chosen[5]);
      Require(std::equal(loop.begin(), loop.begin() + 2 * 11025, once.begin()),
              "Mix slide selection mismatch");
      if (index == 1)
        Require(loop != once && !menu.Active(),
                "Short Mix loop was not repeated");
      auto end = play(kMixEnd);
      game.Stop();
      game.Tap(kMixLoop);
      game.Tap(kMixEnd);
      Require(render(game) == end, "Mix loop continued after end");
    }
    game.Stop();
    render(game, false);
  }
  HitSound standard(root, 401, {}, "HARD", true);
  standard.Tap();
  Require(render(standard) == hard, "Gameplay ignored shared PV button");
  standard.SetVolume(0);
  standard.Tap(kSlide);
  render(standard, false);
  Require(!standard.DeviceRemoved(0), "Offline mixer had a device");
  std::cout
      << count
      << " preview options, 11 gameplay cues and independent volumes passed\n";
}

// Update() 只轮询已完成的任务，超时防止后台线程异常让测试永久挂起。
void AwaitTheme(MenuAudio& mixer, Theme expected) {
  auto deadline = Clock::now() + std::chrono::seconds(5);
  while (mixer.GetThemeStatus() == Theme::kLoading && Clock::now() < deadline) {
    mixer.Update();
    std::this_thread::yield();
  }
  Require(mixer.GetThemeStatus() == expected,
          "Unexpected asynchronous theme result");
}

// 全程使用离线混音器。无需播放器或音频设备即可检查主题、试听、退出与暂停的提交顺序。
void TestThemeQueue(const fs::path& root, const Song& song) {
  MenuAudio mixer(root, true);
  std::array<std::int16_t, 4096> scratch{};
  const auto start = Clock::now();
  Require(mixer.RequestTheme(0) && mixer.RequestTheme(1) &&
              mixer.RequestTheme(2, false),
          "Queue themes");
  const auto submitted = Clock::now();
  Require(mixer.GetThemeStatus() == Theme::kLoading && !mixer.Active(),
          "Theme published before update");
  AwaitTheme(mixer, Theme::kReady);
  const auto ready = Clock::now();
  Require(mixer.Theme() == 2 && mixer.MixOffline(scratch) &&
              mixer.FramePosition() == 2048,
          "Old theme request replaced latest");
  Require(mixer.RequestTheme(2) && mixer.GetThemeStatus() == Theme::kReady &&
              mixer.FramePosition() == 2048,
          "Unchanged theme lost playback cursor");
  // 副歌先提交、主题后完成。此时只能更改返回目标，不能用菜单开头覆盖正在试听的片段。
  Require(
      mixer.Preview(song.audio_path, song.preview_start, song.preview_length),
      "Begin preview before theme");
  auto pos = mixer.FramePosition();
  Require(mixer.RequestTheme(0) && mixer.RequestTheme(0),
          "Request theme during preview");
  AwaitTheme(mixer, Theme::kReady);
  Require(mixer.Theme() == 0 &&
              mixer.GetPreviewStatus() == MenuAudio::PreviewStatus::kPlaying &&
              mixer.FramePosition() == pos,
          "Late theme interrupted preview");
  mixer.StopPreview(true);
  Require(mixer.FramePosition() == 0 && mixer.Theme() == 0 && mixer.Active(),
          "Preview restored outdated theme");
  Require(mixer.RequestTheme(1), "Queue theme before stop");
  mixer.Stop();
  mixer.Update();
  Require(mixer.GetThemeStatus() == Theme::kIdle && !mixer.Active(),
          "Stopped theme returned");
  Require(mixer.RequestTheme(1) &&
              mixer.RequestPreview(song.audio_path, song.preview_start,
                                   song.preview_length),
          "Queue theme and preview before load");
  mixer.Suspend();
  Require(!mixer.RequestTheme(2), "Suspended menu accepted theme");
  mixer.Update();
  Require(mixer.GetThemeStatus() == Theme::kIdle &&
              mixer.GetPreviewStatus() == MenuAudio::PreviewStatus::kIdle &&
              !mixer.Active(),
          "Cancelled load restored stale requests");
  Require(mixer.RequestTheme(2) && mixer.GetThemeStatus() == Theme::kReady &&
              mixer.Active(),
          "Warm theme cache lost");
  Require(mixer.RequestTheme(1), "Queue theme on exit");
  std::cout
      << "Theme queue, three requests "
      << std::chrono::duration<double, std::milli>(submitted - start).count()
      << " ms, ready "
      << std::chrono::duration<double, std::milli>(ready - start).count()
      << " ms\n";
}

// 仅操作临时副本。失败后保留旧主题，在原路径恢复文件并重试成功。
void TestThemeRetry(const fs::path& root, const Song& song) {
  const auto scratch =
      fs::temp_directory_path() /
      ("anydiva-bgm-" +
       std::to_string(Clock::now().time_since_epoch().count()));
  Require(fs::create_directory(scratch), "Create temporary theme folder");

  struct Cleanup {
    fs::path path;

    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  } cleanup{scratch};

  auto bgm = fs::path("sound") / "bgm";
  fs::create_directories(scratch / bgm);
  auto restore = [&](const char* file) {
    Require(fs::copy_file(root / bgm / file, scratch / bgm / file),
            "Stage theme test file");
  };
  restore("selector_ft_lp.ogg");
  MenuAudio mixer(scratch, true);
  Require(mixer.RequestTheme(2), "Queue original theme");
  AwaitTheme(mixer, Theme::kReady);
  std::array<std::int16_t, 512> scratch_pcm{};
  Require(mixer.MixOffline(scratch_pcm) && mixer.RequestTheme(0),
          "Queue missing theme");
  AwaitTheme(mixer, Theme::kFailed);
  Require(mixer.Active() && mixer.Theme() == 2 && mixer.FramePosition() == 256,
          "Missing theme stopped current music");
  // 切菜单时先淡出试听，手动停止则可能发生在新主题已排队之后。两种顺序都得等尾音播完再检查。
  std::array<std::int16_t, 14700 * 2> fade{};
  for (bool pending : {false, true}) {
    Require(mixer.Preview(song.audio_path, song.preview_start,
                          song.preview_length) &&
                mixer.MixOffline(fade),
            "Begin preview before missing theme");
    if (pending) {
      Require(mixer.RequestTheme(0), "Request missing theme before stop");
      mixer.StopPreview(true);
    } else {
      mixer.StopPreview(false);
      Require(mixer.RequestTheme(0), "Request missing theme after stop");
    }
    AwaitTheme(mixer, Theme::kFailed);
    Require(mixer.MixOffline(fade) && mixer.Active() && mixer.Theme() == 2 &&
                mixer.FramePosition() == 14700,
            pending ? "Pending theme failure left menu silent"
                    : "Missing theme after preview left menu silent");
  }
  restore("selector_vox_lp.ogg");
  Require(mixer.RequestTheme(0), "Retry failed theme");
  AwaitTheme(mixer, Theme::kReady);
  Require(mixer.Active() && mixer.Theme() == 0 && mixer.FramePosition() == 0,
          "Restored theme failed to load");
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc < 2) {
    std::cerr << "usage: menu_audio_test ROM [--offline|--hits-only]\n";
    return 2;
  }
  const auto root = std::filesystem::path(argv[1]);
  TestHitChoices(root);
  if (argc > 2 && std::string_view(argv[2]) == "--hits-only")
    return 0;
  MenuAudio audio(root, true);
  auto check = [](bool ok, const std::string& what) {
    if (!ok)
      throw std::runtime_error(what);
  };
  auto mix = [&](size_t frames) {
    std::array<int16_t, 8192> pcm;
    int peak = 0;
    while (frames) {
      size_t n = std::min(frames, pcm.size() / 2);
      auto block = std::span(pcm).first(2 * n);
      check(audio.MixOffline(block), "Offline mix failed");
      for (auto sample : block)
        peak = std::max(peak, std::abs(int(sample)));
      frames -= n;
    }
    return peak;
  };
  check(audio.Ready(), "selector resources");
  const size_t begin[]{1411203, 62230, 1165412},
      end[]{2822823, 2764586, 2179704};
  for (int i = 0; i < 3; ++i) {
    check(audio.MenuBgm(i, false), "selector theme " + std::to_string(i));
    auto [a, b] = audio.LoopSeconds();
    check(size_t(std::llround(a * 44100)) == begin[i] &&
              size_t(std::llround(b * 44100)) == end[i],
          "selector loop tags");
    int peak = mix(end[i] + 177);
    check(peak > 16 && audio.FramePosition() == begin[i] + 177,
          "selector did not wrap on loop end");
    // 同页重复提交主题不能重新播放前奏，下一轮必须恰好在半开区间末尾回绕。
    check(audio.MenuBgm(i, true) && audio.FramePosition() == begin[i] + 177,
          "theme restart after selection");
    check(
        mix(end[i] - begin[i] - 177) > 16 && audio.FramePosition() == begin[i],
        "selector drift after second loop");
    std::cout << "theme " << i << " peak " << peak << " loop " << begin[i]
              << ".." << end[i] << '\n';
  }
  audio.SetVolumes(0, .7f, 1);
  mix(1024);
  check(mix(4096) == 0, "volume change did not mute BGM");
  audio.SetVolumes(.7f, .7f, 1);
  check(mix(44100) > 16, "volume change did not resume BGM");
  audio.Stop();
  for (auto name :
       {"se_ft_sys_select_01", "se_ft_main_enter_01", "se_ft_sys_enter_01",
        "se_ft_sys_cansel_01", "se_ft_music_selector_difficulty_change_01",
        "se_ft_music_selector_enter_01", "se_ft_music_selector_select_01",
        "se_ft_music_selector_set_change_01",
        "se_ft_music_selector_sortfilter_change_01", "sel_button"}) {
    audio.SetVolumes(1, 1, 1);
    check(audio.Operation(name), std::string("missing DIVA cue ") + name);
    int full = mix(44100);
    audio.Stop();
    audio.SetVolumes(1, .5f, 1);
    check(audio.Operation(name), std::string("missing cached cue ") + name);
    int half = mix(44100);
    audio.Stop();
    check(full > 16 && std::abs(full - 2 * half) <= 2,
          std::string("SE gain ") + name);
    std::cout << name << " peak " << full << '\n';
  }
  auto rom = Rom::Open(root);
  const Song* song = rom.Find(832);
  check(song && audio.MenuBgm(2, false), "PV832 setup");
  TestThemeQueue(root, *song);
  TestThemeRetry(root, *song);
  check(mix(44100) > 16, "theme cache");
  check(audio.Preview(song->audio_path, song->preview_start,
                      song->preview_length),
        "PV832 preview");
  auto [a, b] = audio.LoopSeconds();
  check(std::abs(a - 13.5) < .0001 && std::abs(b - 45.3) < .0001,
        "preview boundaries");
  check(mix(44100) > 16, "preview fade");
  auto peak = mix(size_t(std::llround((b - a) * 44100)) - 44100 + 99);
  check(peak > 16 && audio.FramePosition() == 595449,
        "preview failed to loop at 45.3 s");
  std::cout << "PV832 peak " << peak << " loop " << a << ".." << b << " cursor "
            << audio.FramePosition() << '\n';
  audio.StopPreview(true);
  check(audio.Theme() == 2 && audio.FramePosition() == 0 && mix(1) > 0,
        "outgoing track missing during fade");
  audio.Suspend();
  check(!audio.Active() && mix(4096) == 0 && audio.FramePosition() == 1,
        "suspend leaked sound");
  audio.Update();
  check(audio.Active() && mix(44100) > 16, "resume failed");
  audio.Stop();
  check(!audio.Active() && mix(4096) == 0, "menu sound leaked after stop");
  check(!audio.DeviceAdded() && !audio.DeviceRemoved(0),
        "silent mixer opened a device");
  using Status = MenuAudio::PreviewStatus;
  auto await = [&](Status status) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (audio.GetPreviewStatus() == Status::kLoading &&
           std::chrono::steady_clock::now() < end) {
      audio.Update();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(audio.GetPreviewStatus() == status,
          "unexpected preview status or timeout");
  };
  auto request = [&](const Song& item) {
    return audio.RequestPreview(item.audio_path, item.preview_start,
                                item.preview_length);
  };
  auto first = rom.Find(1);
  check(first && audio.MenuBgm(1, false), "asynchronous selector setup");
  audio.SetVolumes(.65f, .45f, .25f);
  mix(2048);
  for (int pv : {700, 701}) {
    const auto* tutorial = rom.Find(pv);
    check(tutorial && !request(*tutorial) &&
              audio.GetPreviewStatus() == Status::kIdle,
          "missing preview range");
  }
  check(request(*song) && audio.GetPreviewStatus() == Status::kLoading,
        "queue PV832");
  audio.StopPreview();
  audio.Update();
  check(audio.GetPreviewStatus() == Status::kIdle &&
            audio.FramePosition() == 2048,
        "cancel restarted menu theme");
  // 旧试听一旦交给解码线程，换主题也必须撤销它，不能在主线程 Update() 时再覆盖新主题。
  check(request(*first) && audio.MenuBgm(0, true),
        "theme switch during decode");
  check(audio.GetPreviewStatus() == Status::kIdle && audio.Theme() == 0,
        "pending preview survived theme switch");
  check(request(*song), "new preview after theme switch");
  await(Status::kPlaying);
  check(audio.FramePosition() == 595350 && mix(44100) > 16,
        "stale preview committed after theme switch");
  // 选择不恢复背景音乐时，淡出恰好占 1/3 秒。最后一个采样帧处理后混音器应进入空闲。
  audio.StopPreview(false);
  check(audio.GetPreviewStatus() == Status::kIdle && mix(14700 - 1) > 16 &&
            audio.Active(),
        "fade tail cut short");
  audio.Update();
  check(mix(1) == 0 && !audio.Active() && mix(1024) == 0,
        "preview fade leaked into next page");
  check(audio.MenuBgm(1, false), "theme did not resume after preview fade");
  for (int n = 0; n < 5; ++n) {
    check(request(*first) && request(*song), "rapid selection");
  }
  await(Status::kPlaying);
  check(audio.FramePosition() == 595350, "old preview was committed");
  mix(44100);
  check(request(*song) && audio.GetPreviewStatus() == Status::kPlaying &&
            audio.FramePosition() == 639450,
        "unchanged recording restarted on difficulty change");
  audio.StopPreview(false);
  check(audio.MenuBgm(0) && mix(1) > 16,
        "menu transition cut off fading preview");
  audio.SetVolumes(0, .45f, .25f);
  mix(882);
  check(mix(2048) == 0, "muted preview remained audible during crossfade");
  audio.SetVolumes(.65f, .45f, .25f);
  check(audio.RequestPreview(root / "missing-audition.ogg", 1, 5),
        "queue missing file");
  await(Status::kFailed);
  check(audio.Active() && audio.Theme() == 0,
        "failed preview interrupted menu theme");
  check(request(*first), "retry after missing file");
  await(Status::kPlaying);
  check(audio.FramePosition() ==
            size_t(std::llround(first->preview_start * 44100)),
        "wrong retry cursor");
  check(request(*song), "queue before launch");
  audio.Stop();
  audio.Suspend();
  check(!audio.Operation("sel_button") && !request(*song) && !audio.MenuBgm(2),
        "suspended mixer accepted work");
  audio.Update();
  check(audio.GetPreviewStatus() == Status::kIdle && !audio.Active() &&
            !audio.HasSignal() && mix(1024) == 0,
        "cancelled load resumed retired audio");
  check(audio.MenuBgm(2, false) && request(*song), "selector return");
  await(Status::kPlaying);
  audio.Suspend();
  audio.Update();
  check(!audio.Active() && audio.GetPreviewStatus() == Status::kIdle,
        "suspending an audition resumed an old song");
  check(audio.Theme() == 2 && audio.BgmVolume() == .65f &&
            audio.SeVolume() == .45f && audio.ButtonVolume() == .25f,
        "suspension lost menu preferences");
  check(audio.DeviceId() == 0, "offline regression opened an output");
  audio.SetVolumes(0, 1, 0);
  check(audio.Operation("sel_button") && mix(44100) > 16,
        "gameplay volume muted a menu operation");
  audio.Stop();
  check(request(*first), "queue on exit");
  // 退出离线用例时仍有在途任务，析构必须先撤销未提交的解码，再回收线程。
  std::cout
      << "Async preview replacement, reuse, cancel, recovery and mixer volumes passed\n";
  if (argc > 2 && std::string_view(argv[2]) == "--offline")
    return 0;
  audio.Stop();
  {
    test::DummyAudio dummy;
    const auto outputs = AudioOutputNames();
    check(!outputs.empty() && !outputs.front().empty(),
          "missing named dummy playback device");
    MenuAudio live(root, false);
    check(!live.DeviceAdded(), "new output stole device from inactive menu");
    check(live.MenuBgm(0, false) && live.DeviceId(), "default menu output");
    const auto original = live.DeviceId();
    check(!live.DeviceRemoved(original + 1) && live.DeviceId() == original,
          "unrelated disconnect changed menu");
    check(live.Preview(song->audio_path, 13.5, 31.8),
          "preview before disconnect");
    const auto wait_for_audio = [&](std::size_t frame) {
      const auto start = SDL_GetTicksNS();
      while (live.FramePosition() <= frame &&
             SDL_GetTicksNS() - start < SDL_SECONDS_TO_NS(2))
        SDL_Delay(5);
      check(live.FramePosition() > frame, "menu device did not advance");
    };
    wait_for_audio(595350);
    const auto before = live.FramePosition();
    check(!live.ChangeOutput("missing-test-audio-device") &&
              live.DeviceId() == original && live.FramePosition() >= before,
          "missing output interrupted the live preview");
    check(live.ChangeOutput(outputs.front()) && live.DeviceId() &&
              live.FramePosition() >= before,
          "named output reset the live preview");
    wait_for_audio(live.FramePosition());
    const auto id = live.DeviceId();
    check(live.DeviceRemoved(id) && !live.DeviceId(),
          "disconnect did not release menu output");
    auto stopped = live.FramePosition();
    SDL_Delay(50);
    check(live.FramePosition() == stopped && !live.DeviceRemoved(id),
          "lost preview cursor on disconnect");
    check(live.DeviceAdded() && live.DeviceId() && !live.DeviceAdded(),
          "menu did not reconnect once");
    wait_for_audio(stopped);
    check(live.ChangeOutput("") && live.DeviceId(),
          "could not restore default playback device");
    wait_for_audio(live.FramePosition());
    live.Suspend();
    check(!live.DeviceAdded() && !live.DeviceId(),
          "suspended menu stole output");
  }
  std::cout << "Menu mixer, preview, output switching and reconnect passed\n";
} catch (const std::exception& e) {
  std::cerr << "Menu audio test failed: " << e.what() << '\n';
  return 1;
}
