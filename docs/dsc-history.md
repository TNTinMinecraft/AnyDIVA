# DSC 资源与渲染指令复核

本次使用 0.1.0 工作树的 Windows 构建，对解包 ROM 和本机模组目录分别扫描。原版指令计数与历史资料一致。**模组中有 18 条非零过渡的 BLOOM 被当前播放器跳过**，另有 5 种原版未出现的指令可以用模组样本继续核对。

## 样本与历史基线

| 输入 | 文件数 | 原始指令数 | 不同指令数 | 核对结果 |
| --- | ---: | ---: | ---: | --- |
| 解包 ROM | 1,061 | 2,906,535 | 86 | 两条分支均通过 TARGET 数量校验 |
| 模组目录中通过审计的脚本 | 862 | 2,367,288 | 81 | 另 3 份脚本的节奏目标数有差异，见下文 |
| 模组目录全部物理文件 | 865 | 2,375,616 | 81 | 按指令宽度独立计数，包含 3 份异常脚本 |

原版脚本逐文件 SHA-256 与本地历史资料 `divamegamix/dsc/data/scripts.csv` 的 1,061 条记录完全相同。按文件名和指令编号汇总的 28,105 组计数与 `file_ops.csv` 全部相符。本机旧输出 `build-tmp/dsc112/audit95/counts.csv`、`build-deps/dsc-coverage/counts.csv` 和本次重新生成的原版 `counts.csv` 的 SHA-256 均为 `dd23aa75d19292f8af3f9279380b9b76e85a560f6606841fb4fe6d5c60bb8971`。

本机指令表 `tests/resources/dsc_coverage.tsv` 的 107 种状态分为已接入 69、无原版样本 21、节奏 5、控制 4、原版空操作 4、上下文 3、部分实现 1。上下文三项为 5、29、33，仅选择演员，不能按名称推断阴影开关、高度和位置。应检查 39、86、90 的实际控制路径。

模组扫描按物理文件计数，包含未启用的包和同名覆盖文件，未应用挂载优先级。没有曲表元数据时，投影器按脚本推断编辑模式。下文的“已投影”仅表示至少一条有效分支接收了该指令，不能证明资源绑定成功或最终画面一致。

## 原版没有样本的 21 种指令

以下 5 种在本机模组中存在。位置为文件内的字节偏移，参数按十进制列出。前三行样例来自 `EdenEditPVPack/rom/script/pv_1127_extreme.dsc`，末两行来自 `EdenF2ndPack/rom/script/`。

| 指令 | 文件数 | 次数 | 已投影 | 可定位样例 |
| --- | ---: | ---: | ---: | --- |
| 44 EDIT_DISP | 78 | 4,260 | 4,260 | `0xac` 隐藏，`0x4c4` 显示 |
| 78 EDIT_EXPRESSION | 78 | 4,863 | 4,863 | `0x6a0`，参数 `1 100` |
| 80 EDIT_MOUTH_ANIM | 76 | 24,551 | 24,551 | `0x1d4c`，参数 `14 0` |
| 92 FOG | 9 | 327 | 0 | `pv_719_extreme.dsc` 的 `0xe664`，成功分支 `4 60 -1` |
| 100 SHIMMER | 3 | 60 | 0 | `pv_721_extreme.dsc` 的 `0x1868`，成功分支 `1 4 0` |

历史分派表 `divamegamix/dsc/data/operations.csv` 显示 16、92、100 在本版原程序共用只移动指令游标的入口。AnyDIVA 跳过参数与该记录一致。场景雾另由舞台参数控制。关联模组出现数值变化，不足以证明应启动额外雾效或热扰动。

另 16 种在两个目录都未发现。现阶段可确认的范围如下。

| 指令 | 证据与限制 |
| --- | --- |
| 10 FADEIN_FIELD、12 SET_CAMERA、15 HIDE_FIELD、16 MOVE_FIELD、17 FADEOUT_FIELD、35 EDIT_TARGET、45 EDIT_HAND_ANIM | 原版主分派跳过参数。[合成脚本](../tests/resources/edit_media_test.cc)验证游标对齐，不创建附加镜头、场次、手势或目标。 |
| 30 EDIT_FACE、36 EDIT_MOUTH、40 EDIT_EYELID | [表情测试](../tests/resources/edit_face_test.cc)覆盖新旧格式、映射和眼睑状态。缺少真实指令序列与原版连续表情对照。 |
| 46 AIM、60 CHARA_HEIGHT_ADJUST、77 EDIT_MOTION_LOOP | [动作测试](../tests/resources/edit_motion_test.cc)覆盖演员选择、根点高度补偿、隐藏时的循环与恢复。46 只选演员。 |
| 34 EDIT_LYRIC、82 EDIT_MODE_SELECT、102 MOVIE_CUT_CHG | [媒体测试](../tests/resources/edit_media_test.cc)覆盖歌词到期、模式门、双视频槽及缺失槽。缺少真实视频切换与画面同步样本。 |

唯一标为部分实现的 56 AUTO_BLINK 在原版 114 份脚本出现 2,212 次，其中启用 493 次、禁用 1,719 次。[眨眼求值器](../src/animation/auto_blink.h)按实际步长推进并保留六槽抽样顺序。[调度代码](../src/animation/motion_face.cc)使用曲号乘 6 作为本地种子。进入歌曲之前原进程已经消耗的随机数未知，无法保证每次闭眼都落在原版的同一拍。

## 当前渲染边界

