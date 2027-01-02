# AnyDIVA 0.1.0

AnyDIVA 是支持 Windows x64 和 macOS Apple Silicon 的 MV 播放器和节奏游戏。它用 C++20 直接读取本机游戏的 CPK 或解包 ROM，支持 MM 与 FT 画风、角色换装和数据模组。渲染使用 bgfx，窗口、音频和输入使用 SDL3。原版菜单和设置页使用本机游戏资源，调试界面使用 Dear ImGui。

仓库不包含游戏资源。运行时无需 .NET，也无需启动原版游戏。

## 构建

### macOS

先安装 Xcode 命令行工具。以下命令使用 Homebrew 安装构建工具和 libvpx，在仓库根目录生成原生应用。

```sh
brew install cmake ninja libvpx
cmake --preset macos-desktop
cmake --build --preset macos-desktop --parallel 4
ctest --preset macos-desktop
cmake --install build-macos-desktop --prefix "$PWD/out/macos"
open out/macos/AnyDIVA.app
```

也可在访达中双击 `AnyDIVA.app`。首次启动时选择含 `diva_main.cpk` 的游戏安装目录。若游戏已安装在 CrossOver 的默认 Steam 容器中，选择器会优先打开该目录。确认后即可直接读取原包，无需启动 CrossOver。正常退出后会记住路径。

播放时自动适配屏幕像素倍率。[整曲音画同步检查](docs/cross-platform.md#整曲音画同步)可用本机 CPK 记录 SDL 音频出队和 Metal 呈现时间，默认使用演出音量，可加 `--mute` 静音。

### Android ARM64

用 Android Studio 打开 [android](android/) 构建[测试 APK](docs/android-rom.md)。选择含 CPK 的目录后，使用与桌面相同的游戏菜单或 ImGui 曲库，播放实时 3D MV、VP9 预录视频和带视频背景的 3D 演出。点封面后选择“PV 鉴赏 开始”，或在 ImGui 列表双击曲目。节奏游戏和练习可使用[屏幕双摇杆或 SDL 手柄](docs/usage.md#手柄和触屏演奏)。

### Windows

Windows 发行构建使用 CMake 3.24 以上版本、Ninja 和 MSYS2 UCRT64。在 UCRT64 终端中安装 GCC 和 zlib。

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-zlib
```

在已配置 UCRT64 工具链的终端中运行以下命令。CMake 按[依赖清单](cmake/Dependencies.cmake)下载所需归档，校验 SHA-256 后解压到构建目录。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
cmake --install build --prefix win-x64
```

也可以在仓库根目录用 PowerShell 7 一键构建和安装。

```powershell
.\build.ps1 -Jobs 4
.\win-x64\AnyDIVA.exe --version
```

[离线构建与版本更新](docs/development.md#依赖管理)介绍如何预下载归档、复用缓存和切换工具链。[跨平台适配路线](docs/cross-platform.md)提供 Linux 核心、macOS 和 Android ARM64 构建步骤，以及独立的 SDL3 和 bgfx 桌面探针。

## 运行

macOS 可从终端指定游戏目录、简体中文和 DLC。把示例路径换成本机目录。

```sh
game="/path/to/game"
./out/macos/AnyDIVA.app/Contents/MacOS/AnyDIVA --cpk "$game" --lang cn --dlc
```

Windows 可在 PowerShell 中选择以下任一入口。

```powershell
.\win-x64\AnyDIVA.exe --cpk 'D:\Games\DIVA' --lang cn --dlc
.\win-x64\AnyDIVA.exe --rom 'D:\Games\DIVA\rom' --pv 600
.\win-x64\AnyDIVA.exe --cpk 'D:\Games\DIVA' --data-dir "$HOME\AnyDIVA"
```

Windows 便携版默认在程序旁保存设置、成绩、衣服图案和日志。安装目录只读时，可像第三条命令那样指定 `--data-dir`。已有存档不会自动迁移。默认检查报告放在数据目录的 `checks` 下，`--output` 可单独指定报告位置。

在标题和主菜单各按一次 Enter。用 ↑ ↓ 选曲、← → 选难度，按 Enter 打开开始设置。按 G 选择演奏、T 选择练习或 V 选择 MV，再按 Enter 开始。

- [操作与配置](docs/usage.md)涵盖挂载、语言、DLC、模组和按键。
- [开发与测试](docs/development.md)涵盖源码结构、测试和着色器重编。
- [跨平台适配](docs/cross-platform.md)涵盖核心构建、libvpx 探测和桌面依赖路线。

## 许可

项目采用 [GNU GPLv3](LICENSE)。第三方组件的声明见 [licenses](licenses/)。发布二进制文件前请核实 [KKdLib 的再分发许可](licenses/KKdLib.txt)。
