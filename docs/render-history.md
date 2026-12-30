# 渲染与测光历史复核

2026-12-30，Windows MinGW Release，基于 `f1fd970` 的工作树。**D3D11 的 22 个样本与 v0.1.0 发行版逐槽测光、渲染通道和提交时钟完全一致。** 18 张末帧 RGB 完全相同，其余 4 张共 136 个像素有差异，单通道最大差 1。与原版游戏相比，仍有近景、方格和阴影画面差异。D3D12 首轮有一次截图失败，另起目录复跑 9 点成功。

本次使用本机已有的原版抓帧、录屏和数值记录。以下工作树截图采集于 KKdLib 文件接口移植之前，程序副本保留在本机 `build-tmp/history-review/d3d11/`。另见[模组资源与相位](resource-history.md)、[DSC 指令覆盖](dsc-history.md)、[连续物理与切场](physics-history.md)。PV604 的证据见物理复核。

## 三组对照与适用范围

| 比较对象 | 要回答的问题 | 样本与证据 |
| --- | --- | --- |
| `win-x64-0.1.0` 与 `build-deps/bin` | 工作树相对发行版有无回归 | D3D11，程序 SHA-256 前 16 位分别为 `47c7d8455b3e4d1c`、`3f7e42c9b027ea0b`。完整散列见 `v010.log`、`exposure.log` |
| 历史 AnyDIVA 与当前工作树，各自对原版游戏 | 既有差距如何变化 | 曝光使用 `../divamegamix/render/exposure/summary.csv` 的 0.9.31 启动器和原版图。阴影使用 0.9.2 目录的独立配对表 |
| 当前工作树的 D3D11 与 D3D12 | 特定后端能否按同一时钟生成同一画面 | 9 个共同样本，保留第一次失败的目录。未覆盖其他平台、显卡或完整演出 |

以下文件名默认相对本机 `build-tmp/history-review/`。RGB MAE 是原分辨率下所有像素、三个通道的平均绝对差，范围 0–255，忽略 alpha。差异像素按任一通道不同计一次。E 为实际曝光乘数，百分比为相对原版 E 的变化。各样本等权，不用 RGB 平均值替代逐像素比较。

## PV269、PV413 近景与曝光

PV269 用 NORMAL、FT 和 MIK:001，PV413 用 HARD、FT/MM 和 MIK:001、LUK:001。均为普通分支、1920×1080、关闭 MSAA 和歌词、`--meter-hz 0`，除 p05 外关闭 AET。只提取历史命令记录中的 `--frame-times` 数值，保留其中的合成预热和实测时刻，未用推测的前拍替代。每个版本各回放 2,754 拍，每个窗口保存一张末帧及其 32 槽历史。不能据此断言所有中间画面都一致。

**对发行版。** 逐项核对 `times.csv` 和原始时间表，并逐字节比较末帧的 `.history.csv`、`.meter.csv`、`.passes.csv`，各 22/22 相同。`metrics.csv` 各字段在导出精度下也相同。解码 PNG 后，p03mm、s110ft、s194ft、s219ft 分别有 3、101、8、24 个像素不同。最大单图 MAE 为 0.00001656。见 `comparison-v010.csv`。

**对原版游戏。** 从原始 PNG 重新计算历史 0.9.31 和工作树各自对同一张原版图的误差，与两张指标表交叉检查。详见 `historical.csv` 和 `d3d11/metrics.csv`。

| 样本 | 点数 | RGB MAE，0.9.31 → 当前 | MAE 降低 | 平均绝对 E 偏差，0.9.31 → 当前 |
| --- | ---: | ---: | ---: | ---: |
| PV269 | 12 | 9.275 → 2.623 | 12 | 2.403% → 0.648% |
| PV413 | 10 | 5.410 → 4.067 | 6 | 2.192% → 0.560% |
| 合计 | 22 | 7.518 → 3.279 | 18 | 2.307% → 0.608% |

### PV413 硬切后的首批测光