**93 BLOOM 的非零过渡会整条丢失。** 原版的 60 次调用均为零时长，来自 PV710 四档谱面。模组中 324 次调用有 306 次投影成功。[投影条件](../src/resources/dsc_projection.cc)只接受第二参数为 0 的指令，[预设轨道](../src/scene/render_params.cc)又跳过未投影的记录，因此非零过渡连目标预设也不会写入。

| EdenF2ndPack 样例 | 分支 | 每档原始时刻（秒） | 参数 | 涉及指令 |
| --- | --- | --- | --- | ---: |
| PV721 | 普通 | 59.58333、126.60000、145.93333、184.45000 | `1 10`、`1 60`、`0 30`、`1 12` | 3 档 × 4 |
| PV764 | 公共 | 148.50000、148.96666 | `100 10`、`68 15` | 3 档 × 2 |

两曲均涉及 NORMAL、HARD、EXTREME。EXTREME 首个偏移分别为 `0x8e00` 和 `0xdad8`，两个脚本的 MUSIC_PLAY 原点均为 0。后续优先核对 PV764 连续两条指令之间的原版预设值、计时单位及中断行为。先确认时间单位，再决定插值方式。94 COLOR_COLLE 的 60 个原版样本也仅覆盖即时切换。

其他适合做连续对照的脚本位置如下。时间按 `(tick - music_tick) / 100000` 换算，需保留前后帧及历史状态。

| 样例 | 本次查到的指令 | 还需验证 |
| --- | --- | --- |
| PV091 EASY | 148.93333 到 153.80000 秒，106 PSE 的首参数依次为 700、800、900、1,000 | 比较连续曝光和硬切后的首帧，分别记录预设与实际测光 |
| PV732 EASY | 110.63333 秒，96 CHARA_ALPHA `0 200 20 2`，113.26666 秒恢复 | 原版 244 次中只有 PV728、PV732 共 8 次使用分类 2，分类 1 缺少原版样本 |
| PV733 EASY | 49.10000 秒，101 ITEM_ALPHA `1 650 0 0` | 16 个原版样本都在 PV733，全部为分类 0 |
| PV739 EASY | 7.80000 秒，97 AOTO_CAP `1` | 4 份原版脚本都只启用。98 MAN_CAP 共 220 次，需区分额外取景与主画面测光 |
| EdenEditPVPack PV1158 | 三档各 86 条 43 EDIT_EFFECT。首条原始时刻 12.76666 秒，EXTREME 音频时刻 9.91366 秒，HARD、NORMAL 为 9.97366 秒 | 跨难度有 60 毫秒时基差。该首条指令不能直接认定为手机剪影 |
| X Song Pack PV800 | 四档在 145.13333 秒依次发出 67 MOVIE_PLAY `1`、68 MOVIE_DISP `2` | 2 表示只更新纹理。需另查舞台 UV 轨道和屏幕绑定，不能据此判定动画相位 |

原版 67 MOVIE_PLAY 的 310 条中有 68 条参数为零，均被跳过，符合原版分派。76 EDIT_INSTRUMENT_ITEM 的 478 条原版样本全部为键 −1 的清除操作。模组中另有 19 份脚本共 63 条键 0 的请求，例如 `EdenEditPVPack/rom/script/pv_1345_easy.dsc` 的 `0x6dbc` 为 `0 1000`。是否激活还要核对演员槽和实际乐器资源。

## 模组审计退出码

本次 [dsc_coverage](../tests/resources/dsc_coverage.cc) 扫描模组目录返回 1。其 TARGET 预期数统计到文件尾，[节奏读取](../src/gameplay/rhythm.cc)在首条有效 PV_END 封组并停止。独立按历史 `dispatch.csv` 的现代指令参数宽度读取小端 32 位字，跳过版本头，按 `1 + argc` 逐条前进至 END。通过审计的 862 份脚本逐文件逐指令计数均与此方法相同。异常 3 份脚本两条分支的结果均如下。

| 物理文件 | 首个 PV_END 偏移 | 结束前 TARGET | 结束后 TARGET |
| --- | --- | ---: | ---: |
| EdenDarkPack PV1359 EXTREME | `0x12674` | 1,909 | 3 |
| EdenHighOctanePack PV1194 EXTREME | `0xc6f4` | 1,266 | 12 |
| EdenHighOctanePack PV1194 HARD | `0x9964` | 932 | 12 |

这三份文件共有 8,328 条原始指令，未贡献额外的无样本指令种类。审计应分别记录结束前可玩目标和结束后原始事件，保留异常数据供复核。

## 复现

从项目根目录运行[覆盖率检查](../tests/resources/dsc_coverage.cc)，将示例路径换成本机目录。第二次扫描只读本机模组文件，不执行插件。输出 CSV 只保留在本地。

```powershell
$rom = 'D:\Games\DIVA\rom'
$mods = 'D:\Games\DIVA\mods'
$ops = @(5,9,10,11,12,15,16,17,29,30,33,34,35,36,39,40,43,44,45,46,47,51,56,60,61,67,68,76,77,78,80,82,85,86,88,89,90,92,93,94,95,96,97,98,99,100,101,102,103,104,106)
.\build-deps\dsc_coverage.exe $rom build-tmp/history-dsc/rom @ops
.\build-deps\dsc_coverage.exe $mods build-tmp/history-dsc/mods @ops
```

本次另直接运行 `edit_media_test`、`edit_motion_test`、`edit_face_test`、`dsc_gaze_test`、`dsc_display_test`、`item_animation_test`、`render_params_test`，七项均返回 0。渲染参数测试覆盖 254 首曲目和 395,478 次采样。这些是 CPU 检查，未检验 GPU 输出像素。
