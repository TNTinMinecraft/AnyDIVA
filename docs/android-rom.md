# Android 游戏菜单、3D MV 和 VP9 视频测试 APK

Android 版使用仓库现有的游戏菜单、ImGui 曲库和播放器，支持实时 3D MV、纯视频曲和含 VP9 预录背景的 3D 演出。支持两个横屏方向，默认隐藏状态栏和手势条，保留挖孔安全区。APK 只从玩家授权的目录按需读取 CPK。节奏游戏和练习支持触屏手柄与 SDL 游戏手柄。当前不支持解包目录和模组。

## 构建与安装

在 Android Studio 打开 [android](../android/) 工程，使用 Android SDK 36、NDK r28c（28.2.13676358）、CMake 4.1.2 和 Android Studio 内置 JDK。[Gradle](../android/app/build.gradle) 的 SDL 源码生成任务会从[固定版本的 SDL3 归档](../cmake/Dependencies.cmake)提取与原生库匹配的 Java 宿主源码和 `assets/SDL3.txt` 许可声明，无需手动复制。设备需支持 ARM64、Android 8.0 及以上和 OpenGL ES 3.0。3D 演出还需要 GPU 支持管线使用的浮点渲染目标。

[AndroidVpx.cmake](../cmake/AndroidVpx.cmake) 在 macOS 和 Linux 上使用 POSIX shell、Perl 及 NDK 自带的 Clang 和 Make 编译 libvpx 1.16.0。只构建 ARM64 的 8 位 VP9 解码器，运行时根据 CPU 选择优化路径。预下载源码可执行 `cmake -DANYDIVA_PREFETCH_ANDROID=ON -P cmake/Dependencies.cmake`。Windows 构建机可在 Gradle 的 CMake 参数中用 `-DANYDIVA_VPX_ROOT=...` 指向预编译的 Android ARM64 静态库前缀，目录应包含 `include/vpx` 和 `lib/libvpx.a`。

在 macOS 上也可以从仓库根目录构建，首次使用需让 Gradle 获取插件和依赖。

