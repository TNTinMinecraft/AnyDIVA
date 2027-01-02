# AnyDIVA 后续完善 TODO

本清单按可独立验证的步骤推进。每完成一项，先构建和测试，再开始下一项。

## SDL3 迁移

按[分阶段验证记录](docs/sdl3.md)复测。下方 SDL2 历史记录保留为迁移前的基线。

### 一、Windows

- [x] 统一 CMake、离线归档、SDL3 静态链接和 ImGui 平台后端
- [x] 迁移键鼠、手柄、多点触控和纳秒事件，保持旧版键位编号
- [x] 迁移 bgfx 各平台窗口句柄，验证 D3D11、D3D12 的全屏与还原，四后端核对模拟 1× → 2× → 1× 裁剪读回
- [x] 改用 SDL3 纳秒计时和分段等待，保留 60 Hz 上限与迟到不补帧的行为

### 二、音频

- [x] 歌曲、分轨、菜单试听和打击音迁移到 SDL3 AudioStream
- [x] 验证暂停、定位、曲尾、分支替换、丢失设备和节奏判定
- [x] 对照两版 WASAPI 音频时钟，使用实际输出设备的采样率和每块帧数
- [x] 验证 `--trace-sync --mute` 保持真实音频设备，PV255 实播 203 秒自然结束

### 三、Android

- [x] 迁移 SDLActivity、沉浸式宿主和 Surface 生命周期，删除私有窗口桥接文件
- [x] 核对 ARM64 原生库、VP9 解码依赖、Java/Kotlin、JNI 注册及 DEX
- [x] 用独立 SDK 工具组装测试 APK，检查签名、16 KB 对齐和许可声明
- [ ] 在具备完整 Android SDK 的开发机上运行 Gradle `:app:assembleDebug`
- [ ] 在手机上复测横屏沉浸模式、多指取消与双摇杆、振动开关、3D 和 VP9 演出、节奏判定及反复切换前后台

### 四、其他桌面平台

- [x] 在 Ubuntu 上运行 X11 和 Wayland 的 OpenGL 与 Vulkan 探针，验证虚拟手柄插拔与旧偏好
- [x] 修复 WSL2 播放节拍提前唤醒，检查 Linux 播放器与 PulseAudio 空输出的时钟
- [ ] 在 Mac 上复测 Metal、原生 Retina、跨屏全屏、CoreAudio 和整曲音画同步
- [ ] 复核 Linux 独立显卡、实体手柄热插拔和真实音频设备切换

## 当前基线

- [x] 保持 `v0.1.0` 提交历史不变
- [x] 修复曲库异步重载失败后残留 `future` 的异常回滚问题
- [x] Windows 桌面构建单元测试 71/71，包含无需游戏资源的衣服存档和独立数据目录回归
- [x] Windows 和 Ubuntu 各自通过无窗口核心 67/67，Ubuntu 另通过 9 项解包 ROM 集成
- [x] Windows ROM 标签测试 65/65，另通过 `input_slider_rom`，合计 137/137
- [x] 运行头文件语法检查 188/188，包含原子保存、资源检查、目录选择和运行时接口

## 原版菜单

- [x] 按原版画质表调整预设与五档阴影、反射，保留自定义值
- [x] 按原版 23 档窗口尺寸表筛选当前显示器可用项，覆盖全屏自动尺寸、切换显示器及预览回滚
- [x] 区分普通演奏和鉴赏的替代场景，保留歌单登记草稿与本次运行的登记选项
- [x] 练习起点按秒调整，按 DSC 出现时刻跳过旧组，覆盖音乐前预滚、在途音符、链滑和重试
- [ ] 核实练习标记到内部定位秒数的换算、首个可打时刻及与现有调试快捷键的分配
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
- [x] 在 macOS Cocoa 上通过 SDL2/bgfx 的 Noop、Metal 和自动后端启动探针
- [x] 将 KKdLib 归档读取接入只读 AssetInput，去掉 Windows 文件接口和 MSVC 迭代器依赖
- [x] 为 FArc、FArC、FARC 补跨平台夹具，对照 Windows 的 7,594 个归档及独立的 CPK 挂载
- [x] 隔离 x86 编译选项，在 WSL2 Ubuntu 实测通用实现，64 项单测及 7 项解包 ROM 集成通过
- [x] 提供 [macOS 和 Android ARM64 预设与验证步骤](docs/cross-platform.md)，NDK r28c 链接 64 个 AArch64 测试程序

