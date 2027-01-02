# 开发与测试

[首页与构建步骤](../README.md)

跨平台构建、macOS 和 Android 预设、libvpx 选择和平台边界见[跨平台适配路线](cross-platform.md)。原版 GPU、发行版和开发构建的对照方法及已知差异见[渲染与测光历史复核](render-history.md)。

## 目录

| 路径 | 职责 |
| --- | --- |
| `src/app`、`src/player` | 启动、设置、加载和演出时钟 |
| `src/resources`、`deps/cpk` | 资源挂载、数据库、脚本与原生 CPK 读取器 |
| `src/actors`、`src/animation`、`src/physics` | 演员装配、动作、蒙皮与物理解算 |
| `src/scene`、`src/effects`、`src/pipeline`、`shaders` | 舞台、特效和渲染 |
| `src/gameplay`、`src/menu`、`src/media`、`src/sprites`、`src/debug` | 判定、菜单、媒体、二维图层和调试 |
| `tests` | 单元测试、集成测试和窗口回归 |

项目使用 C++20 和 Google C++ 风格。新增实现和头文件分别使用 `.cc` 和 `.h`，在[源码清单](../src/CMakeLists.txt)和[测试清单](../cmake/Tests.cmake)登记。函数注释应解释调用约束、数据归属和单位。

[构建脚本](../build.ps1)默认使用 `C:\msys64\ucrt64`。可用 `-Toolchain` 指定工具链，`-BuildDirectory` 和 `-InstallDirectory` 分别指定构建与安装目录。清理依赖时请保留 `deps/cpk`。程序的 `--check-*` 入口也会编译 `tests/player` 中的代码。

## 依赖管理

本次迁移固定 [SDL 3.4.22](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.22)。离线构建时先执行 `cmake -P cmake/Dependencies.cmake` 更新镜像，新增的 `sdl3.tar.gz` 与旧的 `sdl.tar.gz` 分开保存。新建构建目录可保留旧程序用于[音频时钟对照](sdl3.md)。桌面和 Android 都静态链接同一版 SDL3，并从 ImGui 现有归档编译 `imgui_impl_sdl3.cpp`。

[Dependencies.cmake](../cmake/Dependencies.cmake)集中记录下载地址、版本或提交和 SHA-256。首次配置时，CMake FetchContent 优先读取 `ANYDIVA_ARCHIVE_DIR` 中的归档，缺包时从上游下载，在各自构建目录的 `_deps/` 下解压。默认镜像目录是项目的 `deps/`，可复用旧版压缩包。手动修改旧的解压目录不会影响新构建。

| 构建入口 | CMake 获取的内容 |
| --- | --- |
| `-DANYDIVA_DESKTOP=OFF` | KKdLib、libdeflate、Mbed TLS，缺少浮点 `std::from_chars` 时加 fast_float |
| `-S shaders/tool` | bgfx.cmake、bx、bimg、bgfx |
| `-DANYDIVA_DESKTOP_PROBE_ONLY=ON` | 着色器工具所用的四项源码和 SDL3 |
| 默认桌面构建 | 核心和探针所需依赖、Dear ImGui、stb，另为 MinGW UCRT64 x64 提供静态 libvpx |
| [Android 播放器](android-rom.md) | 核心、SDL3、bgfx 及其依赖、Dear ImGui、stb 和 libvpx 1.16.0 源码。预下载时加 `-DANYDIVA_PREFETCH_ANDROID=ON` |

zlib 和线程库由目标工具链提供。[标准库检查](../cmake/StandardLibrary.cmake)通过编译与链接探测浮点解析和 `std::jthread`。离线预下载会同时保留 fast_float 8.0.2，供使用 libc++ 的目标复用。成员名称现在直接比较，移除了 xxHash 依赖。其他桌面工具链使用系统 libvpx 或指定 [libvpx 路径](cross-platform.md)。`deps/cpk` 属于项目源码，请保留。