原版相机在 14.28599 秒硬切。历史 0.9.31 在 p03 末帧仍有 FT 24 槽、MM 25 槽早于切点。当前两种画风均为 0 槽。按 [ExposureHistory::Schedule](../src/pipeline/exposure.h) 与[后处理](../src/pipeline/post.cc)，相机不连续会触发整行重填并清除该拍脸部测光点，之后恢复滚动采样。异步遮挡结果仍会轮转。

| 画风与末帧秒数 | 当前最早时刻 | 最早一拍保留槽数与值 | 原版最常见值及槽数 | E 偏差，0.9.31 → 当前 | 全屏 MAE，0.9.31 → 当前 |
| --- | ---: | --- | --- | ---: | ---: |
| FT 14.458140 | 14.291595 | 25 × 0.812988 | 26 × 0.820313 | +8.456% → +0.868% | 7.343 → 1.946 |
| MM 14.458710 | 14.324860 | 27 × 0.912109 | 27 × 0.906738 | +8.816% → −0.517% | 6.743 → 0.975 |

原版 `post/slots.csv` 只提供槽值，无法直接确定写入时刻。FT 仍相差一槽。按 `../divamegamix/render/pv413/regions.csv` 的七个局部矩形逐一复算，两种画风各区 MAE 均降低。脸颊 FT 7.165 → 1.133、MM 4.410 → 0.327，额前发束 FT 8.670 → 0.934、MM 7.842 → 1.090。见 `closeup.csv`。

### PV269 方格与舞台屏幕

- s100ft 的 HDR 提交仍有 421 次。s140ft、s148ft 分别为 102、96 次。按 `lighting/grid269.csv` 中 `boxA` 方格投影框的并集计算，框内 MAE 分别从 53.066、29.747 降至 5.045、3.514。s140ft 的 E 仍低 3.787%，在 22 点中偏差最大，输出亮度 Y′ 却高 4.316 个码值。
- s175ft 保留一次舞台屏幕提交，全屏 MAE 从 32.095 降至 1.539。上述计数可核对过期图层与共享屏幕的边界，单凭提交数无法判断每张纹理内容。

## D3D12 首次截图失败与复跑

首次 p03ft、p03mm 成功，随后 p02ft 的 `run.log` 报 `Invalid screenshot format`，保存 0 张，退出码 1。两次 `times.csv` 字节一致，请求均为 1920×1080。失败时 `d3d12/p02ft` 记录的 HDR 是 1856×1040，最终 `Scene to backbuffer` 为 **1847×1039**。复跑 `d3d12-retry/p02ft` 分别为 1920×1088、1920×1080。两次有效曝光为 1.62647 和 1.62636。失败样本没有可供比较的图像。

[截图回调](../src/pipeline/render.cc) 对空数据、宽高、行距、缓冲长度和像素格式使用同一条错误消息。现有证据能确认尺寸发生变化，具体触发条件仍待记录。复跑的 p03ft/mm、p02ft/mm、p04ft、s100ft、s140ft、s148ft、s175ft 合计 1,131 拍，与当前 D3D11 的时钟、渲染通道、测光及历史均一致。9 张末帧合计 249 个像素不同，单通道最大差 1。见 `comparison-d3d12-retry.csv`。首轮两个成功点与复跑重叠，未重复计数。

## PV219、PV268 阴影

按 `releases/win-x64-0.9.2/checks/gpu-154132/paired.csv` 的时刻、场景和画风重放 30 个独立采样点。EXTREME、普通分支、2560×1440、MSAA 关闭，MM 的 2048 档启用 `--mm-sss`。逐张核对时间、舞台和投影批次，检查深度、两次高斯、四分之一尺寸的最小值与腐蚀、固定 512 遮罩以及后续 SSS、HDR 和色调映射的次序。投影提交数与原版匹配由 11/30 变为 30/30，所有阴影尺寸通过。见 `shadow/gpu-shadows-frames.csv`。

