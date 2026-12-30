#ifndef ANYDIVA_SRC_MENU_SETTINGS_LAYOUT_H_
#define ANYDIVA_SRC_MENU_SETTINGS_LAYOUT_H_

#include <array>
#include <cstddef>

namespace anydiva::menu_settings {

// 枚举顺序就是方向键顺序，不写入存档。各分区的首行同时用作键盘翻页与鼠标点击的落点。
enum Setting {
  kStyle,
  kAa,
  kScale,
  kRenderPercent,
  kSamples,
  kFullscreen,
  kLanguage,
  kDlc,
  kPlayMode,
  kDifficulty,
  kBranch,
  kLyrics,
  kHitSound,
  kDim,
  kOffset,
  kArcadeOffset,
  kSongOffset,
  kAssist,
  kBgm,
  kSe,
  kHit,
  kStage,
  kTheme,
  kPreview,
  kSettingCount
};

enum Section { kGraphics, kRhythm, kAudio };

/// 解包 ROM 的资料已合并，开关不能从中删除 DLC。物理包数量与启动策略分开判断。
enum class DlcStatus { kLoose, kAbsent, kDisabled, kNotMounted, kLoaded };

/// 只使用当前挂载的快照。未提交的新选项不会改变本次显示的状态。
constexpr DlcStatus CurrentDlc(bool cpk, std::size_t installed,
                               std::size_t loaded, bool enabled) {
  if (!cpk)
    return DlcStatus::kLoose;
  if (loaded)
    return DlcStatus::kLoaded;
  if (!installed)
    return DlcStatus::kAbsent;
  return enabled ? DlcStatus::kNotMounted : DlcStatus::kDisabled;
}

struct Tab {
  Setting first;
  const char* name;
};

inline constexpr std::array kTabs{Tab{kStyle, "画面与语言"},
                                  Tab{kPlayMode, "节奏与演出"},
                                  Tab{kBgm, "声音与试听"}};

/// 按当前行确定显示的分区。滚动或切换输入设备时无需另外维护一份页码。
constexpr Section SectionForRow(int row) {
  if (row >= kTabs[kAudio].first)
    return kAudio;
  if (row >= kTabs[kRhythm].first)
    return kRhythm;
  return kGraphics;
}

}  // namespace anydiva::menu_settings

#endif  // ANYDIVA_SRC_MENU_SETTINGS_LAYOUT_H_
