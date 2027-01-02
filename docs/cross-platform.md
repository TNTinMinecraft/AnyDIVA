# 跨平台适配路线

桌面启动探针和无窗口核心可以分别验证。完整桌面构建再接入音视频、输入和渲染。Android APK 复用桌面的菜单、播放器、OGG 解码和 bgfx 渲染管线。各入口共用 [CMake 依赖清单](../cmake/Dependencies.cmake)，支持[离线归档](development.md#依赖管理)。以下命令在项目根目录运行，使用 CMake 3.24 以上、Ninja 和 C++20 工具链。

## 桌面启动探针

[SDL3 迁移记录](sdl3.md)列出本轮各平台的实际检查、音频基线以及需要真机复测的项目。

`ANYDIVA_DESKTOP_PROBE_ONLY=ON` 只构建 SDL3、bgfx 及其依赖和窗口适配代码。运行时需要真实桌面会话，无需 ROM、KKdLib、libvpx、zlib 或 ImGui。

```sh
cmake -S . -B build-probe -G Ninja -DCMAKE_BUILD_TYPE=Release -DANYDIVA_DESKTOP_PROBE_ONLY=ON
cmake --build build-probe --parallel 4
ctest --test-dir build-probe -L desktop --output-on-failure -V
```

探针与播放器共用 [窗口适配代码](../src/platform/native_window.cc)。它输出 SDL 视频驱动和实际使用的 bgfx 后端，清屏并提交三帧，然后依次关闭图形设备、窗口和 SDL。自动模式回落到 Noop 会报错。`--backend noop` 只验证窗口初始化和提交路径。Wayland 图形探针会短暂显示窗口，以便合成器处理帧回调。

在已启用测试的完整桌面构建中，也可以执行 `cmake --build build --target desktop_probe`。以下命令用于在 Linux 桌面分别指定运行时驱动。

```sh
SDL_VIDEO_DRIVER=x11 ./build-probe/desktop_probe --backend opengl
SDL_VIDEO_DRIVER=wayland ./build-probe/desktop_probe --backend vulkan
```

### Linux 系统依赖

- 当前 bgfx.cmake 链接 X11 和 OpenGL，Vulkan 后端还包含 XCB 头文件。即使选择 Wayland，也需要这些开发包。
- `ANYDIVA_NATIVE_BACKENDS=auto|x11|wayland` 控制 SDL3 编译的窗口驱动。X11 需要 Xext。Wayland 需要 pkg-config、wayland-scanner、wayland-client、wayland-egl、wayland-cursor、EGL 和 xkbcommon。
- Xcursor、XInput、Xfixes、Xrandr、XScreenSaver 和 XTest 等扩展按已安装的开发包启用。建议安装完整的 [SDL3 Linux 构建依赖](https://wiki.libsdl.org/SDL3/README-linux#build-dependencies)，尤其在测试多显示器与手柄时。PipeWire 开发包需要 0.3.44 或更高版本。
- [NativeBackends.cmake](../cmake/NativeBackends.cmake) 同时探测 ALSA、PipeWire、PulseAudio 和 JACK。`ANYDIVA_REQUIRE_NATIVE_BACKENDS=OFF` 只放宽配置前的检查，链接与运行仍需要对应系统库。

macOS 探针使用 SDL Cocoa 窗口，可用 `./build-probe/desktop_probe --backend metal` 指定 Metal。

## 无窗口核心

```sh
cmake -S . -B build-core -G Ninja -DCMAKE_BUILD_TYPE=Release -DANYDIVA_DESKTOP=OFF
cmake --build build-core --parallel 4
ctest --test-dir build-core -L unit --output-on-failure
```

核心使用目标系统的 zlib 和线程库，可通过 `ZLIB_ROOT` 指定 zlib 安装前缀。Windows 和 Ubuntu 均已验证原始 CPK 与解包 ROM。

### 数据目录和平台接口

安装目录用于定位程序和解析配置中的相对资源路径。`--data-dir PATH` 指定偏好、成绩、自绘图案、日志与默认 `checks/` 的位置，优先于宿主传给 `Launch::Parse` 的第三个参数。命令行相对路径从当前工作目录计算，宿主传入的路径必须是绝对路径。`--output` 只覆盖报告目录。

| 目标 | 没有指定数据目录时的行为 | 桌面目录选择 |
| --- | --- | --- |
| Windows、Linux | 沿用程序所在目录 | Windows 桌面保留原生对话框，Linux 使用 `--rom` 或 `--cpk` |
| macOS | `~/Library/Application Support/AnyDIVA` | 桌面构建在主线程调用 AppKit 的 `NSOpenPanel` |
| Android | 需要宿主传入应用私有目录，例如 `filesDir` 对应的绝对路径 | 通过系统目录授权读取 CPK |

无窗口构建不链接目录选择器的桌面框架。调用 `--choose-rom` 会提示显式指定路径。独立的数据目录不能放在实际挂载的 ROM 内。启动时先读取配置，确认挂载根并通过校验后才允许向独立目录写日志。切换目录不会自动复制旧存档。

- [原子保存](../src/platform/atomic_file.cc)在目标同目录独占创建临时文件，写入、同步并关闭后再替换。偏好保存时检查旧版本，成绩通过固定 `.tmp` 保护读改写，图案在提交成功后才更新版本。
- [资源路径检查](../src/platform/resource_path.cc)区分正常、缺失、重定向和访问失败。资源层逐级检查链接，Windows 上额外识别目录联接点。
- [计时与内存](../src/platform/runtime.cc)保留 60 Hz 播放上限。macOS 用 kqueue 的一次性定时事件减少唤醒合并，Windows 用可等待计时器。创建或等待失败时回退到标准库。macOS 从 Mach 读取常驻内存，Linux 和 Android 读取 `/proc/self/statm` 并按实际页大小换算。
- Windows 使用的命令行、控制台、可执行文件定位、高精度等待、内存统计、目录选择和重解析点查询集中在 [src/platform](../src/platform/)。其他平台不会编译 Windows 专用代码或链接这些系统库。

`platform_unit` 覆盖 Unicode 文件名、写锁竞争、提交失败的清理和重试。`startup_unit` 检查解包子目录和写入边界。桌面构建还可用 `data_directory_unit` 从临时副本运行 `--probe`，核对同一配置在不同工作目录下的路径解析与输出位置。

### 原始 CPK 读取

[CPK 读取器](../deps/cpk/mml_cpk.cc)和两项实盘校验已移除 Windows CNG 依赖。[CpkCrypto.cmake](../cmake/CpkCrypto.cmake) 把 Mbed TLS 的读取组件和 SHA-256 静态编入 `diva_archive`。核心与桌面构建都使用同一份[配置](../deps/cpk/mbedtls_config.h)。离线镜像需包含 `mbedtls.tar.bz2`，可用 `cmake -DANYDIVA_DESKTOP=OFF -P cmake/Dependencies.cmake` 补齐并校验。

读取器按包保存上下文和工作区，同包的多个游标共享只读页，各自定位。每页 256 KiB，末页只返回有效内容，文件须在挂载期间保持不变。各平台按目录编码处理 ASCII、UTF-8 和 CP932 成员名。

以下前两行仅构建和执行合成用例。实盘成员和路由工具需完整游戏目录及已有参考清单，每次使用新报告路径。清单和游戏文件均不随源码分发。

```sh
cmake --build build-core --target cpk_index_test cpk_source_test
ctest --test-dir build-core -R '^cpk_(index|source)_unit$' --output-on-failure

cmake --build build-core --target cpk_stream_probe cpk_routing_probe
game="/path/to/game"
ref="/path/to/divamegamix"
./build-core/cpk_stream_probe "$game" "$ref/cpk/data/entries.csv" members-new.csv
./build-core/cpk_routing_probe "$game" "$ref/loading/data/inventory.csv" "$ref/cpk/paths/routing.csv" routing-new.csv
```

成员校验覆盖长度、摘要、随机定位、并发和游标跨索引生命周期的续读。路由校验关闭模组，比对九种语言与两种 DLC 状态下的资源来源及加载顺序。输入支持带或不带 BOM 的 UTF-8、LF 和 CRLF。输出 CSV 固定使用 CRLF，以便直接比对历史报告。

没有参考清单时，也可用以下入口核对本机四包的曲库、标题、菜单图集和语言选择。这里使用与项目测试基准相同的游戏版本，模组默认关闭。

```sh
cmake --build build-core --target cpk_language_probe
./build-core/cpk_language_probe "$game" language-new.csv
```

### CP932 成员名

[索引解析](../src/resources/cpk_index.cc)在拆分路径前按表头声明的编码解码。UTF-8 按码点严格验证，旧式目录使用[内置 CP932 转码](../src/resources/cp932.cc)。例如 `83 5C` 表示「ソ」，只有独立出现的 `5C` 才是目录分隔符。转码后仍拒绝路径越界、非法文件名和重名成员。

映射来自 Unicode 发布的 [CP932.TXT 2.01](https://www.unicode.org/Public/MAPPINGS/VENDORS/MICSFT/WINDOWS/CP932.TXT)，许可见 [Unicode.txt](../licenses/cpk/Unicode.txt)。用户定义区 `F040..F9FC` 映射到 `U+E000..U+E757`。单字节 `80` 沿用既有读取器的 `U+0080`，拒绝 `A0` 和 `FD..FF`。遇到截断、未分配或非法组合直接报错。

[生成脚本](../cmake/GenerateCp932.cmake)固定输入文件的 SHA-256。日常构建使用随源码保存的 22,560 字节双字节查找表，无需下载、主机 Python、系统代码页或 iconv。只有更新映射时才需重新生成。以下命令用本地原表在离线环境复现并核对结果。

```sh
cmake -DANYDIVA_OFFLINE=ON -DCP932_SOURCE=/path/to/CP932.TXT -DCP932_OUTPUT=build-core/cp932-check.inc -P cmake/GenerateCp932.cmake
cmake -E compare_files build-core/cp932-check.inc deps/cpk/cp932_table.inc
```

本机四包的目录均为 ASCII。非 ASCII 覆盖来自 `cpk_index_unit` 的合成目录及独立映射基准。测试覆盖全部 256 个单字节和 60 × 256 个候选双字节输入，校验接受的 192 个单字节、9,604 个双字节和其余输入的拒绝结果。

### DSC 审计

[审计入口](../src/debug/audit.cc)使用与 CPK 校验工具相同的 [SHA-256 实现](../src/platform/sha256.cc)。读取一次脚本后，同时对原始字节和解码事件的紧凑 JSON 计算摘要。生成的 `audit-dsc.csv` 包含 `sha256` 与 `events_sha256` 两列。所有平台均校验这两列及命令计数。

```sh
cmake --build build-core --target dsc_audit_test
ctest --test-dir build-core -R '^dsc_audit_unit$' --output-on-failure
./build-core/bin/dsc_audit_test /path/to/rom audit-rom-new
./build-core/bin/dsc_audit_test /path/to/game audit-cpk-new
```

无参测试使用合成脚本，检查无参考、完全匹配、单独的文件摘要错误和事件摘要错误。实盘模式关闭模组，要求输出目录尚不存在。程序从 ROM 根的上两级目录查找 `divamegamix/dsc/data/scripts.csv`。有参考时只有计数和两项摘要都匹配才标记 `match`。无参考时仍生成两项摘要并标记 `unavailable`，可按文件名对照解包 ROM 报告。

### KKdLib 的只读入口

- [KkdLib.cmake](../cmake/KkdLib.cmake)从校验过的固定版本提取目录和单成员读取代码，生成到构建树的 `_deps/kkdlib-build/reader/`。不编译上游文件流、路径枚举、写包和 MSVC 内存流。依赖升级时需要审阅匹配点，匹配失败会中止配置。
- [归档适配器](../src/resources/kkd_reader.cc)借用 `AssetInput`，同一个流可以读取磁盘和虚拟路径。每次请求独占文件游标，先校验目录、所选成员的范围和大小，再按需解压。名称只折叠 ASCII 大小写，重名时采用首个匹配项。16 字节索引布局仍走 [OsageArchive](../src/physics/osage_archive.h)。大型物理参数包沿用独立索引和按需访问。
- GCC x86-64 只为单个上游文件启用 `-maes`，运行时检测 CPU。Apple、Android 和其他架构使用上游通用实现。可在 x86-64 上加 `-DANYDIVA_KKD_SCALAR=ON` 验证该路径。
- [标准库检查](../cmake/StandardLibrary.cmake)在目标工具链编译并链接小程序。缺浮点 `std::from_chars` 时由 fast_float 兼容。需要时检查并启用 libc++ 的 `-fexperimental-library`，保留 `std::jthread` 和停止令牌。

只测归档可运行下列命令。最后一行需要真实解包 ROM。单测自己生成临时文件，覆盖 Unicode 文件名、挂载目录、按序枚举、独立成员、短读和 gzip 错误。

```sh
cmake --build build-core --target archive_test
ctest --test-dir build-core -R '^archive_unit$' --output-on-failure
./build-core/bin/archive_test /path/to/rom
```

## macOS 核心

使用 Xcode 命令行工具、macOS SDK 和本机架构的 Ninja 运行 [macos-core 预设](../CMakePresets.json)。默认使用当前 Mac 的原生架构。用独立目录分别验证 Apple Silicon 与 Intel。

```sh
cmake --preset macos-core
cmake --build --preset macos-core --parallel 4
ctest --preset macos-core
```

可执行文件位置通过 dyld 获取并解析符号链接。CTest 使用构建目录内的真实临时路径，避免 `/var` 等系统链接干扰资源检查。`macos-core` 不编译 AppKit。桌面测试另用含中文和空格的临时 `HOME` 核对 Application Support 下的默认偏好和报告目录。

## macOS 桌面与 Metal

按[首页的 macOS 构建步骤](../README.md#macos)安装依赖并运行 `macos-desktop` 预设。SDL3 的 Objective-C 源码和 AppKit 的 Objective-C++ 选择器分开编译。自动查找 libvpx 时，优先选用同目录下的 `libvpx.a`。显式指定的 `ANYDIVA_VPX_LIBRARY` 仍然优先。

Ninja 构建生成 `build-macos-desktop/bin/AnyDIVA.app`，用本机临时签名覆盖整个应用包。安装后可用以下命令检查签名和动态依赖。本机签名不包含 Developer ID 和公证。

```sh
codesign --verify --strict --verbose=2 out/macos/AnyDIVA.app
otool -L out/macos/AnyDIVA.app/Contents/MacOS/AnyDIVA
```

交互窗口的 SDL 鼠标和窗口设置使用逻辑坐标。交换链、视口和裁剪使用实际像素，每帧重新检查尺寸。隐藏窗口离线抽帧时，`--resolution` 直接指定输出像素。用以下命令查看当前 Cocoa 窗口尺寸、实际像素和渲染后端。

```sh
cmake --build build-macos-desktop --target desktop_probe
./build-macos-desktop/desktop_probe --backend metal
./build-macos-desktop/desktop_probe --backend metal --simulate-retina
./build-macos-desktop/desktop_probe --backend metal --check-fullscreen
```

启用测试的完整 macOS 桌面构建也可直接运行 `ctest --test-dir build-macos-desktop -L retina --output-on-failure`。这两项检查可以在没有游戏资源的图形会话中运行。

普通探针报告当前系统倍率。`--simulate-retina` 在同一逻辑窗口内依次切换 1×、2× 和 1× 的真实 Metal 交换链，逐像素检查裁剪区域。在完整桌面构建中还核验 ImGui 的逻辑鼠标命中与绘制命令。模拟不修改显示器设置，无法覆盖 Cocoa 在物理屏幕间移动窗口时的通知。播放器首次遇到高密度窗口时提高字形栅格化密度，保持逻辑字号不变。

`--check-fullscreen` 在完整桌面构建下切换到桌面全屏再退回窗口。它先给 ImGui 一个偏移的旧位置，然后合成上、中、下三个位置的 SDL 按下与松开事件，核对窗口内位置和菜单设计坐标。游戏、视频、暂停和结算图层使用同一个居中 16∶9 画幅，按键坐标取自点击事件。SDL3 在 Cocoa 全屏时返回实际窗口原点，ImGui 按该原点计算悬停位置。

### 使用本机 CPK 回归

`ctest --preset macos-desktop` 只运行单测。完整四包安装可另外启用十四项检查，需要可用的 macOS 图形会话。将 `game` 改为含 `diva_main.cpk` 的目录。

```sh
game="/path/to/game"
cmake --preset macos-desktop -DANYDIVA_CPK="$game"
cmake --build --preset macos-desktop --parallel 4
ctest --test-dir build-macos-desktop -L '^metal$' --output-on-failure
```

这些检查强制使用 Metal，开启 `MTL_DEBUG_LAYER=1`，静音并关闭模组。各用例在 `build-macos-desktop/metal-tests/` 下使用独立数据目录。用 `cmake --preset macos-desktop -DANYDIVA_CPK=` 清除构建缓存中的路径。

- `metal_reload` 和 `metal_flow` 覆盖语言及 DLC 重载、选曲和演出流程。
- `metal_controls`、`metal_branch` 和 `metal_live` 检查输入映射、练习重试、演出分支和实时换装。鼠标检查按当前字体计算播放栏按钮位置。
- `metal_scale` 覆盖窗口倍率变化、像素回读、16∶10 和超宽屏点击。`metal_fullscreen` 覆盖桌面全屏和恢复窗口后的点击。`metal_live_retina` 使用 1280×720 逻辑窗口和 2560×1440 像素重新执行实时换装检查。
- `metal_fullscreen_menu` 与 `metal_fullscreen_menu_retina` 从实际提交的 ROM 图块计算点击位置，在全屏和恢复窗口时分别验证主菜单焦点、选曲页、画风切换与返回。检查使用 GPU 的 AET 图块，不支持 `--cpu-aet`。
- `metal_particles`、`metal_water`、`metal_video` 和 `metal_ft` 覆盖粒子、水花、影片和 FT 画风的 4× MSAA。PV247 的 74.5 秒样本专门检查非叶片粒子绘制时的环境贴图绑定。

### 静音验证 CoreAudio

已启用测试的桌面构建可单独编译时钟探针。准备一段至少 5 秒的双声道 Vorbis 静音文件。探针以零音量使用实际输出设备，CSV 记录墙钟、SDL 出队位置和播放器时间。该测试不测量扬声器延迟。

```sh
cmake --build build-macos-desktop --target audio_clock_probe
SDL_AUDIO_DRIVER=coreaudio ./build-macos-desktop/audio_clock_probe \
  /path/to/silence.ogg build-macos-desktop/clock.csv 60 240
```

### 整曲音画同步

`--trace-sync` 从曲首连续运行到 MV 自然结束。它解码本机音轨并按演出音量播放，保留原始采样率和播放时钟。加 `--mute` 时以零音量向实际设备排队。普通播放单独使用 `--mute` 会跳过设备。整曲诊断不写玩家偏好和成绩，按 Esc 中止。失去音频设备、暂停或窗口无法绘制时会报错。测试期间请让窗口保持可见，以便系统报告实际呈现时间。

`macos-desktop` 预设启用 `ANYDIVA_METAL_PRESENT`。它在构建目录中生成带呈现回调的 bgfx Metal 源码副本，依赖归档和源目录保持原样。交互播放时，最后一帧加载遮罩提交后，程序等待系统报告呈现再启动音轨。等待最多 150 毫秒，避免窗口遮挡阻塞启动。

macOS 的 60 Hz 播放计时器用 `kqueue` 单次定时事件减少系统合并唤醒造成的延误。Metal 保留垂直同步和三缓冲，在读取输入和音频时钟前检查队列。连续三个实际呈现间隔接近 16.67 毫秒时，[取样逻辑](../src/platform/metal_pacing.h)根据 SDL 的实际全屏状态选择等待时间。全屏时由最近的呈现时间和待显示帧数估算下一次可用刷新，目标在该刷新前 29 毫秒采样。普通窗口在有两帧排队时将采样逐步移到最近一次呈现后约 12 毫秒。

每拍额外等待的预算为 4 毫秒。若一秒内多次错过刷新，接下来三秒内会优先为渲染留出更长时间。暂停和切歌会重置计数。只有整曲诊断保留逐帧呈现记录，音轨时间、动画时间和判定偏移均不做提前补偿。

以下命令用 Python 3.9 或更高版本分析报告。示例在独立数据目录中使用默认演出音量。省略 `--data-dir` 可以读取已保存的音量。

```sh
game="/path/to/game"
cmake --preset macos-desktop -DANYDIVA_METAL_PRESENT=ON
cmake --build build-macos-desktop --target AnyDIVA --parallel 4
trace="$(mktemp -d "$PWD/build-macos-desktop/sync.XXXXXXXX")"
SDL_AUDIO_DRIVER=coreaudio ./build-macos-desktop/bin/AnyDIVA.app/Contents/MacOS/AnyDIVA \
  --cpk "$game" --lang cn --dlc --no-mods --pv 600 --backend metal \
  --trace-sync --test-scale 2 --data-dir "$trace/data" --output "$trace" &&
python3 -B tests/media/playback_sync.py "$trace/playback.csv" --json "$trace/sync.json"
```

省略 `--test-scale 2` 即按显示器实际倍率运行。加 `--fullscreen` 进入桌面全屏，检查会在实播阶段核对全屏状态，退出全屏会中止本次测量。用 `cmake --preset macos-desktop -DANYDIVA_METAL_PRESENT=OFF` 重新配置并构建，可关闭呈现回调、开场等待和队列控制。此时仍可测量采样、音频出队和画面提交时间。

- `draw_minus_device_ms` 对照画面采样时刻和当时的 SDL 出队位置。`music_s` 记录场景接受的时刻，终场淡出时可能固定在最后一帧。
- `presentation.statuses` 区分实际呈现、跳过、遮挡时无 drawable 等情况。`sample_to_present_ms` 统计从画面采样到系统报告呈现的耗时。`present_intervals_ms.over_25_ms` 统计相邻呈现间隔超过 25 毫秒的次数，相当于 60 Hz 下超过 1.5 个刷新周期。
- `draw_minus_estimated_device_ms` 对照画面采样时刻与画面呈现时估算的出队位置。负值表示画面落后。只在已有的 SDL 观测之间插值。整块出队有量化误差，`block_ms` 给出块时长。
- `presented_under_30ms / presented_frames` 给出采样至呈现耗时低于 30 毫秒的比例。`estimated_abs_under_30ms / estimated_frames` 给出画面与估计出队时刻绝对差低于 30 毫秒的比例。后者仅覆盖可以插值的帧。
- `drift` 是末尾和开头各 5 秒内偏差中位数之差。固定延迟与随时间累积的漂移需分别评估。上述数据无法直接测出扬声器出声与屏幕发光的物理时差。

## Android ARM64 核心

设置 `ANDROID_NDK_HOME` 指向 NDK 根目录。已测试 NDK r28c、`arm64-v8a`、API 26、静态 libc++。预设构建 `diva_core` 及下列 12 个无需游戏资源的测试。普通 NDK 配置默认关闭桌面和测试。以下最后两行可选，分别交叉编译所有 CPU 测试和两个实盘工具。

```sh
cmake --preset android-arm64
cmake --build --preset android-arm64 --parallel 4
cmake --build build-android-arm64 --parallel 4
cmake --build build-android-arm64 --target cpk_stream_probe cpk_routing_probe
```

在已授权的 ARM64 设备上，可只推送合成测试并指定可写的临时目录。交叉编译生成的 ELF 不能直接交给宿主机 CTest 执行。

```sh
work=/data/local/tmp/anydiva-tests
adb shell "mkdir -p $work" || exit 1
for test in archive_test cpk_index_test cpk_source_test dsc_audit_test \
    platform_test arguments_test startup_test preferences_test scores_test \
    shirt_test asset_io_test playback_pacer_test; do
  adb push "build-android-arm64/bin/$test" "$work/$test" || exit 1
  adb shell "cd $work && chmod 700 $test && TMPDIR=$work ./$test" || exit 1
done
```

## Android ARM64 播放器

[Android 测试 APK](android-rom.md) 沿用 Gradle 的 `ANYDIVA_ANDROID_CATALOG` 开关。两个宿主共用 [CMake 源码清单](../src/CMakeLists.txt)，Android 的 `SDL_main` 向 [RunPlayer](../src/player/player.cc) 提供已挂载的 ROM 和借用 SDL 窗口的 [Renderer](../src/pipeline/render.cc)。游戏菜单、ImGui 曲库、后台装载、3D 舞台、音频和 VP9 视频均走同一条路径。Android 使用内嵌 ESSL 着色器，由 [AndroidVpx.cmake](../cmake/AndroidVpx.cmake) 构建静态解码库。

Android 宿主保存系统授权的目录 URI，向核心提供 CPK 的只读描述符。核心使用虚拟资源根，不把 URI 传给 `std::filesystem`。命令行核心仍可用 `Launch::Parse(argv, installation, files_dir)` 提供私有数据目录。

## 完整桌面构建

默认启用 `ANYDIVA_DESKTOP`。MinGW UCRT64 x64 使用固定版本的静态 libvpx。其他工具链查找目标系统的开发包。自定义安装可传 `-DANYDIVA_VPX_ROOT=/path/to/prefix`，也可分别指定 `ANYDIVA_VPX_INCLUDE_DIR` 和 `ANYDIVA_VPX_LIBRARY`，后两项优先。切换工具链请使用新的构建目录。

## 验证进度

SDL3 的构建与实测进度见[迁移记录](sdl3.md)。下表保留迁移前的基线。

| 目标 | 实际验证 | 仍待确认 |
| --- | --- | --- |
| Windows MinGW x64 | 桌面构建 137 项测试通过，包含 71 项单测、65 项带 ROM 标签的集成测试及 `input_slider_rom`。无窗口构建 67 项单测通过，另通过 188 项头文件检查 | 发布包未重建 |
| Ubuntu 24.04 WSL2 x86-64 | GCC 13.3、通用 KKdLib、强制 fast_float，67 项 CPU 单测和 9 项解包 ROM 集成通过 | 原生桌面窗口与图形后端 |
| Android ARM64 | NDK r28c 交叉编译核心、67 个测试程序和两个 CPK 实盘工具，已验证 AArch64 ELF 和动态依赖。Android 15 实机通过 12 项核心测试，SDL2 和 bgfx OpenGL ES 实机验证 ImGui 触控曲库、原包读取、切换语言和 DLC、后台恢复、游戏菜单、实时 3D MV、音频、VP9 视频、混合背景、触屏双摇杆和多指演奏 | 实体手柄兼容性与后台续播 |
| macOS Apple Silicon | 核心 67/67、桌面 72/72（含 Python 3.9 以上版本的报告检查）、Metal 14/14（12 项真实 CPK 和 2 项窗口探针）。实测 AppKit 选择与取消、偏好恢复、桌面全屏、模拟 2× 渲染和 CoreAudio 整曲播放 | 原生 2× Retina、跨屏缩放、音频设备热切换和 Intel Mac |

Apple Silicon 实机的 Noop、Metal 和自动选择探针各提交 3 帧，自动模式选中 Metal。当前会话报告 1× 缩放。四包在九种语言和两种 DLC 状态下均可读取，关闭 DLC 时 181 首，开启后 254 首。另完成 1,061 份 DSC、2,906,535 条指令的解码，本机未提供独立摘要参考表。独立的 CoreAudio 探针在 48 kHz 下采样 240 次，队列和播放器时钟均无倒退。

此前两次窗口模式有声整曲测试均使用 1280×720 逻辑窗口、2560×1440 像素、44.1 kHz 和 512 帧音频块。上一版 PV600 全曲实测时长 206.167 秒，平均 59.97 FPS。提交 12,364 帧，Metal 报告呈现 12,362 帧、跳过 2 帧，9 次呈现间隔超过 25 毫秒。采样至呈现耗时中位数 47.87 毫秒，画面相对出队的估计滞后中位数 46.75 毫秒。

调整取样时机后的安装版以正常演出音量播放完 PV002，时长 171.636 秒，平均 59.91 FPS。提交的 10,284 帧全部呈现，15 次呈现间隔超过 25 毫秒，最长 33.33 毫秒。采样至呈现耗时中位数 37.22 毫秒，画面相对出队的估计滞后中位数 36.69 毫秒，首尾各 5 秒中位数相差 0.12 毫秒。另取同一首 PV002 开头 14 秒对照，旧版静音与新版有声的估计滞后中位数分别为 49.08 和 36.62 毫秒，呈现间隔超过 25 毫秒分别为 1 次和 2 次。每组数据均来自本机单次播放。

以 100% 演出音量全屏播放 PV001《恋は戦争》，CoreAudio 44.1 kHz、每块 512 帧。全曲 154.971 秒自然结束，平均 59.91 FPS。Metal 呈现全部 9,285 帧，13 次相邻呈现间隔超过 25 毫秒，最长 33.33 毫秒。

| PV001 桌面全屏 2048×1286，1× | 中位数 | P95 | 低于 30 毫秒 |
| --- | ---: | ---: | ---: |
| 采样至 Metal 呈现 | 28.00 ms | 28.87 ms | 8,826 / 9,285（95.06%） |
| 画面与估计音频出队时刻的绝对差 | 28.08 ms | 32.16 ms | 7,396 / 9,283（79.67%） |

最后两帧的呈现时间已超出出队记录范围，不参与音画估计。首尾各 5 秒的画面滞后中位数相差 0.76 毫秒。对照同曲同屏前 12 秒各一次，原策略静音时估计滞后中位数为 32.82 毫秒，新策略有声时为 27.27 毫秒。不同曲目和分辨率的整曲结果不能直接归因于取样策略。

真实 CPK 菜单在 2048×1286 全屏下使用 2048×1152 游戏画幅，上下各留 67 像素。模拟 2× 时交换链为 4096×2572，画幅上下各留 134 像素。两种倍率下，合成 SDL 按下与松开事件均命中相同逻辑位置的换装、节奏游戏、画风切换和返回按钮。还原至 1280×720 后四项也均通过。另用探针验证了模拟 16∶10 高密度和超宽屏的点击。

Windows 和 Ubuntu 在同一份安装上分别读完四个 CPK。两份成员报告与历史 0.10.15 的 `checks/cpk/members.csv` 逐字节一致，两份路由报告也与历史 0.10.17 的 `checks/languages/routing.csv` 逐字节一致。

| 核验项 | 每个平台的结果 |
| --- | --- |
| 成员有效长度、SHA-256 | 17,726 / 17,726，合计 34,653,466,441 字节，无多余或重复成员 |
| 随机定位和游标 | 59,984 次定位，四包的并发及保留游标均通过 |
| 语言、DLC 路由 | 18 / 18 组，合计 275,148 次路径查询 |
| `cpk_language_probe` | 九种语言下，关闭 DLC 均为 181 首，开启均为 254 首。18 组记录在两平台逐字段一致，与历史 `clean.csv` 共有的 39 列也全部一致 |
| `asset_io_test` 与本地解包 ROM | 1,061 / 1,061 份 DSC 字节一致，另核对同一舞台 FARC 的成员和本地模组覆盖 |
| DSC 审计 | ROM 和 CPK 均解码 1,061 份脚本，共 2,906,535 条指令。ROM 直接匹配参考表，CPK 虚拟根未找到参考表，另按文件名逐项核对两列摘要，全部一致 |

Windows 上分别链接移植前和移植后的读取库，按路径排序遍历 7,594 个本地归档。通用接口成功列出 7,593 个目录、185,596 个名称。每隔 13 个归档抽取一个成员，584 个样本的长度与 CRC32 均一致。两份清单逐字节一致。两侧均按原有 512 MiB 上限拒绝 1,111,295,705 字节的 `skin_param/sp_skp.farc`，实际物理加载使用独立索引。该对照没有逐项解压整个曲库。

Windows 上还用原始 CPK、独立中文数据目录和 `--no-mods --mute --clean --check-reload --backend noop` 完成 17 次捕获，切换语言时 196 个标题变化，关闭独立 DLC 后从 254 首变为 181 首，恢复后回到 254 首。另见[移植后的 D3D11 画面对照](render-history.md#归档移植后的复测)。

Windows 的测试环境未能创建普通文件符号链接，另用合成 ROM 和真实目录联接点验证了 `--where` 会拒绝重定向。Ubuntu 运行了文件链接、悬空链接和目录链接用例。两平台复测的 18 组路由 CSV 逐字节相同，1,061 份 DSC 均与解包文件一致。

以下命令在 Linux 上强制覆盖两个兼容路径。把 `/path/to/rom` 换成解包目录，实际验证范围为归档、曲库、OPD、物理、动作、场景、精灵、启动和自绘衣服。

```sh
cmake -S . -B build-linux-kkd -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DANYDIVA_DESKTOP=OFF -DANYDIVA_KKD_SCALAR=ON -DANYDIVA_HAS_FLOAT_FROM_CHARS=OFF \
  -DANYDIVA_ROM_TESTS=ON -DANYDIVA_ROM=/path/to/rom
cmake --build build-linux-kkd --parallel 4
ctest --test-dir build-linux-kkd -L unit --output-on-failure
ctest --test-dir build-linux-kkd -R '^(archive|rom|opd|physics|sprites|scene|motion|startup|shirt)_integration$' --output-on-failure
```