| 画风及阴影边长 | 构成 | 对原版整图 MAE，配对表旧图 → 当前 |
| --- | --- | ---: |
| FT 2048 | PV219 21 张 | 30.854 → 6.838 |
| MM 1024 | PV219 4 张，PV268 2 张 | 54.258 → 13.194 |
| MM 2048 | PV268 3 张 | 28.217 → 19.578 |
| 合计 | 29 张降低，1 张持平（抓帧 13310） | 35.271 → 9.383 |

剩余误差最大的三张为 14761、17617、33738，整图 MAE 分别为 29.016、28.150、27.911。指标包含角色、相机与全屏后处理。当前日志没有直接读回阴影图或光向量，配对表中的历史角误差不能当作现版实测。

## 连续播放的透明层与光束

PV637 和 PV272 各录 MM、FT 两条 60 Hz 短序列。144 张逐帧记录的 32 槽均齐全，按时间非递减且没有未来时刻。不透明、透明、色调映射按序提交，MM 的 NPR 边缘与合成位于不透明和透明之间。证据见 `continuous.csv`。

**PV637，第 2598–2612 帧。** 2560×1440，从 43.3 秒连续播放。第 2605 帧的花瓣中部和上部，以局部中位亮度的 70% 为暗点界限，两个区域、两种画风的暗点比例均为 0%，低于 0.2% 阈值。左袖 MM 3.642%、FT 3.491%，关闭演员的独立对照为 38.730%。另在 43.416667 秒单点采集七组 MM 分层图。关闭舞台使花瓣中心 MAE 达 74.962，关闭 AET 时该区 MAE 为 0，左侧近白由 13.874% 降至 0%。花瓣遮挡与前景白光可分别定位。关闭 Bloom 或同时关闭 Bloom、Lens，中心 MAE 均为 38.484。见 `details.log`。

43.5 秒从第 20 场切入 21 场。两种画风的投影提交 117 → 28、透明提交 20 → 13。E 从 MM 1.23119、FT 1.05002 变为 0.947665。切入帧的 32 槽均为 43.5 秒，后两帧的不同时间数依次为 2、3，未保留上场时刻。

**PV272，第 5115–5171 帧。** 1280×720，从 85.25 秒开始，均处于第 48 场，投影提交每帧 28 次，透明提交 13–16 次。仅 MM 有同窗口的录屏对照。用左右舞台边缘独立复算 `build-tmp/review102/alignment.csv` 的 24 对，录屏帧 5843–5866 全部复现。相对“录屏帧号减 697”，12 对无偏移，2 对 −1 帧、9 对 +1 帧、1 对 +0.5 帧。末对重放前 55 拍后追加 86.1583333333 秒，调试记录确认第 5169.5 帧。

| 与同一录屏比较的均值 | 固定偏移 | 按历史轮廓配对 |
| --- | ---: | ---: |
| 整图 MAE | 11.270 | 7.833 |
| 右上光束区域 MAE | 5.517 | 5.029 |
| 区域 RGB 均值的三通道平均绝对差 | 4.155 | 3.926 |

光束矩形为 `x=[790,1120), y=[34,200)`。旧扫描图配对后区域均色差为 6.297，当前 17/24 对低于旧值。当前配对后区域 MAE 在 5859 仍达 9.248，均色差在 5861 达 9.004。录屏 5854、5855 分别对应 5157、5159，不能将后者直接标为 5158。配对用于离线校验，录屏压缩、曝光历史与光束材质仍会共同影响像素差。见 `beam.csv`。

## 原版时钟下的模组末帧

使用原版 `camera_angles/player_windows/*.csv` 时钟和本机 CPK 挂载，HARD、中文、1280×720，PV1158 用 MM 和标准阵容，PV800 用 FT。与 `win-x64-0.10.20/checks/movie/` 归档 PNG 对照。四个窗口共验证 579 拍，**只保存四张末帧**，其 RGB 均逐像素相同。这验证了旧版输出可复现，原版相位误差另见[资源复核](resource-history.md)。见 `clock.csv`。

| 窗口 | PV | 拍数 | 末帧秒数 |
| --- | ---: | ---: | ---: |
| phone | 1158 | 154 | 28.872283 |
| wipe | 1158 | 66 | 53.244316 |
| late | 1158 | 132 | 192.257644 |
| stage | 800 | 227 | 3.990714 |

