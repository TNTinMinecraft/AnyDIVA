# 跨平台适配路线

桌面启动探针和无窗口核心可以分别验证。完整桌面构建再接入音视频、输入和渲染。Android 目前走无窗口核心。各入口共用 [CMake 依赖清单](../cmake/Dependencies.cmake)，支持[离线归档](development.md#依赖管理)。以下命令在项目根目录运行，使用 CMake 3.24 以上、Ninja 和 C++20 工具链。

## 桌面启动探针

`ANYDIVA_DESKTOP_PROBE_ONLY=ON` 只构建 SDL2、bgfx 及其依赖和窗口适配代码。运行时需要真实桌面会话，无需 ROM、KKdLib、libvpx、zlib 或 ImGui。

```sh
cmake -S . -B build-probe -G Ninja -DCMAKE_BUILD_TYPE=Release -DANYDIVA_DESKTOP_PROBE_ONLY=ON
cmake --build build-probe --parallel 4
ctest --test-dir build-probe -L desktop --output-on-failure -V
```

探针与播放器共用 [窗口适配代码](../src/platform/native_window.cc)。它输出 SDL 视频驱动和实际使用的 bgfx 后端，清屏并提交三帧，然后依次关闭图形设备、窗口和 SDL。自动模式回落到 Noop 会报错。`--backend noop` 只验证窗口初始化和提交路径。Wayland 图形探针会短暂显示窗口，以便合成器处理帧回调。

在已启用测试的完整桌面构建中，也可以执行 `cmake --build build --target desktop_probe`。以下命令用于在 Linux 桌面分别指定运行时驱动。

```sh
SDL_VIDEODRIVER=x11 ./build-probe/desktop_probe --backend opengl
SDL_VIDEODRIVER=wayland ./build-probe/desktop_probe --backend vulkan
```

### Linux 系统依赖

- 当前 bgfx.cmake 链接 X11 和 OpenGL，Vulkan 后端还包含 XCB 头文件。即使选择 Wayland，也需要这些开发包。
- `ANYDIVA_NATIVE_BACKENDS=auto|x11|wayland` 控制 SDL2 编译的窗口驱动。X11 需要 Xext。Wayland 需要 pkg-config、wayland-scanner、wayland-client、wayland-egl、wayland-cursor、EGL 和 xkbcommon。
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
| Android | 需要宿主传入应用私有目录，例如 `filesDir` 对应的绝对路径 | 目前仅支持磁盘路径 |

无窗口构建不链接目录选择器的桌面框架。调用 `--choose-rom` 会提示显式指定路径。独立的数据目录不能放在实际挂载的 ROM 内。启动时先读取配置，确认挂载根并通过校验后才允许向独立目录写日志。切换目录不会自动复制旧存档。

- [原子保存](../src/platform/atomic_file.cc)在目标同目录独占创建临时文件，写入、同步并关闭后再替换。偏好保存时检查旧版本，成绩通过固定 `.tmp` 保护读改写，图案在提交成功后才更新版本。
- [资源路径检查](../src/platform/resource_path.cc)区分正常、缺失、重定向和访问失败。资源层逐级检查链接，Windows 上额外识别目录联接点。
- [计时与内存](../src/platform/runtime.cc)保留 60 Hz 节拍器的等待策略。非 Windows 平台使用标准 C++ 等待。macOS 从 Mach 读取常驻内存，Linux 和 Android 读取 `/proc/self/statm` 并按实际页大小换算。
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

可执行文件位置通过 dyld 获取并解析符号链接。CTest 使用构建目录内的真实临时路径，避免 `/var` 等系统链接干扰资源检查。下一步在真实 Mac 上检查启动目录、Application Support 的 Unicode 路径和文件替换。`macos-core` 不编译 AppKit，需另做完整桌面构建，验证 `--choose-rom` 的选择和取消、Retina 窗口及 Metal 探针。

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

此阶段没有 APK。宿主可用 `Launch::Parse(argv, installation, files_dir)` 提供存储位置。后续需要从 Android 宿主传入真实目录，接入应用生命周期、可随机定位的只读资源流和可写缓存目录，再验证原生窗口、后台恢复、触控和音频设备变化。Android 的文档 URI 不能直接当作磁盘路径传给 `std::filesystem`。

## 完整桌面构建

默认启用 `ANYDIVA_DESKTOP`。MinGW UCRT64 x64 使用固定版本的静态 libvpx。其他工具链查找目标系统的开发包。自定义安装可传 `-DANYDIVA_VPX_ROOT=/path/to/prefix`，也可分别指定 `ANYDIVA_VPX_INCLUDE_DIR` 和 `ANYDIVA_VPX_LIBRARY`，后两项优先。切换工具链请使用新的构建目录。

## 验证进度

| 目标 | 实际验证 | 仍待确认 |
| --- | --- | --- |
| Windows MinGW x64 | 桌面构建 137 项测试通过，包含 71 项单测、65 项带 ROM 标签的集成测试及 `input_slider_rom`。无窗口构建 67 项单测通过，另通过 188 项头文件检查 | 发布包未重建 |
| Ubuntu 24.04 WSL2 x86-64 | GCC 13.3、通用 KKdLib、强制 fast_float，67 项 CPU 单测和 9 项解包 ROM 集成通过 | 原生桌面窗口与图形后端 |
| Android ARM64 | NDK r28c 交叉编译核心、67 个测试程序和两个 CPK 实盘工具，已验证 AArch64 ELF 和动态依赖 | 设备运行、应用集成 |
| macOS | 已提供本机预设、dyld 路径处理、Application Support 和 AppKit 目录选择实现 | 未在 Mac 上编译或运行 |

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
