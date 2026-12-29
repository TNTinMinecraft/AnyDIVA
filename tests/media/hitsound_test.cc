#include "media/hitsound.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using anydiva::HitSound;
using Pcm = std::vector<std::int16_t>;
constexpr int kRate = anydiva::hit_internal::kSampleRate;

// 保留 Release 构建下的失效检查，只报告阶段，不导出声音。
void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 通过与 SDL 相同的回调推进指定数量的立体声帧。所有样本只在内存中比较。
Pcm Mix(HitSound& sound, std::size_t frames) {
  Pcm out(2 * frames);
  Check(sound.MixOffline(out), "Offline mixer not available");
  return out;
}

// 检查真实信号，避免仅凭取整产生的低位噪声通过测试。
int Peak(const Pcm& samples) {
  int peak = 0;
  for (int value : samples)
    peak = std::max(peak, std::abs(value));
  return peak;
}

// 原始增长音长 66150 帧，循环和 1200 ms 释放时间只写在属性表。
// 重复提交相同界面状态时不应重播开头，也不能重新启动释放计时。
void Gauge(HitSound& sound) {
  sound.SetVolume(0);
  sound.PrepareRank(false, false);
  Check(Peak(Mix(sound, 256)) == 0, "Rank preparation started playback");
  sound.UpdateRank(true, -1);
  const auto full = Mix(sound, kRate);
  Check(Peak(full) > 8, "Muted hit volume suppressed gauge");
  sound.PrepareRank(false, false, .5f, 0);
  sound.UpdateRank(true, -1);
  auto half = Mix(sound, kRate / 2);
  sound.UpdateRank(true, -1);
  const auto rest = Mix(sound, kRate / 2);
  half.insert(half.end(), rest.begin(), rest.end());
  for (std::size_t i = 0; i < full.size(); ++i)
    Check(std::abs(2 * half[i] - full[i]) <= 1, "Gauge gain or cursor changed");
  Mix(sound, kRate);
  Check(Peak(Mix(sound, kRate / 4)) > 8, "Missing property loop");
  sound.UpdateRank(false, -1);
  Check(Peak(Mix(sound, kRate / 2)) > 8, "Gauge stopped without release");
  sound.UpdateRank(false, -1);
  Mix(sound, kRate * 7 / 10);
  Check(Peak(Mix(sound, kRate / 4)) == 0, "Gauge release did not end");
  sound.UpdateRank(true, -1);
  Check(Mix(sound, kRate) == half, "New gauge band did not start at zero");
  sound.UpdateRank(false, 0);
  Mix(sound, kRate * 6 / 5);
  Check(Peak(Mix(sound, kRate)) == 0, "Jingle on a non-leveling award");
}

// 两次短计数之间只停顿四分之一秒。验证第二次停止不会截断第一段尾音。
void OverlappingTails(HitSound& sound) {
  const auto tails = [&](bool first, bool second) {
    sound.PrepareRank(false, false);
    sound.UpdateRank(first, -1);
    Mix(sound, kRate / 10);
    sound.UpdateRank(false, -1);
    Mix(sound, kRate / 4);
    sound.UpdateRank(second, 0);
    Mix(sound, kRate / 10);
    sound.UpdateRank(false, 6);
    return Mix(sound, kRate / 4);
  };
  const auto a = tails(true, false);
  const auto b = tails(false, true);
  const auto both = tails(true, true);
  Check(Peak(a) > 8 && Peak(b) > 8, "Missing individual release");
  for (std::size_t i = 0; i < both.size(); ++i)
    Check(both[i] == a[i] + b[i], "Overlapping gauge releases cut off");
}

// 用两个独立音量隔离升级提示和两种音乐。故意跳过特效首帧，模拟低刷新率。
void LevelUp(HitSound& sound) {
  sound.PrepareRank(true, false, 1, 0);
  sound.UpdateRank(false, 3.5f);
  Check(Peak(Mix(sound, kRate)) > 8, "Missing level-up light cue");
  Mix(sound, kRate);
  sound.UpdateRank(false, 120);
  Check(Peak(Mix(sound, kRate)) == 0, "Repeated light or unmuted music");
  for (bool maxed : {false, true}) {
    sound.PrepareRank(true, maxed, 0, 1);
    sound.UpdateRank(true, -1);
    Check(Peak(Mix(sound, kRate)) == 0, "SFX volume ignored");
    sound.UpdateRank(false, 0);
    Check(Peak(Mix(sound, kRate)) > 8, "Missing rank jingle");
    Mix(sound, 3 * kRate);
    sound.UpdateRank(false, 240);
    // 普通音乐 3.875 秒，满级音乐 7.285 秒。两者都只播一次。
    Check((Peak(Mix(sound, kRate)) > 8) == maxed,
          "Wrong rank jingle or restart");
    Mix(sound, 3 * kRate);
    Check(Peak(Mix(sound, kRate)) == 0, "Rank jingle looped");
  }
}

// 取消仅清声部，下一局必须重新准备。设备和菜单音量均不参与离线验证。
void Cancellation(HitSound& sound) {
  sound.SetVolume(1);
  sound.PrepareRank(true, true);
  sound.UpdateRank(true, 12);
  sound.Tap();
  sound.ResetRank();
  const auto hit = Mix(sound, kRate);
  sound.Stop();
  sound.Tap();
  Check(Peak(hit) > 8 && Mix(sound, kRate) == hit, "Reset damaged button cue");
  sound.PrepareRank(true, true);
  sound.UpdateRank(true, 0);
  sound.Stop();
  sound.UpdateRank(true, 80);
  Check(Peak(Mix(sound, kRate)) == 0, "Stop left a result voice playing");
  sound.PrepareRank(true, false, -1, std::numeric_limits<float>::quiet_NaN());
  sound.UpdateRank(true, 1);
  Check(Peak(Mix(sound, kRate)) == 0, "Invalid volume reached the mixer");
}
}  // namespace

// 参数为已展开 ROM 根目录。所有实例都禁止打开音频设备。
int main(int argc, char** argv) try {
  Check(argc == 2, "usage: hitsound_test ROM");
  const std::filesystem::path root(argv[1]);
  HitSound sound(root, 0, {}, {}, true);
  Gauge(sound);
  OverlappingTails(sound);
  LevelUp(sound);
  Cancellation(sound);
  HitSound missing(root / "missing-rank-test", 0, {}, {}, true);
  missing.PrepareRank(true, true);
  missing.UpdateRank(true, 0);
  Check(Peak(Mix(missing, kRate)) == 0, "Missing files generated audio");
  std::cout << "Offline rank audio tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
