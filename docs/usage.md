# 操作与配置

[返回首页](../README.md)

## 资源与存档

未使用目录选择器时，资源路径按以下顺序选择。命令行指定的路径无效时，程序向控制台报告错误。确认数据目录可用后，运行错误也会写入其中的 `AnyDIVA.log`。

1. 命令行 `--cpk` 指向含 `diva_main.cpk` 的目录，或 `--rom` 指向含 `pv_db.txt` 的解包目录。
2. 数据目录内 `preferences.json` 中的非空 `romPath`。
3. 可执行文件所在目录中的游戏包或 `rom` 子目录。macOS 应用包中该目录为 `AnyDIVA.app/Contents/MacOS`。

双击 macOS 应用首次启动时，如果找不到资源，程序会打开系统目录选择器。选择含 `diva_main.cpk` 的文件夹即可。选择器会尝试定位 CrossOver 的默认 Steam 容器和本机 Steam 目录。其他安装位置可按 ⌘⇧G 输入路径。已保存的目录失效时，可以重新选择。取消会直接退出，保留原配置。

要主动换库，可在仓库根目录执行以下命令。正常退出后保存新路径。脚本检查和显式传入 `--cpk` 或 `--rom` 的命令不会自动弹窗。

```sh
./out/macos/AnyDIVA.app/Contents/MacOS/AnyDIVA --choose-rom
```

Windows 和 Linux 默认使用程序所在目录保存数据，macOS 默认使用 `~/Library/Application Support/AnyDIVA`。可用 `--data-dir PATH` 指定独立目录，请将它放在 ROM 之外。默认报告目录是该目录下的 `checks/`，`--output PATH` 只覆盖报告位置。

首次配置可将[示例](../preferences.example.json)复制到数据目录并改名为 `preferences.json`。配置中的相对资源路径从安装目录计算，命令行相对路径从工作目录计算。切换数据目录时，若要延续原有设置、成绩和自绘图案，请在退出后将 `preferences.json`、`rhythm-scores.json` 和 `shirts/` 一起复制过去。

## 语言、DLC 与模组

`--lang` 支持日语 `base`、简体中文 `cn`、繁体中文 `tw`、英语 `en`、韩语 `kr`、法语 `fr`、德语 `ge`、意大利语 `it` 和西班牙语 `sp`。

在设置的「画面与语言」页更改语言和 DLC 开关，选择「载入并保存」即可重载曲库。关闭 DLC 后会隐藏缺少必要资源的歌曲，重新启用后恢复。已合并的解包资源无法按 DLC 拆分。

`--mods` 指定模组父目录。默认读取游戏根目录的 `config.toml`。启用的模组可以覆盖本体资源，程序不执行模组 DLL 或脚本。修改模组文件和加载顺序后请重启程序。

在仓库根目录用 PowerShell 运行以下命令，可检查资源覆盖来源。

```powershell
$game = 'D:\Games\DIVA'
.\win-x64\AnyDIVA.exe --cpk "$game" --mods "$game\mods" --probe
.\win-x64\AnyDIVA.exe --cpk "$game" --where rom/pv_db.txt
.\win-x64\AnyDIVA.exe --cpk "$game" --no-mods --where rom/pv_db.txt
```

## 渲染分辨率

在 ImGui 的「设置 → 设置与键位 → 画面与语言」中调整「渲染分辨率」，选择「完成」保存。游戏菜单的「选项 → 扩展设置与 DLC」也可调整同一项。偏好文件中的 `renderPercent` 取值为 50–100，默认 100。

渲染分辨率按 16:9 游戏画面的宽高分别计算。设为 100% 且超采样为 1x 时，3D 场景与输出像素一一对应。降低百分比可以减轻 GPU 负载，菜单和字幕保持原分辨率。F5 可独立调节超采样倍率。

## 操作

| 场景 | 按键 |
| --- | --- |
| 曲库 | Ctrl+F 搜索，F7 切换 ROM 菜单与 ImGui，R 打开自定义 |
| 演奏 | △ W / I，○ D / L，× S / K，□ A / J |
| 滑动 | 左滑 Q / R / U / ←，右滑 E / Y / O / → |
| 演奏暂停 | Esc 或空格暂停，空格继续，R 重试 |
| MV | 空格暂停或继续，← → 跳转 5 秒，C 切换镜头，L 切换歌词，H 隐藏控制栏 |
| Live 换装 | F3 选人，F4 选服装，Tab 切换演出位置，F3 应用，Esc 取消 |
| 显示 | F2 切换 MM / FT，F5 切换超采样倍率，F6 切换抗锯齿，F11 全屏 |
| 调试 | F1 打开调试窗口，F8 导出截图与调试数据 |

## macOS 整曲播放检查

已保存游戏目录时，从仓库根目录运行以下命令可全屏播放完整的 PV001 并检查音画同步。默认使用演出音量和屏幕实际倍率。去掉 `--fullscreen` 可在普通窗口中测量。加 `--mute` 可保留音频时钟并静音，加 `--test-scale 2` 可在 1× 屏幕上检查双倍像素渲染。

```sh
trace="$(mktemp -d "$PWD/out/macos/trace.XXXXXXXX")"
./out/macos/AnyDIVA.app/Contents/MacOS/AnyDIVA --pv 1 --backend metal \
  --fullscreen --trace-sync --no-mods --output "$trace" &&
python3 -B tests/media/playback_sync.py "$trace/playback.csv" --json "$trace/sync.json"
```

整曲检查期间切换应用不会暂停播放，按 Esc 可中止。自然结束后才会写入时间记录，报告不含音视频内容。指标含义见[整曲音画同步](cross-platform.md#整曲音画同步)。

如需核对菜单定位，可运行以下命令。程序会显示真实的游戏菜单，在桌面全屏和还原窗口时分别检查换装、节奏游戏、画风和返回按钮。检查通过程序内的 SDL 事件完成，不移动系统指针或写入偏好。可加 `--test-scale 2` 复测双倍像素。

```sh
./out/macos/AnyDIVA.app/Contents/MacOS/AnyDIVA --backend metal --no-mods --check-fullscreen-menu
```
