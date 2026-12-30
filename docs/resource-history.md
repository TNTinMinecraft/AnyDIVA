# PV1158 与 PV800 资源和动画时序复核

2026-12-30，用 Windows MinGW 的 `build-deps` 当前静态库重编本机 CPU 探针，回放已有原版数值记录。**两首曲目的时序都能复现，未发现需要按歌曲补偏移的依据。** PV800 仍有少量图案跳变与原版观测不一致。以下误差为提交绘制前的数值，不能据此判断最终画面的像素、透明混合或光照是否一致。

## 挂载与对照条件

本机 Steam 资源，DLC 开启，HARD，分支 1。用 [Rom::Open](../src/resources/rom.cc)、`Song::ForChart` 和 `AssetSource` 查询实际命中的路径。只读数据和配置，不运行模组 DLL。开模组时 517 首，关模组时 254 首。关闭后两个 PV 均不存在，镜头兼容控制同时关闭。以下路径相对各模组的 `rom/`。

| 曲目 | 命中来源 | 关键资源 |
| --- | --- | --- |
| PV1158 | EdenEditPVPack | `script/pv_1158_hard.dsc`、`add_param/pv_1158.adp`、`2d/spr_sel_pv1158.farc` |
| PV1158 | CameraSetterMM+ 组件目录 | `CameraSetterMM+.ini`。自动模式，`old_address=0`，目标阈值 5°，演员阈值 11.8° |
| PV800 | X Song Pack | `script/pv_800_hard.dsc`、`objset/stgpv800.farc`、`auth_3d/EFFSTGPV800.farc`、`movie/pvstg_800.usm` |

## PV1158 手机镜头

HARD 场表有 100 次切换。第 2、1 场分别使用 DLC 的天空和黑色背景图集，第 3 场黄色背景来自 EdenProject_Core。27.140320 秒切入第 2 场，29.640320 秒转第 1 场，30.473650 秒又转第 3 场。背景改变时角色黑灯仍保持，直到 37.073650 秒进入 EdenProject_Core 的 `STGNS096`。背景图集与角色剪影需分开判断。

[模组计划](../src/resources/mod_plan.cc)按启用顺序定位 INI，[配置解析](../src/resources/camera_settings.cc)读取自动模式和阈值。[主视口](../src/player/composition.cc)取相机和各槽腹部位置，[CameraAngles](../src/scene/camera_angles.cc)比较目标仰角及两拍前的演员仰角。两者都严格超过阈值才触发。**第三槽退出与共享黑灯解除是两个事件。** 前两槽自身未命中，但角色颜色开关一直开启，因此也受共享灯影响。切换灯组才清除黑灯，后续角色颜色指令仍可覆盖单槽开关。

本曲 HARD 的音乐时钟等于 DSC 秒减 2.793。表中实测列是原版 `pv1158_style1_run3.csv` 首次观察到该状态的时刻。60 Hz 列从脚本零点重建，两者采样节奏不同。

| 事件 | 原版 DSC 秒 | 原版音乐秒 | 当前 60 Hz 重建音乐秒 |
| --- | ---: | ---: | ---: |
| 第三槽命中、共享黑灯开启 | 29.941738 | 27.148738 | 27.140333 |
| 第三槽退出、黑灯仍保持 | 32.594962 | 29.801962 | 29.657000 |
| 换灯后恢复 | 39.902106 | 37.109106 | 37.073667 |

- 原版第二轮共 8,829 个观测，第三槽命中 122 次，退出后仍有 330 次黑灯。以同一原始记录中的当前、上一拍、两拍前腹部坐标判定，分别错 2、1、0 次。第一轮的开关采集步幅错误，已排除它的开关列。
- 将原版时钟输入当前演员骨架，在 DSC 29.941–33.000 秒窗口按间隔估算漏采拍。第二轮第三槽开关 **139/139** 一致，腹部位置平均误差 0.1558 毫米，最大 0.2379 毫米。按绝对时刻单独取姿态有 9 次开关偏差。第一轮只比位置，129 次平均误差 0.00428 毫米。
- 用相同模组分别挂载 CPK、解包 ROM、解包 ROM 配标准造型，FT 和 MM 各重建 12,780 拍。同画风三份表逐字节一致。与旧录屏可判读的标签相比，FT 78/78、MM 80/80 相符。该统计沿用历史标签，未重测录屏像素。
- 60 Hz 网格上第三槽命中 151 拍，其中 150 拍已隐藏。第一拍音乐时间 27.140333 秒，略早于 `EDIT_DISP 0` 的 27.140340 秒。只采可见演员会丢失后续状态。35.09 秒附近第三槽已退出但仍见黑灯，第二次手机镜头约 97 秒未触发。