```sh
export JAVA_HOME="/Applications/Android Studio.app/Contents/jbr/Contents/Home"
export ANDROID_HOME="$HOME/Library/Android/sdk"
cd android
./gradlew :app:assembleDebug :app:lintDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

包名为 `io.github.anydiva`，APK 不含游戏资源。Gradle 生成的调试包位于仓库下的 `android/app/build/outputs/apk/debug/app-debug.apk`，测试用副本为 `out/android/AnyDIVA-sdl-arm64.apk`。

## 跨平台边界

- [MainActivity.kt](../android/app/src/main/java/io/github/anydiva/MainActivity.kt) 继承 `SDLActivity`，由 SDL3 管理窗口、输入和前后台切换。Kotlin 负责宿主生命周期、系统目录选择、授权和偏好保存。[CpkDirectory.kt](../android/app/src/main/java/io/github/anydiva/CpkDirectory.kt) 通过 Android 存储访问框架（SAF）枚举文件并提供只读描述符。
- [JNI 桥接](../android/app/src/main/cpp/catalog.cc) 调用 `diva_core` 的 [CpkFiles](../src/resources/asset_io.h) 和 [Rom::Open](../src/resources/rom.cc)。CPK 分页、语言、DLC 路由和曲目解析与桌面共用。描述符挂载的 `Rom::source` 为空，应用重启时由宿主重新打开目录。
- [Android 入口](../android/app/src/main/cpp/main.cc)负责选择目录、准备系统字体和管理 Surface。挂载成功后直接进入桌面共用的 [RunPlayer](../src/player/player.cc)。[Library](../src/menu/library.cc) 在 [RomMenu](../src/menu/rom_menu.cc) 和 [ImGui 曲库](../src/menu/library_imgui.cc) 之间切换。触屏模式沿用原有菜单栏、工具栏、列表、封面网格和曲目侧栏，按屏幕短边和设备密度缩放控件。
- [Renderer](../src/pipeline/render.cc) 借用 SDL 窗口和 ImGui 上下文，bgfx 使用内嵌的 OpenGL ES 着色器。[Show](../src/player/show.cc) 和 [PreparedShow](../src/player/scene_upload.cc) 负责舞台、镜头、角色、物理、歌词和首帧预热。
- [媒体层](../src/media/media.cc) 复用 stb_vorbis 与 SDL 音频。播放器直接索引 CPK 内的 USM，在工作线程用 libvpx 软件解码 VP9。[视频管线](../src/pipeline/video.cc) 将 I420 三个平面上传到 GPU，和桌面端共用色彩转换、定位和图层合成逻辑。无需解包或转码。
- 应用进入后台时停止演出并释放相关 GPU 资源。恢复前台后重新挂载，回到所选菜单，保留已保存的选曲，暂不续播。游戏偏好、成绩和日志写入应用私有目录。
- SDL3 通过公开的窗口属性提供 `ANativeWindow`。宿主在属性锁内获取独立引用，关闭 bgfx 后释放。快速切换前后台时，即使 SDL 合并了暂停和恢复事件，宿主和播放器仍会检查窗口是否被替换。原有的私有结构适配文件 `sdl_surface.c` 已移除。

## 玩家怎样放置和选择文件

把自己的原包放在同一目录，例如 `/sdcard/DIVA`。首次启动点“选择游戏目录”，系统选择器会尝试定位到内置存储的 `DIVA` 文件夹。选中直接包含原包的目录并授权，就能同时读取主包、地区包和 DLC。之后可从 ImGui 曲库的“文件 → 选择游戏目录”改选其他目录。

| 文件 | 处理方式 |
| --- | --- |
| `diva_main.cpk` | 必需。读取包目录，检查能否打开 `rom/pv_db.txt` 并建立曲库 |
| `diva_main_region.cpk` | 实测版本的曲目表在这里，请和主包一起放入目录 |
| `diva_dlc00.cpk`、`diva_dlc00_region.cpk` | 建议成对放置。关闭 DLC 时仅记录是否存在，不打开包 |

文件位置要符合 [Android 11 起的目录选择限制](https://developer.android.com/about/versions/11/privacy/storage#document-access-restrictions)。避开存储卷根目录、`Download` 根目录、`Android/data` 和 `Android/obb`。

## 触屏操作

- **游戏菜单**　点标题画面，选择“节奏游戏”。点歌曲，再点选中的曲目或大封面。用开始按钮两边的箭头选择“PV 鉴赏”，点中间开始。首次启动默认选择鉴赏模式。
- **ImGui 曲库**　在标题页右下角或主菜单左下角点击“ImGui”。点表头排序，滑动列表浏览，单击选中，双击播放。列表和封面网格共用右侧栏，可选难度、播放 MV、开始节奏游戏或练习。软键盘挤占大部分高度时，侧栏暂时收起。底部“游戏菜单 F7”可回到原版选曲画面。
- **节奏游戏和练习**　左右两组按键均按上、右、下、左排列。按住可保持音符，两根摇杆可独立全向拨动。横向滑动，纵向输入上下音符，斜向可同时触发两路。点右上角暂停。切换到手柄操作后，触摸屏幕可重新显示控件。部分系统会拦截三指手势。详见[手柄和触屏演奏](usage.md#手柄和触屏演奏)。
- **虚拟手柄振动**　在 ImGui 曲库的「设置」菜单中开关。默认关闭，开启后每次新输入触发手机马达短振，持续按住不会重复振动。使用 SDL Haptic 的 Android 系统振动设备，与实体手柄振动设置相互独立。
- **播放 MV**　点画面暂停，再点继续。系统返回键退出到选曲页。自然播放结束后可选“重开”或“返回曲目选择”。
- **性能看板**　暂停 MV，点右下角“调试”，在“性能”页勾选“MV 性能看板”。关闭调试窗口，点画面继续播放，左上角仍会显示 [FPS 和 1% Low](usage.md#mv-性能看板)。
- **渲染分辨率**　进入游戏菜单的“选项 → 扩展设置与 DLC”，点“渲染分辨率”一行的左侧降低或右侧提高，再点右下方“保存”。也可在 ImGui 的“设置 → 设置与键位 → 画面与语言”拖动滑块，点“完成”。两处共用同一个值，范围为 50%–100%。首次安装默认 100%，升级保留已保存的值。超采样为 1x 时，100% 对应 16:9 游戏画面的原生像素。降低分辨率只影响 3D 场景，菜单和字幕保留原输出尺寸。
- **语言和 DLC**　打开 ImGui 的“设置 → 设置与键位 → 画面与语言”，切换后点击“载入并保存”。只变更语言时复用当前只读包，切换 DLC 时重新枚举。

## 从选择目录到显示曲库

1. **选择和枚举。** Android 宿主用[系统文件选择器](https://developer.android.com/training/data-storage/shared/documents-files)的 `ACTION_OPEN_DOCUMENT_TREE` 获取目录 URI。用 [DocumentsContract](https://developer.android.com/reference/android/provider/DocumentsContract) 在后台查询直接子项，按显示名识别四个包，按文档 ID 构造子项 URI。忽略无关文件，拒绝同一包名的多个候选。区分目录查询失败、缺包和已有包无法读取。
2. **打开包。** 用 [ContentResolver.openFileDescriptor](https://developer.android.com/reference/android/content/ContentResolver#openFileDescriptor(android.net.Uri,%20java.lang.String)) 以 `"r"` 打开启用的包。Kotlin 在同步 JNI 调用期间持有 [ParcelFileDescriptor](https://developer.android.com/reference/android/os/ParcelFileDescriptor)，C++ 在返回前用 `dup` 复制描述符并交给 RAII 对象管理，Kotlin 随后关闭原件。复制描述符不会复制文件内容。
3. **验证随机读取。** 对每包核实 64 位长度，试读包头和末尾。只读描述符可能是管道，不能仅凭打开成功就判定可挂载。无法确定长度或不支持按偏移读取时，请将游戏包放到本机存储或 SD 卡的普通文件夹后重新选择。损坏或截断时显示具体包名。
4. **建立曲库。** C++ 通过 `pread` 按需读取，继续使用现有 CPK 索引、分页、语言路由和 `AssetInput`。读每一页无需回调 Kotlin。后台完成挂载后进入游戏菜单或 ImGui 曲库，按需读取可见曲目的封面。
5. **保存和恢复。** 曲库验证成功后，按系统实际授予的读权限调用 `takePersistableUriPermission`，将目录 URI 保存在 Android 私有设置中。语言、DLC 和选曲由共用的 `preferences.json` 保存。若不能持久授权，本次可用，下次需重选。重启时重新枚举和打开，授权丢失或存储离线时可重试或重新选择目录。换库取消或失败保留原选择，成功后释放不再使用的旧授权。

Android 每包保留最多 16 MiB 缓存页。桌面 `romPath` 继续使用真实路径。

## 回归检查

以下真机结果采自 SDL2 版本。SDL3 的构建、验证范围和待测步骤见[迁移记录](sdl3.md)。

- 在 macOS 或 Linux 核心构建目录下运行 `bin/asset_io_test --cpk /path/to/game`。对同一份原包比较磁盘路径与描述符挂载的曲号、标题、谱面数量、语言视图及重挂后的游标。
- Android 15 ARM64 实测通过[预设的 12 项核心测试](cross-platform.md#android-arm64-核心)。
- 小米 12S Pro 实测 SDL2、bgfx OpenGL ES 3.0 和 ImGui 1.91.9b。覆盖安装后可恢复原目录，已检查重新选择与取消、后台恢复、滑动、表头排序、软键盘搜索、简体中文与英语切换。该套原包关闭 DLC 时为两包 181 首，开启后为四包 254 首。
- 从游戏菜单启动 PV001，验证 3D 画面、歌词、44.1 kHz 音频、自然播完及返回选曲。另从 ImGui 搜索并双击 PV600，验证暂停、继续和后台重建。小米 12S Pro 的若干 SurfaceFlinger 呈帧采样约为 60 帧/秒，未测整曲最低帧率。
- 小米 12S Pro 横屏播放 PV044 时，屏幕为 2400×1080，SDL 窗口为 2319×1080。渲染分辨率 100%、超采样 1x 时，3D 渲染目标和 16:9 输出视口均为 1920×1080。
- VP9 回归可从 ImGui 搜索 PV429，暂停后进入调试页核对 10 秒时的视频帧为 599，快进再回退应恢复相同画面。PV203 用于验证 1080p 纯视频和字幕。PV268 用于检查 3D 角色与视频背景合成，35.6333 秒至 35.6500 秒应从第 2135 帧切到第 2136 帧。三首均已在小米 12S Pro 上验证。
- PV060 练习模式实测双指同时按键、逐指松开、双摇杆纵向和斜向拨动、反向与回中、手机振动开关、按住时暂停、恢复和返回选曲。确认触摸能进入成绩判定，MV 和暂停页不显示屏幕手柄。
- 后续仍需验证可移动存储拔出、授权撤销、非随机读取来源与设备重启后的恢复。解包版计划使用目录批量查询和按需打开文件，避免为每个小文件长期持有描述符。