## 跨平台第二阶段

- [x] 在 Apple Silicon Mac 上通过核心 67 项和桌面 72 项单测，检查 dyld、Application Support、原子替换和 AppKit 选择与取消
- [x] 生成本机签名的 macOS 应用包，通过 [14 项 Metal 检查](docs/cross-platform.md#使用本机-cpk-回归)，包括 12 项真实 CPK 检查及倍率、全屏两项探针
- [x] 在 1× 会话下用 Metal 实测 1× → 2× → 1× 交换链重置、鼠标命中及裁剪回读，并在 2560×1440 下验证换装
- [x] 使用本机 CPK 以正常音量完整播放窗口模式下的 PV600、PV002 和全屏模式下的 PV001，逐帧对照 SDL 出队、显示提交和 Metal 呈现时间
- [x] 根据 Metal 呈现回调调整全屏取样时机，保留 60 Hz 上限、垂直同步与三缓冲，PV001 全屏平均 59.91 FPS，估计画面滞后中位数 28.08 毫秒
- [x] 统一桌面全屏时的 16∶9 绘制画幅和鼠标坐标，在实际 CPK 菜单上验证 1× 与模拟 2× 全屏、还原窗口后的点击
- [ ] 验证原生 2× Retina、不同缩放倍率显示器间的窗口移动及音频设备热切换
- [x] 在 ARM64 Android 设备运行[预设的 12 个测试](docs/cross-platform.md#android-arm64-核心)，验证存储、计时、转码、分页和摘要
- [x] 将偏好、成绩和自绘衣服接到[同一套原子保存逻辑](src/platform/atomic_file.cc)，保留并发写入和失败恢复检查
- [x] 分离只读安装目录与[可写数据目录](docs/cross-platform.md#数据目录和平台接口)，支持 macOS Application Support 和 Android 宿主传入私有目录
- [x] 统一资源目录的重定向检测，保留符号链接和 Windows 联接点保护
- [x] 将目录选择从业务代码拆出，接入 macOS 目录选择器并明确无窗口行为
- [x] 解耦播放计时和进程内存统计，检查 Linux 实现和 Windows 原版菜单重载
- [x] 在 [Android 测试 APK](docs/android-rom.md) 通过文档 URI 只读挂载 CPK，早期版本已实机核对曲库、语言和 DLC 重载
- [x] 用 SDLActivity、SDL2 和 bgfx（OpenGL ES）接入 Android 原生窗口，以 C++ ImGui 触控曲库替换临时 Kotlin 界面
- [x] 实机验证 Android 触控曲库、系统选目录返回和前后台切换后的画面恢复
- [x] 在 Android 复用 Library、RomMenu 和完整 3D 渲染器，真机验证 PV001 和 PV600 的实时演出、歌词与 OGG 音频
- [x] Android 复用桌面 VP9 解码与视频合成，实机检查纯视频、3D 视频背景和切镜定位
- [x] Android 触屏全向双摇杆与多点按键接入 SDL 判定，支持可选的手机振动反馈，验证手机练习和 macOS 虚拟手柄的导航、演奏、热插拔
- [ ] 验证更多实体手柄布局，适配 Android 后台恢复播放进度
- [x] 移除 CPK 读取器及校验工具的 Windows CNG 依赖，CMake 锁定 Mbed TLS 3.6.8，校验离线构建和安装许可
- [x] 增加无需 ROM 的 CPK 分页回归，检查尾页、非顺序读取和错误恢复，Linux 核心 65/65、解包 ROM 7/7
- [x] [核对 Windows 和 Ubuntu 的原始四包](docs/cross-platform.md#验证进度)，17,726 个成员、59,984 次定位和 18 组语言及 DLC 路由均与历史结果一致
- [x] 交叉编译 Android ARM64 核心、67 个测试程序和两个 CPK 校验工具，检查目标架构与动态依赖
- [x] [DSC 审计](src/debug/audit.cc) 移除 Windows CryptoAPI，在 Windows 和 Ubuntu 分别从 ROM 与 CPK 核对 1,061 份脚本的文件和事件摘要
- [x] 统一所有平台的 [CP932 成员名转码](docs/cross-platform.md#cp932-成员名)，去掉 Windows API，在 Windows 和 Ubuntu 验证 15,616 种输入和合成目录的路径边界

## 资源与渲染验证

- [x] 统一 [ImGui 曲库、调试窗口和 MV 性能看板](docs/usage.md)，覆盖逻辑视口、软键盘及隐藏面板
- [x] 对照 [DSC 透明队列、SSS、后处理和曝光历史](docs/render-history.md)，复核 D3D11 连续帧及 2× 超采样
- [x] 对照 [SKP 参数、布料挂点、舞台地面、子帧和实播物理时钟](docs/physics-history.md)，运行本地历史参考回归
- [x] Windows Release 通过 170 项测试和 197 个头文件检查，交叉编译并检查 Android ARM64 原生播放器及 15 个测试程序的目标架构
- [x] 用 D3D11、D3D12、Vulkan 和 OpenGL 复测 MM/FT、双人测光及独立读回，通过 Noop 重载和 160 帧完整流程
- [x] 复用 MLAA 边缘纹理，曝光保持时复用均值，验证通道预览、测光历史和离屏读回
- [x] 让编辑镜头跨空帧保留曝光历史，覆盖普通镜头重测、离屏补拍及显式定位
- [x] 统一 DSC 93、94、95 的后处理时钟，复核中断、同拍覆盖、定位和重播
- [x] 分离布料舞台风和发束角色风，按槽位选择布料跟随组，预建物理子链索引
- [ ] 在 Metal 和 Android 真机复核 SSS 与 MLAA 预览切换、阴影、曝光及高分屏放大镜，检查缺少边框采样扩展的 GLES 设备
- [x] [复核 MM/FT 近景、透明、光束、阴影和曝光](docs/render-history.md)，标明连续序列、单点与末帧的区别
- [x] [复核头发、衣料和身体碰撞的切场与连续播放边界](docs/physics-history.md)
- [x] [复核 PV1158 模组手机剪影和 PV800 舞台贴图动画相位](docs/resource-history.md)
- [x] [为无样本及部分实现的 DSC 指令补样本或明确限制](docs/dsc-history.md)
- [x] 复现并修复 D3D12 的 1847×1039 截图末行校验，回放 p02ft 的两种输出尺寸
- [ ] 继续分析 p02ft 与 p04ft 相对原版的近景色差，补同钟阴影和光束通道
- [ ] 排查 D3D11 的 PV413 2× 超采样连续帧偶发单通道相差 1 级的原因
- [x] 复核 PV269 第 2011 帧的胶囊接触和蒙皮表面间距，确认该拍未跳过碰撞
- [x] 复核 PV800 的 36.722906 秒图案回绕、170 秒视频屏幕与变焦，修复模组 FB04 贴图绑定
- [x] 核对模组中 18 条带过渡的 BLOOM、3 份 PV_END 后仍含 TARGET 的谱面和 28/58 飞行时长覆盖顺序
- [ ] 核对 AUTO_BLINK 的初始随机数消耗、特殊音符组的首成员判定和动态达成率线

## 发布前

- [ ] 源码、测试和安装目录一致
- [ ] 运行 CPU、ROM、窗口和跨平台构建回归
- [ ] macOS 实机验证后再决定下一次发布的版本号