另用 `pv1158_edit_phase_2.csv` 单独复核 [EDIT_EFFECT](../src/sprites/titles.cc)。演出内 12,536 条槽号全部匹配，4,634 个有对象帧的观测中，顺播和保留历史回看完全一致。相对原版的平均相位误差为 0.002800 帧，峰值 0.020325 帧。清空历史后的平均误差为 0.134385 帧。这个指标只衡量编辑特效，不能代替上述剪影开关检查。

## PV800 舞台贴图

HARD 的音乐起点为 0，脚本含 139 次切场。以 `stage-live-20261229-211812.csv` 的脚本纳秒分组，排除脚本秒与纳秒差达到 0.1 毫秒的残缺记录，保留 9,889 个时刻。每个时刻仅推进一次 [StageClock](../src/scene/stage_clock.cc)。连续场次保留的动画 UID 继续播放，离场再进入则重新起播。按 240 帧周期内的最短距离比较，每个时刻取最小活动 UID。

| 输入路径 | 平均相位误差（帧） | 最大误差（帧） |
| --- | ---: | ---: |
| 无历史，60 Hz 重建 | 0.691015 | 1.386154 |
| 每组首条舞台记录的实测步长 M | 0.018685 | 0.274200 |
| 同一纳秒有机位记录时改取它的 M | 0.001896 | 0.021607 |

两套实测步长各自回看都与顺播逐拍相等。机位表命中 7,933 个时刻，仅 7 个 M 不同。这个交叉对照说明结果对采样先后敏感，不能把机位表视为更精确的真值。另以等距 60 Hz 比较 12,488 个时刻，顺播与独立定位一致。

[StageScene::Sample](../src/scene/scene.cc) 实测载入 142 个批次、72 个图像、33 个相关批次，场景警告为 0。将 `textures-live-20261229-211812.csv` 的 50,934 行按 UID、对象名、纹理槽和可见性匹配。排除 10 条不完整记录、1,628 条不可见节点和 1,440 条反射副本未绑定的副图轨道，剩余 47,856 条。普通 A 屏的 STAGE 材质绑定 572217 和 572218，反射副本 BLINN 只绑定 572217。

| 时钟条件 | 图案不一致 / 16,996 | UV 最大偏差 / 30,860 项 |
| --- | ---: | ---: |
| 直接给定原版对象局部帧，只核对采样与绑定 | 0 | 0.000001431 |
| 从头积分舞台表 M | 169 | 0.004590 |
| 同纳秒交叉取机位表 M | 14 | 0.000362 |

交叉对照剩余 14 条图案差涉及 12 个时刻。其中 13 条相差 1 个索引，另一条在 36.722906 秒、局部帧 119.994270，纹理 572164 的观测为 29，重建为 0。跨过重复键会使图案回绕，不能把索引差 29 解释为动画落后 29 帧。下一次应在这个边界同步采集同一呈现拍的步长、对象帧、索引和 UV。

另在 145.133330 秒确认 `MOVIE_PLAY 1` 和 `MOVIE_DISP 2`。约 170 秒的视频屏幕需要单独核对视频时钟与相机变焦，本次六组图案和 UV 统计未覆盖视频解码。

## 本地复验路径

在 AnyDIVA 根目录，原始数值表位于 `../divamegamix/render/camera_angles/` 和 `../divamegamix/render/stage_uv/`。本次独立输出在 `build-tmp/history-assets/`。以下探针和测量表是本机研发资料，不随源码分发。

1. 以 `build-deps/libdiva_core.a`、`build-deps/libdiva_archive.a` 和 `build-deps/_deps/libdeflate-build/libdeflate.a` 重链 `build-tmp/anchor120/timeline.cc`、`camera_angles/replay/replayall.cc`、`build-tmp/effect121/seek_probe.cc`、`build-tmp/stage121/probe.cc` 和 `build-tmp/texture121/track_probe.cc`。所有探针使用 `src/` 当前头文件，未运行旧版二进制。
2. 当前来源见 `sources.log` 和 `stock.log`。附加场次详情取自 `trace-current.txt`。旧的 `pv1158-118/trace.cc` 原样重编在遍历首场时退出，隔离副本改为常量引用遍历再显式复制字段行后通过。来源和图集另以独立查询复核，正式源码未作修改。
3. 按 `camera_angles/replay/MEASURED.md` 准备输入和比对结果。检查 `measured-errors.csv`、`intervals.csv` 和 `recording-check.csv`。原始开关记录可用 `camera_angles/verify_live.py` 校验。
4. 按 `build-tmp/effect121/README.md`、`build-tmp/stage121/README.md` 和 `build-tmp/texture121/README.md` 重放。当前 `effect-summary.csv`、`stage-report.csv`、`metrics.csv` 与历史 `win-x64-0.10.21/checks/phase/` 下的 `effect.csv`、`stage.csv`、`textures.csv` 分别通过 SHA-256 一致性检查。跨表诊断另见 `cross-report.csv`、`errors.csv` 和 `skipped.csv`。
