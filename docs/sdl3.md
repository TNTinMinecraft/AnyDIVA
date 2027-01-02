# SDL3 迁移与验证

[开发环境与依赖](development.md) · [桌面命令](cross-platform.md) · [Android 构建](android-rom.md) · [待测清单](../TODO.md)

四个平台共用 [SDL 3.4.22 归档和校验值](../cmake/Dependencies.cmake)。建议保留 SDL2 构建目录，另建目录配置 SDL3。旧版偏好可以直接读取。对照测试请指定独立的 `--data-dir`，保留原有成绩和设置。

| 环境 | 本轮验证 | 仍需验证 |
| --- | --- | --- |
| Windows UCRT64 | 完整 CTest 171/171，无窗口核心 69/69，独立头文件 201/201 | 实体手柄和音频设备热插拔 |
| Android ARM64 | 原生库、Java 与 Kotlin 编译、JNI、调试 APK 静态检查 | 完整 Gradle 构建和手机操作 |
| macOS | 窗口属性和 Metal 路径源码复核，准备了无需 CPK 的两项测试 | Mac 编译、Metal、Retina、CoreAudio |
| Ubuntu 24.04 / WSL2 | 无 ROM 单测 76/76，独立窗口测试 1/1，播放节拍连续 12/12 | 实体 GPU、声卡和手柄 |

## 一、Windows 与图形接口

ImGui 改用 SDL3 平台后端。窗口、鼠标与触摸布局使用逻辑坐标，bgfx 交换链使用实际像素大小。切换全屏后同步查询窗口状态。桌面手柄按实例 ID 管理，偏好文件沿用原键码和按钮编号。

在 Windows UCRT64 Release 下验证了以下路径。

- D3D11、D3D12 在 2560×1440 全屏和恢复窗口后，合成点击均命中预期位置。D3D11 另用原包菜单验证 2× 窗口和全屏点击。
- D3D11、D3D12、Vulkan、OpenGL 4.3 依次模拟 1×、2×、1×，检查逐像素裁剪读回。该项验证逻辑坐标与像素的换算，物理 Retina 跨屏仍需 Mac。
- `--check-controls`、`--check-live`、`--check-reload`、`--check-flow` 和 PV600 的 `--check-branch` 通过。控制器测试使用虚拟手柄。
- D3D11 实际渲染了 PV832 练习模式、PV429 视频第 10 秒和 PV268 在 35.6333 秒、35.65 秒两个切换点的画面。节奏判定另由自动化测试覆盖。

播放节拍使用纳秒期限，迟到后从实际唤醒时刻起算下一拍，避免给角色物理补算短帧。常规路径先用 `SDL_DelayNS` 长等待，再用 `SDL_DelayPrecise` 等至期限。macOS 保留系统定时事件和最后 300 微秒的让步等待。输入事件始终使用 SDL3 自身的纳秒时间戳。

## 二、歌曲与音频时钟

普通歌曲向 SDL3 AudioStream 提交持续有效的 PCM 引用。定位时清空队列，分支切换时更新引用。分轨、菜单试听和打击音按流请求的输入字节补给。播放位置以源采样帧计，平滑窗口按输出设备的实际采样率和块长计算。暂停、回跳、负时间倒计时、末块补零、分支替换、设备移除和节奏判定都有回归覆盖。

### 用同一首歌复测

先用迁移前的提交 `c375a1e` 构建并保存 SDL2 探针，再用新树构建同名目标。示例在 Windows PowerShell 中执行，两个可执行文件都使用同一输出设备和同一段至少 5 秒的双声道 OGG。运行时避免并发的播放或构建任务。

```powershell
cmake --build build-sdl3 --target audio_clock_probe
$song = 'D:/audio/test.ogg'
foreach ($hz in 60, 120) {
    foreach ($round in 1..3) {
        $env:SDL_AUDIODRIVER = 'wasapi'
        & ./build-sdl2/audio_clock_probe.exe $song "old-$hz-$round.csv" $hz ($hz * 5)
        $env:SDL_AUDIO_DRIVER = 'wasapi'
        & ./build-sdl3/audio_clock_probe.exe $song "new-$hz-$round.csv" $hz ($hz * 5)
    }
    $old = 1..3 | ForEach-Object { "old-$hz-$_.csv" }
    $new = 1..3 | ForEach-Object { "new-$hz-$_.csv" }
    python -B tests/media/compare_audio_clock.py --hz $hz --before @old --after @new
}
```

### 本机 WASAPI 结果