## 归档移植后的复测

KKdLib 改为借用只读资源流后，另用 D3D11 复测了 p03ft、p03mm、p02ft、p02mm、p04ft、s100ft、s140ft、s148ft、s175ft。新程序 SHA-256 前 16 位为 `7cb8ef33aea438b3`，记录位于 `portable/`、`portable.log` 和 `portable-compare.csv`。

与移植前同一后端的 9 张末帧相比，逐槽历史、测光和通道表全部逐字节相同。8 张图 RGB 完全一致，p03mm 仅 3 个像素不同，单通道最多相差 1。CSV 中 MAE 保留六位小数，极小的差异会显示为 0。该项只检查移植对所选镜头的影响。

## 后续优先级

1. 先追踪 D3D12 截图失败。记录窗口和交换链尺寸变化，以及回调收到的实际格式、行距和字节数，交叉复测原尺寸与非对齐宽度。复跑成功仍需保留失败记录。
2. 补齐 PV413 的实际前拍时钟和机位。p02ft 的当前 MAE 最高，为 11.438。较 0.9.31 增大的四点为 p04ft +1.252、p01ft +0.253、p01mm +0.136、p05ft +0.104。p04ft 与 p01mm 的 E 仅偏 −0.018% 和 −0.126%，应先查几何、发束与材质的同帧差异，再评估曝光调整。
3. 针对 s140ft 单独查舞台屏幕与测光。对阴影残差最大的三帧补同钟的深度、遮罩和接收材质对照。对 PV272 5859–5861 需补原始帧与光束通道，避免从录屏色差推导全局补偿。

## 本机复现

从 AnyDIVA 根目录执行。历史 ROM、游戏安装、配对图、录屏和以下 Python 诊断脚本是本机研发资料，未随源码分发。脚本需要 Pillow、NumPy，轮廓配对另需 SciPy。已有 `build-deps` 的 `reference` 组通过 30/30，详见 `refs.log`。仅复算现有抓帧可执行以下命令。

```powershell
$r = 'build-tmp/history-review'
python -B tests/pipeline/verify_exposure_run.py "$r/d3d11" "$r/v010" "$r/d3d12-retry" --csv "$r/verified-backends.csv"
python -B tests/pipeline/gpu_shadows.py --current "$r/shadow" --output "$r/shadow"
python -B tests/pipeline/beam_alignment.py --source build-tmp/review102 --output "$r/alignment-recheck.csv"
python -B "$r/measure.py"
python -B "$r/compare_review.py"
python -B "$r/review_details.py"
```

如需重新抓取，以下命令写到单独的新目录。先核对本地 `replay.ps1` 中的游戏安装路径和相邻 ROM。四组回放按各目录的 `args.json` 留存参数。半帧单独保留相同预热。D3D12 命令重放复跑的九点。

```powershell
$out = 'build-tmp/history-review-next'
$exe = 'build-deps/bin/AnyDIVA.exe'
New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
Copy-Item build-tmp/history-review/replay.ps1 $out
python -B tests/pipeline/exposure_frames.py "$out/v010" --exe win-x64-0.1.0/AnyDIVA.exe
python -B tests/pipeline/exposure_frames.py "$out/d3d11" --exe $exe
python -B tests/pipeline/exposure_frames.py "$out/d3d12-retry" --exe $exe --backend d3d12 --only p03ft p03mm p02ft p02mm p04ft s100ft s140ft s148ft s175ft
& "$out/replay.ps1"
$times = @(0..54 | ForEach-Object { (85.25 + $_ / 60.0).ToString('R', [CultureInfo]::InvariantCulture) }) + '86.1583333333'
& $exe --rom ../Steam_DLC/rom --pv 272 --difficulty extreme --branch normal --style mm --backend d3d11 --mute --clean --msaa 0 --resolution 1280x720 --meter-hz 0 --frame-times ($times -join ',') --output "$out/half"
```
