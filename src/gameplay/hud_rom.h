#ifndef ANYDIVA_SRC_GAMEPLAY_HUD_ROM_H_
#define ANYDIVA_SRC_GAMEPLAY_HUD_ROM_H_

#include "sprites/sprites_canvas.h"

namespace anydiva {

namespace hud_internal {
class LifeGauge;
}  // namespace hud_internal

class RhythmGame;
struct RankChange;

/// 在 CPU 上采样原始 AET，演奏、暂停、结算各自独立回退，纹理由对应图集持有。
class HudRom {
 public:
  // 原始 failed_info 有 140 个有效帧，录屏中的独立评级画面约四秒。
  static constexpr double kFailureSeconds = 140. / 60.;
  static constexpr double kRatingSeconds = 4.;
  static constexpr int kIconStyles = 13;

  /// 基本图案按谱面顺序上右下左排列。0 为 △○×□，1 为 XABY，2 为 YBAX。
  static constexpr int IconFamily(int style) {
    if (style < 5 || style >= kIconStyles)
      return 0;
    return style < 9 ? 1 : 2;
  }

  /// 零表示保留基本图案，1–3 是方向箭头的实际图层后缀。菜单与演奏共用此表。
  static constexpr int IconDirection(int style, int lane) {
    // 原版 26FA91 / 26FD0A 按设置 +28 和轨道查 BEA4F0，最后一行右箭头复用 _01。
    constexpr int directions[kIconStyles][4]{
        {0, 0, 0, 0}, {1, 0, 0, 1}, {0, 0, 1, 1}, {1, 1, 0, 0}, {1, 1, 1, 1},
        {0, 0, 0, 0}, {2, 0, 0, 2}, {0, 0, 2, 2}, {2, 2, 0, 0}, {0, 0, 0, 0},
        {3, 0, 0, 3}, {0, 0, 3, 3}, {3, 1, 0, 0}};
    return style >= 0 && style < kIconStyles && lane >= 0 && lane < 4
               ? directions[style][lane]
               : 0;
  }

  /// 按当前曲目准备结算封面。单个图集加载失败时记录原因，其余图集仍能使用。
  HudRom(const Rom&, const Song&);
  enum class Pages { kGameplay, kMovieResult };
  /// 按指定语言整对加载 AET 与 SPR，缺件或初始化失败的页面单独回退到基础库。
  /// MV 结束页只需要重开与返回按钮，不解码音符、评级和歌曲封面。
  HudRom(const Rom&, const Song&, std::string_view language,
         Pages pages = Pages::kGameplay);
  ~HudRom();
  /// 开始新帧，丢弃旧命令并重置图层访问计数。
  void begin();
  /// 改变飞行提示和结算页选项图标，非法值按原始显示处理。
  void SetModifier(int modifier);
  /// 只改变等级标记的显隐。0 显示全部，1 仅 GREAT，2 仅 EXCELLENT。
  void SetClearMarks(int marks);
  /// 选择原始旋律图标组合。无效编号回退到 △○×□，滑动与判定轨道不变。
  void SetRhythmIcons(int style);
  /// 按音轨秒 t 采样演奏层，dim 为 0–1 遮暗强度。采样失败时清空队列并返回 false。
  bool DrawPlay(const RhythmGame&, double t, std::string_view level, bool toon,
                float dim, const hud_internal::LifeGauge* gauge = nullptr);
  /// 将暂停层叠加到冻结画面，seconds 为界面时钟秒。失败只回滚本次追加的指令。
  bool Pause(int choice, double seconds);
  /// 在 1280×720 逻辑画布查询暂停按钮，返回 0–4，未命中或资源不可用时返回 -1。
  int PauseAt(float x, float y) const;
  /// 生命耗尽后按冻结的音轨秒数绘制演奏界面，叠加随界面时间推进的 FAILED。
  bool DrawFailure(const RhythmGame&, double t, std::string_view level,
                   bool toon, float dim, double seconds,
                   const hud_internal::LifeGauge* gauge = nullptr);
  /// 评级大字与达成率共用 ROM 结算页独立的入场时间，seconds 从零开始。
  bool DrawRating(const RhythmGame&, std::string_view level, double seconds);
  /// 用界面时钟秒驱动结果动画。采样失败时清空队列并返回 false。
  /// entering 为真时从入场首帧播放，否则直接采样稳定的统计面板。
  bool DrawResult(const RhythmGame&, std::string_view level, double seconds,
                  bool new_best, bool entering = false);
  /// 在 VP 页的第三行绘制玩家等级。rank 只在本帧借用，缺少等级数据时仍显示 VP。
  bool DrawVp(const RhythmGame&, std::string_view level, double seconds,
              int earned, int total, const RankChange* rank = nullptr);
  /// 仅在本帧提交过 eff_rankup 时返回它的局部帧号，begin 会清空该值。
  float RankEffectFrame() const;
  /// 指示经验条的实际填充阶段，不包含面板入场及升级后的短暂停顿。
  bool RankGrowing() const;
  /// 返回结算选项 0 重开或 1 返回曲目选择。无可用锚点或未命中返回 -1。
  int ResultAt(float x, float y) const;
  /// 叠加结算操作层。缺少任一按钮资源时保留下方的统计面板。
  bool ResultActions(int choice, double seconds);
  /// 借用本帧指令，须在下一次 begin 或对象销毁前提交。
  const std::vector<sprites::Draw>& Draws() const;
  /// 返回加载或采样错误汇总，无错误时列出三个 ROM 资源名。
  std::string Status() const;

 private:
  struct Data;
  std::unique_ptr<Data> data_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_GAMEPLAY_HUD_ROM_H_