同一份 PV001 音轨，源采样率 44.1 kHz，静音，每轮交替运行两版。SDL2 请求 512 帧，SDL3 报告实际输出为 44.1 kHz、每块 441 帧，即 10 ms。两版共 5,400 个样本，未出现时钟倒退。[比较脚本](../tests/media/compare_audio_clock.py)按采样频率分别合并三轮，计算绝对误差的第 95 百分位，单位为毫秒。

| 频率 | 版本 | 每版样本 | 播放器与出队 | 播放器与墙钟 | 实际与计划采样时刻 |
| --- | --- | ---: | ---: | ---: | ---: |
| 60 Hz | SDL2 | 900 | 7.9199 | 5.0926 | 12.9637 |
| 60 Hz | SDL3 | 900 | 3.3209 | 3.5325 | 0.0055 |
| 120 Hz | SDL2 | 1,800 | 8.1578 | 5.2543 | 13.2744 |
| 120 Hz | SDL3 | 1,800 | 4.8713 | 4.2786 | 0.0048 |

两版的探针等待方式也有变化，因此结果反映整个迁移的效果。播放器减墙钟的中位数在 60 Hz 下从 −0.57 ms 变为 −3.44 ms，在 120 Hz 下从 −1.26 ms 变为 −3.67 ms。仍有固定偏移。这些观测只能说明软件出队与采样的关系，无法推断扬声器、屏幕或按键的端到端延迟。

用 `--trace-sync --mute` 可静音运行[整曲同步测试](cross-platform.md#整曲音画同步)。CSV 中 `source_rate_hz` 为音源频率，`rate_hz` 和 `buffer_frames` 为设备输出参数。普通播放单独加 `--mute` 时仍跳过设备。

Windows 用 D3D11、1280×720 窗口和 WASAPI 播放 PV255。203 秒自然结束，记录 11,105 帧，无重复采样，最后一次提交时设备已出队到 203.000 秒。画面采样时间与当时出队位置的绝对差 P95 为 4.36 ms，首尾各 5 秒的偏差中位数相差 −0.30 ms。改用提交时的出队位置对照，绝对差 P95 为 10.36 ms。该轮未测显示器的实际呈现时刻。

## 三、Android

Gradle 从同一 SDL3 归档生成 SDLActivity、配套 Java 文件和许可声明。原生端通过 SDL 窗口属性取得并持有 ANativeWindow，退出渲染器后释放，已移除 `sdl_surface.c`。进入后台会结束当前演出，恢复前台后回到菜单。

已用 NDK r28c、API 26 交叉编译 ARM64 播放器和 9 个测试程序，核对 VP9 依赖、12 份 SDL Java 源文件、Kotlin 宿主及 67 个 JNI 接口。另用 SDK 工具单独组装调试 APK，核验 DEX、签名及 16 KB 对齐。完整 Gradle 打包和真机运行仍待验证。

真机复测时依次检查横屏与系统栏、双指同时按住和取消、双摇杆斜推、振动开关、3D 舞台、VP9 视频和节奏判定。在菜单、加载和播放中分别反复切到后台再返回，核对目录授权、已选曲目、音频停止和新画面恢复。

## 四、其他桌面平台

- **macOS** 已迁移 Cocoa 窗口到 SDL3 属性接口，保留 bgfx Metal 呈现回调。先在完整桌面构建运行 `ctest --test-dir build-macos-desktop -L retina --output-on-failure`，这两项窗口检查无需游戏资源。再在真机核对跨屏倍率、刘海屏全屏点击、CoreAudio、整曲同步和恢复窗口。
- **Linux** 在 Ubuntu 24.04 的 WSL2 环境下验证了 X11（Xvfb）和 Wayland（WSLg）上的 OpenGL 与 Vulkan 软件驱动。此环境中 SDL 使用的原始单调时钟在系统经过 500 ms 时前进约 545 ms。Linux 桌面端的[播放节拍和探针](../src/platform/playback_ticks.h)因此统一跟随音频使用的 `steady_clock`，提前唤醒时重新检查期限。原有时间下限保持不变。
- **Linux 音频** 使用 48 kHz 的 PulseAudio 空输出，设备块长为 8 ms。预热后 60 Hz 与 144 Hz 的 528 个样本都保持单调，与出队位置最大绝对差分别为 7.03 ms 和 1.59 ms。冷启动时空输出约 1.9 秒没有消费数据，播放器也等待出队。该环境缺少物理输出。
- **外设与设置** 虚拟手柄插拔、按键映射、震动请求和旧版偏好读写已覆盖。真实手柄、独立显卡、耳机及默认输出设备切换仍需实机复测。系统若未通知输出变更，缓存的音频块长可能要到下一次设备事件才更新。
