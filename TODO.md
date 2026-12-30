# AnyDIVA 后续完善 TODO

本清单按可独立验证的步骤推进。每完成一项，先构建和测试，再开始下一项。

## 当前基线

- [x] 保持 `v0.1.0` 提交历史不变
- [x] 修复曲库异步重载失败后残留 `future` 的异常回滚问题
- [x] Windows 桌面构建单元测试 71/71，包含无需游戏资源的衣服存档和独立数据目录回归
- [x] Windows 和 Ubuntu 各自通过无窗口核心 67/67，Ubuntu 另通过 9 项解包 ROM 集成
- [x] Windows ROM 标签测试 65/65，另通过 `input_slider_rom`，合计 137/137
- [x] 运行头文件语法检查 188/188，包含原子保存、资源检查、目录选择和运行时接口

## 原版菜单

- [x] 让系统设置、语言和 DLC 设置使用原版菜单资源和输入状态机
- [x] 移除原版菜单设置流程对 ImGui 设置弹窗的依赖
- [x] 保留原版资源缺失时的明确错误提示，不静默切换到 ImGui 设置页
- [x] 为原版设置页补充键盘、鼠标、返回、预览超时和取消回滚测试
- [x] 修复 `--check-reload --backend noop` 在原版扩展设置页选错语言行、误切换 DLC 的回归

## 依赖管理

- [x] 核对已有压缩包、bgfx.cmake 提交及各构建入口使用的路径
- [x] 用 CMake 集中锁定第三方来源、版本和 SHA-256，按核心、桌面和着色器工具分组
- [x] 让 PowerShell 构建、独立 shaderc、测试与安装使用同一套依赖，保留离线构建和 libvpx 路径覆盖
- [x] 从独立构建目录验证依赖获取、校验失败、离线重配、单元测试及安装内容
- [x] 独立构建 shaderc，重生成 140 个着色器二进制，确认合成头文件与仓库版本的 SHA-256 一致

## 跨平台第一阶段

- [x] 把 libvpx 依赖从 Windows UCRT64 固定路径改为可配置的预编译或系统库
- [x] 为 Linux 构建提供 SDL2、bgfx、X11/Wayland 和音视频依赖探测
- [x] 将启动目录、UTF-8 命令行和原子偏好保存整理为平台适配层
- [x] 将高精度播放节拍器保留为 Windows 优化，同时提供标准 C++ 计时回退
- [x] 完成 `ANYDIVA_DESKTOP=OFF` 的 CPU 核心构建和 64 项单元测试回归（当前工具链为 Windows MinGW）
- [x] 让播放器与独立探针共用 SDL2 窗口适配和 bgfx 后端选择，接入原生 Wayland 句柄
- [x] 在 Windows 验证 Noop、D3D11 和自动选择的 D3D12 探针各提交 3 帧
- [ ] 在至少一个非 Windows 桌面环境完成 SDL2/bgfx 启动探针
- [x] 将 KKdLib 归档读取接入只读 AssetInput，去掉 Windows 文件接口和 MSVC 迭代器依赖
- [x] 为 FArc、FArC、FARC 补跨平台夹具，对照 Windows 的 7,594 个归档及独立的 CPK 挂载
- [x] 隔离 x86 编译选项，在 WSL2 Ubuntu 实测通用实现，64 项单测及 7 项解包 ROM 集成通过
- [x] 提供 [macOS 和 Android ARM64 预设与验证步骤](docs/cross-platform.md)，NDK r28c 链接 64 个 AArch64 测试程序

## 跨平台第二阶段

- [ ] 在 Apple Silicon Mac 上运行 `macos-core`，核查 dyld、Application Support 和原子替换，再用完整桌面构建检查 AppKit 选择与取消、Retina 和 Metal
- [ ] 在 ARM64 Android 设备运行[预设的 12 个测试](docs/cross-platform.md#android-arm64-核心)，验证存储、计时、转码、分页和摘要
- [x] 将偏好、成绩和自绘衣服接到[同一套原子保存逻辑](src/platform/atomic_file.cc)，保留并发写入和失败恢复检查
- [x] 分离只读安装目录与[可写数据目录](docs/cross-platform.md#数据目录和平台接口)，支持 macOS Application Support 和 Android 宿主传入私有目录
- [x] 统一资源目录的重定向检测，保留符号链接和 Windows 联接点保护
- [x] 将目录选择从业务代码拆出，接入 macOS 目录选择器并明确无窗口行为
- [x] 解耦播放计时和进程内存统计，检查 Linux 实现和 Windows 原版菜单重载
- [ ] 接入 Android 应用生命周期、文档 URI 和窗口重建
- [x] 移除 CPK 读取器及校验工具的 Windows CNG 依赖，CMake 锁定 Mbed TLS 3.6.8，校验离线构建和安装许可
- [x] 增加无需 ROM 的 CPK 分页回归，检查尾页、非顺序读取和错误恢复，Linux 核心 65/65、解包 ROM 7/7
- [x] [核对 Windows 和 Ubuntu 的原始四包](docs/cross-platform.md#验证进度)，17,726 个成员、59,984 次定位和 18 组语言及 DLC 路由均与历史结果一致
- [x] 交叉编译 Android ARM64 核心、67 个测试程序和两个 CPK 校验工具，检查目标架构与动态依赖
- [x] [DSC 审计](src/debug/audit.cc) 移除 Windows CryptoAPI，在 Windows 和 Ubuntu 分别从 ROM 与 CPK 核对 1,061 份脚本的文件和事件摘要
- [x] 统一所有平台的 [CP932 成员名转码](docs/cross-platform.md#cp932-成员名)，去掉 Windows API，在 Windows 和 Ubuntu 验证 15,616 种输入和合成目录的路径边界

## 资源与渲染验证

- [x] [复核 MM/FT 近景、透明、光束、阴影和曝光](docs/render-history.md)，标明连续序列、单点与末帧的区别
- [x] [复核头发、衣料和身体碰撞的切场与连续播放边界](docs/physics-history.md)
- [x] [复核 PV1158 模组手机剪影和 PV800 舞台贴图动画相位](docs/resource-history.md)
- [x] [为无样本及部分实现的 DSC 指令补样本或明确限制](docs/dsc-history.md)
- [ ] 查 D3D12 的 p02ft 偶发 1847×1039 截图失败及 p04ft 原版近景色差，补同钟阴影和光束通道
- [ ] 复核 PV269 第 2011 帧可见发束的身体接触，区分动作键主动跳过碰撞的时刻
- [ ] 复核 PV800 36.722906 秒图案回绕及 170 秒的视频屏幕与变焦
- [ ] 核对模组中 18 条带过渡的 BLOOM、3 份 PV_END 后仍含 TARGET 的谱面及 AUTO_BLINK 的随机流

## 发布前

- [ ] 源码、测试和安装目录一致
- [ ] 运行 CPU、ROM、窗口和跨平台构建回归
- [ ] macOS 实机验证后再决定下一次发布的版本号
