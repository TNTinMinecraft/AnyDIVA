#ifndef ANYDIVA_SRC_GAMEPLAY_HUD_H_
#define ANYDIVA_SRC_GAMEPLAY_HUD_H_

#include <memory>
#include <string>
#include <string_view>

namespace anydiva {

class RhythmGame;
class Renderer;
class Captions;
class ChartTimeline;
class LyricClock;
class HudRom;
struct RankChange;
struct Rom;
struct Song;

class RhythmHud {
 public:
  /// 演奏模式借用曲目和时间轴。正常运行优先使用 ROM 图层，备用 ImGui 路径只供离线诊断。
  RhythmHud(const Rom&, const Song&, const ChartTimeline&,
            std::string_view language = {});
  /// MV 模式仅建立只读谱面预览，解析错误留在调试页中显示。
  explicit RhythmHud(const ChartTimeline&);
  ~RhythmHud();
  /// 同一局切换演出分支时延续选项、暂停页与生命动画，各分支保留自己的时间轴和 ROM 图层。
  void CopyPlayState(const RhythmHud& from) noexcept;
  /// 逐次接收判定后的生命值，time 为音轨秒。离线回放的中间步无须提交绘制。
  void AdvanceLife(const RhythmGame& game, double time);
  /// 渲染线程在加载遮罩之前提交冻结音轨秒对应的演奏图集。仅在首帧交接时调用，
  /// 不消耗输入、不推进生命动画，也不在 ImGui 层绘制曲名、歌词或暂停菜单。
  void PrimeOpening(Renderer& renderer, const RhythmGame& game, double time,
                    std::string_view level, bool toon);
  float dim{};  // 背景遮暗强度，范围 0–1。
  bool hit_sounds = true;
  bool assist = true;  ///< 同押辅助只改变 ALMOST 的生命处理和判定图层。
  bool
      timing_adjusted{};  ///< 校准操作通知。即使触及上限也要交给播放器冻结成绩快照。
  int song_offset{};   ///< 本曲判定校准（毫秒）。全局偏移由播放器单独持有。
  int clear_marks{};   ///< ROM 达成率条可见标记。通关线固定保留。
  int rhythm_icons{};  ///< ROM 旋律图标 0–12。仅改变演奏面键与 HOLD 提示。
  int modifier{};  ///< 0 原始，1 HI SPEED，2 HIDDEN，3 SUDDEN。非零时不计成绩和经验。
  // 正常演出固定为 true。测试和离线诊断仍可显式设为 false，以验证无 ROM 资源时的逻辑回退。
  bool use_rom = true;

  /// t 为音轨秒，held 为六轨掩码。暂停页可修改选择、偏移（毫秒）和歌词开关。
  /// 返回 0 保持、1 继续、2 重试、3 返回选曲。无有效视口或时间时清除上一帧并返回 0。
  int Draw(const RhythmGame& game, double t, int held, const std::string& level,
           bool toon, bool paused, bool finished, bool new_best,
           int& pause_choice, int& offset, bool& lyrics,
           std::string_view score_error = {}, Captions* captions = nullptr,
           const LyricClock* lyric_clock = nullptr);
  /// 显示判定历史、特殊组首次命中与实际演出路线。两项 ±150 毫秒校准只作用于新目标。
  void Inspect(const RhythmGame&, double t, int held, int& offset);
  /// 按音轨秒浏览谱面，可定位到分支目标。未发起跳转时 seek_to 写入 -1，不参与判定。
  void InspectMv(double t, double& seek_to);
  /// 在 draw 后提交本帧 ROM 层。显式诊断切到 ImGui 时丢弃未提交的 ROM 指令。
  void Submit(Renderer&);
  /// 子菜单消耗 SDL 按键时返回 true。校准偏移按毫秒调整，歌词直接写入当局状态。
  bool PauseKey(int key, int& offset, bool& lyrics);
  /// 选择暂停菜单第 0–4 项，进入子菜单返回 0，其余命令与 draw 相同。
  int Activate(int pause_choice);
  /// 结算键盘与手柄共用输入。确认推进一页，R 直接重开，Esc 直接返回选曲。
  /// 返回值与 Draw 一致，0 只改变界面，2 重试，3 返回。
  int ResultKey(int key);
  /// 记录本局实际入账值与余额。仅影响结果展示，翻页和重绘不再发放奖励。
  void SetVpResult(int earned, int total);
  /// 复制本局已结算的前后等级。只读采样进度，切换 HUD 不重复结算或写入存档。
  void SetRank(const RankChange& change);
  /// 返回最近绘制的升级特效帧，供播放器同步音效。未显示该图层时返回 -1。
  float RankEffectFrame() const;
  /// 仅在本帧可见的经验条增长期间返回真，切换页面或进入升级停顿后立即停止。
  bool RankGrowing() const;
  /// 0 为失败演出或评级，1 为成绩明细，3 为 VP 和等级，2 为重开与返回选曲菜单。
  int ResultPage() const;
  /// 重试时清空待提交图层和暂停子菜单，保留玩家设置。
  void Reset();

 private:
  // 清空旧命令，并为预热和正常绘制应用同一套图标、速度和通关线选项。
  HudRom* BeginRomFrame();
  // 按独立界面时钟播放结算，不修改冻结的音轨、判定结果或成绩记录。
  int DrawResult(const RhythmGame& game, double t, const std::string& level,
                 bool toon, bool new_best, std::string_view score_error);
  struct Data;
  std::unique_ptr<Data> data_;
};

/// 在 1280×720 画布绘制离线诊断用 ImGui 演奏界面。正常演出不会调用此备用路径。
/// 负秒显示倒计时，modifier 和 0–1 的背景遮暗比例 dim 取自本局设置。
void DrawRhythmHud(const RhythmGame& game, double audio_seconds, int held,
                   const std::string& title, const std::string& difficulty,
                   bool practice, int modifier, float dim,
                   int trailing_life = -1);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_GAMEPLAY_HUD_H_
