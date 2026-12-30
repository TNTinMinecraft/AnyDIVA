# 操作与配置

[返回首页](../README.md)

## 资源与存档

资源路径按以下顺序选择。指定的路径无效时，程序向控制台报告错误。确认数据目录可用后，运行错误也会写入其中的 `AnyDIVA.log`。

1. 命令行 `--cpk` 指向含 `diva_main.cpk` 的目录，或 `--rom` 指向含 `pv_db.txt` 的解包目录。
2. 数据目录内 `preferences.json` 中的非空 `romPath`。
3. EXE 所在目录中的游戏包或 `rom` 子目录。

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
