#ifndef ANYDIVA_SRC_APP_PREFERENCES_H_
#define ANYDIVA_SRC_APP_PREFERENCES_H_

#include <algorithm>
#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "app/system_settings.h"
#include "media/hit_selection.h"

namespace anydiva {

/// 全曲（普通或街机）与单曲各自限幅，判定派发时才相加。
inline constexpr int kTimingLimitMs = 150;

/// 只对单项校准使用，避免误把两项之和再次截短。
constexpr int ClampTimingMs(int value) {
  return std::clamp(value, -kTimingLimitMs, kTimingLimitMs);
}

/// 开始设置里的演出默认值。播放请求复制一份，暂停页和快捷键的当局改动不影响下一首。
struct RhythmDisplay {
  bool lyrics{
      true};  ///< MV 与演奏均适用。命令行 --no-lyrics 仍可关闭本次初始显示。
  bool hit_sounds{true};  ///< 仅控制打击音开关，不更改用户设置的音量。
  float dim{};            ///< 演奏背景遮暗比例，0 表示原亮度，1 表示完全遮暗。
  int modifier{};         ///< ROM 音符显示顺序为无、HI SPEED、HIDDEN、SUDDEN。
  int clear_marks{};     ///< 达成率条标记。0 全部，1 仅 GREAT，2 仅 EXCELLENT。
  int rhythm_icons{};    ///< 原版的 13 种旋律图标组合，不改变轨道或按键绑定。
  bool vibration{true};  ///< 仅在手柄产生演奏按下沿时触发振动。
  bool touch_vibration{};    ///< 手机触屏振动与手柄马达独立开关。
  bool arcade_controller{};  ///< 把手柄双摇杆作为街机控制器的触摸滑条输入。
  int arcade_offset{};       ///< 街机控制器专用判定补偿，单位为毫秒。
  bool sing_on_miss{true};   ///< 失误时保留歌声。无独立人声时始终保留整曲。
  HitSelection
      hit_selection{};  ///< 六类按键音的 ROM 编号，独立于音量与总开关。
  bool assist{true};    ///< 同押辅助影响 ALMOST 提示和生命值，不会自动代按。
};

/// 挂载 ROM 前即可读取的用户偏好。未设置的键位由输入层选择内置映射。
struct Preferences {
  // 配置里的相对路径以程序目录为基准。保留原文，以便整体移动 EXE 和资源。
  std::filesystem::path rom_path;
  std::filesystem::path mods_path;
  bool mods_enabled{true};
  bool dlc_enabled{true};
  int pv{};
  int level{3};
  int branch{1};
  bool auto_branch{};  // 与固定分支编号分开，旧版本的 1 和 2 原样保留。
  int alternate_track{};
  std::string cast;
  std::string menu{"rom"};
  std::string view{"grid"};
  std::string style{"mm"};
  int theme{2};            // 0 浅色，1 深色，2 跟随系统
  int selector_theme{-1};  // -1 跟随页面，0 Vox，1 verB，2 Future Tone
  std::string menu_language{
      "ja"};        ///< ROM 菜单、判定和结算的原始资源语言，不修改调试器文字。
  int play_mode{};  // 0 节奏游戏，1 MV，2 练习
  bool no_fail{};   ///< 仅改变普通演奏的失败处理，不切换到练习模式。
  bool auto_preview{true};
  SystemSettings system;
  int aa{};                          // 0 MLAA，1 FXAA，2 关闭
  int scale{};                       // 0 1x, 1 1.5x, 2 2x
  int msaa{};                        // 0, 2 or 4
  int offset{};                      // 输入补偿，单位为毫秒
  std::map<int, int> offsets_by_pv;  ///< 单曲判定偏移，单位为毫秒，各难度共享。
  RhythmDisplay rhythm_display{};
  float music_volume{1.f};
  float sfx_volume{1.f};
  float voice_volume{1.f};
  float stage_volume{1.f};  // 演出和剧场音量
  // 前 16 项沿用单键与滑动通道，后 22 项为双押至四押。0 表示空槽。
  std::array<int, 38> keys{};
  std::array<int, 38> buttons{};
  // 每首歌的记录优先于旧版本只保存当前曲目的字段。音轨槽位按原表顺序计数，0 为原唱。
  std::map<int, std::string> cast_by_pv;
  int custom_scope{};  ///< 0 使用单曲设置，1–3 使用全曲预设 A、B、C。
  std::array<std::string, 3> cast_presets{};
  std::array<HitSelection, 3> hit_presets{};
  std::map<int, HitSelection> hits_by_pv;
  std::set<int> owned_modules, owned_items;
  int custom_vp{};  ///< 本机持有的 VP，独立于原始游戏存档。
  std::map<int, int> track_by_pv;
  /// 按歌曲保存开始设置已确认过的难度位。与成绩独立，中途退出也可以清除 NEW。
  std::map<int, int> started_charts;
  std::vector<int> playlist;
  std::vector<int> favorites;  ///< 曲库收藏按 PV 编号记录，不随播放列表增删。

  // 损坏文件原样保留，回退的默认配置只读。找不到文件时使用可保存的默认值。
  mutable std::string error;
  bool writable{true};

  /// 创建尚未绑定文件的初始偏好。
  static Preferences Defaults();
  /// 解析 UTF-8 JSON，保留本版本尚不认识的顶层配置。检查模式下始终只读。
  static Preferences Load(const std::filesystem::path& file,
                          bool check = false);
  /// 区分已加载的配置文件和仅有内置默认值的首次启动。
  bool HasFile() const;
  /// 保存至同一路径时核对磁盘原文。检测到另一实例修改则保留其版本并返回 false，原因见 error。
  /// 内容未改变时跳过临时文件和系统刷盘，写入成功后新版本成为下一次校验的基准。
  bool Save(const std::filesystem::path& file, bool check = false) const;

 private:
  // 复制偏好时共享只读来源，分支保存只更新当前实例，避免旧副本覆盖新值。
  struct Source;
  mutable std::shared_ptr<const Source> source_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_APP_PREFERENCES_H_
