# AnyDIVA 0.1.0

AnyDIVA 是 Windows x64 上的 MV 播放器和节奏游戏。它用 C++20 直接读取本机游戏的 CPK 或解包 ROM，支持 MM 与 FT 画风、角色换装和数据模组。渲染使用 bgfx，窗口、音频和输入使用 SDL2，设置与调试界面使用 Dear ImGui。

仓库不包含游戏资源。运行时无需 .NET，也无需启动原版游戏。

## 构建

准备 PowerShell 7、Git、CMake 3.24 以上版本、Ninja 和 MSYS2 UCRT64。在 UCRT64 终端中安装 GCC 和 zlib。

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-zlib
```

在仓库根目录打开 PowerShell。首次构建会联网下载[第三方依赖](dependencies.ps1)。

```powershell
.\build.ps1 -Jobs 4
.\win-x64\AnyDIVA.exe --version
```

## 运行

任选一种资源入口，把示例路径换成本机目录。

```powershell
.\win-x64\AnyDIVA.exe --cpk 'D:\Games\DIVA' --lang cn --dlc
.\win-x64\AnyDIVA.exe --rom 'D:\Games\DIVA\rom' --pv 600
```

在标题和主菜单各按一次 Enter。用 ↑ ↓ 选曲、← → 选难度，按 Enter 打开开始设置。按 G 选择演奏、T 选择练习或 V 选择 MV，再按 Enter 开始。

- [操作与配置](docs/usage.md)涵盖挂载、语言、DLC、模组和按键。
- [开发与测试](docs/development.md)涵盖源码结构、测试和着色器重编。

## 许可

项目采用 [GNU GPLv3](LICENSE)。第三方组件的声明见 [licenses](licenses/)。发布二进制文件前请核实 [KKdLib 的再分发许可](licenses/KKdLib.txt)。
