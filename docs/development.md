# 开发与测试

[首页与构建步骤](../README.md)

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

## 测试

在项目根目录的 PowerShell 中运行。默认单元测试不需要游戏资源。

```powershell
.\build.ps1 -Jobs 4
ctest --test-dir build -L unit --output-on-failure -j 2
```

集成测试使用解包的 ROM。窗口回归还需要显卡驱动。

```powershell
$rom = 'D:\Games\DIVA\rom'
.\build.ps1 -Check -Rom "$rom" -Jobs 4
.\tests\desktop.ps1 -Rom "$rom"
.\tests\ft.ps1 -Rom "$rom" -Backend d3d11,vulkan
```

## 重新生成着色器

常规构建直接使用 `shaders/material.bin.h`。修改着色器后，在装好项目依赖且已配置编译器的终端中运行以下命令，再将生成的头文件与着色器源码一起提交。

```powershell
cmake -S shaders/tool -B build-tmp/shader-compiler -G Ninja
cmake --build build-tmp/shader-compiler --target shaderc --parallel 4
python shaders/compile.py build-tmp/shader-compiler/shaderc.exe
```