原始 CPK 读取使用 [Mbed TLS 3.6.8](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8) 官方发布归档。已有离线镜像需补齐 `mbedtls.tar.bz2`。[CpkCrypto.cmake](../cmake/CpkCrypto.cmake) 将读取组件和 SHA-256 编入 `diva_archive`，供 [DSC 审计](cross-platform.md#dsc-审计)和 [CPK 校验](cross-platform.md#原始-cpk-读取)共用。关闭 `BUILD_TESTING` 后播放器仍可生成摘要。升级时同步检查上游源文件列表、[配置头](../deps/cpk/mbedtls_config.h)、合成用例与历史报告。桌面安装包含 `licenses/mbedtls.txt`。

[CP932 成员名](cross-platform.md#cp932-成员名)使用随源码分发的 `deps/cpk/cp932_table.inc`。对应的 [CMake 生成脚本](../cmake/GenerateCp932.cmake)仅在更新映射时运行，桌面安装包含 `licenses/cpk/Unicode.txt`。

在联网机器上运行第一条命令准备可复制的离线目录。第二条命令只校验归档。离线机器需预先安装编译器、CMake、Ninja 和系统开发包。

```sh
cmake -DANYDIVA_ARCHIVE_DIR=build-cache -P cmake/Dependencies.cmake
cmake -DANYDIVA_ARCHIVE_DIR=build-cache -DANYDIVA_OFFLINE=ON -P cmake/Dependencies.cmake
cmake -S . -B build-offline -G Ninja -DCMAKE_BUILD_TYPE=Release -DANYDIVA_ARCHIVE_DIR=build-cache -DANYDIVA_OFFLINE=ON
cmake --build build-offline --parallel 4
```

预下载与配置可以使用相同的 `ANYDIVA_DESKTOP=OFF` 或 `ANYDIVA_DESKTOP_PROBE_ONLY=ON` 选项。预下载默认按宿主系统选择 UCRT64 包，跨系统准备时可在 `-P` 前加 `-DANYDIVA_PREFETCH_UCRT64=ON` 或 `OFF`。PowerShell 的 `./dependencies.ps1` 也调用这份清单，配合 `./build.ps1 -Offline` 使用。两个脚本都支持 `-ArchiveDirectory`。

升级时修改清单中的版本与校验值，重新运行预下载命令刷新镜像，再用新构建目录验证。bgfx.cmake、bx、bimg、bgfx 需要作为一组核对。校验失败时先确认归档来源和版本。切换编译器建议使用独立构建目录。

## 测试

在项目根目录的 PowerShell 中运行。默认单元测试不需要游戏资源。

```powershell
.\build.ps1 -Jobs 4
ctest --test-dir build -L unit --output-on-failure -j 2
```

修改文件系统、参数或播放计时后，可先运行下列无需游戏资源的回归。平台接口和设备验证方法见[跨平台适配](cross-platform.md#数据目录和平台接口)。

```powershell
ctest --test-dir build -R '^(platform|arguments|startup|data_directory|asset_io|mod_plan|preferences|scores|shirt|playback_pacer)_unit$' --output-on-failure
```

集成测试使用解包的 ROM。窗口回归还需要显卡驱动。

```powershell
$rom = 'D:\Games\DIVA\rom'
.\build.ps1 -Check -Rom "$rom" -Jobs 4
.\tests\desktop.ps1 -Rom "$rom"
.\tests\ft.ps1 -Rom "$rom" -Backend d3d11,vulkan
```

## 重新生成着色器

常规构建直接使用 `shaders/material.bin.h`。修改着色器后，在 Windows 上已配置编译器和 Python 的终端中运行以下命令，再将生成的头文件与着色器源码一起提交。独立工具和播放器从同一份依赖清单获取 bgfx。

```powershell
cmake -S shaders/tool -B build-tmp/shader-compiler -G Ninja
cmake --build build-tmp/shader-compiler --target shaderc --parallel 4
python shaders/compile.py build-tmp/shader-compiler/shaderc.exe
```
