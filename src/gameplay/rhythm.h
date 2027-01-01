#ifndef ANYDIVA_SRC_GAMEPLAY_RHYTHM_H_
#define ANYDIVA_SRC_GAMEPLAY_RHYTHM_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gameplay/hold_state.h"
#include "resources/dsc.h"

namespace anydiva {

struct RhythmNote {
  int kind, lane;
  float x{}, y{}, angle{}, distance{}, amplitude{};
  int frequency{};

  /// DSC 类型 4–7 与普通面键共用轨道，另参与 HOLD 计分。
  bool Hold() const { return kind >= 4 && kind <= 7; }

  /// 左右滑轨为第 4、5 位，包含单滑和连滑。
  bool Slide() const { return lane >= 4; }

  /// 仅类型 15、16 可接续上一组滑动。
  bool Chain() const { return kind == 15 || kind == 16; }

  /// 符合成功分支类型范围。22 暂无本机谱面实例，解析器仍只接受已知轨道。
  bool BranchNote() const { return kind >= 18 && kind <= 24; }

  /// 返回 480×272 谱面坐标。remaining 在生成时为 1，到达目标时为 0。
  std::pair<float, float> Flight(float remaining) const;
};

struct RhythmGroup {
  double spawn{}, hit{};  // 相对 MUSIC_PLAY 的秒数，可为负。
  std::vector<RhythmNote> notes;
  bool chain_head{}, continuation{}, chain_end{}, bonus{};
  int flags{};
  bool from_bar{};
  float flight_seconds{-1.f};  ///< 实时派发的秒数，0 有效。手工构造组默认由 hit 计算。
  int bonus_window{};  ///< 区间预扫得到的闭区间序号，0 表示区间外，与运行模式无关。
  bool begins_bonus{};  ///< 新区间首组。两个奖励段之间可能没有普通组来清计数。
  bool bonus_at_spawn{};  ///< 58(0) 清零历史时，区间按起点比较，到达仍用上一组时长。
  /// 按逻辑轨道合并同押组，holds_only 只保留 HOLD 面键。
  int Mask(bool holds_only = false) const;
  /// 只有全组都是连滑续点时才跳过普通判定。混合组同时参与连击和连滑计分。
  bool PureContinuation() const;
  /// 本机 224 份分支脚本的特殊目标均独立成组，不把未知混合组推定成触发组。
  bool BranchTarget() const;
};

struct RhythmChart {
  std::vector<RhythmGroup> groups;
  int targets{};
  double longest_flight{};
  double music_start{};  ///< MUSIC_PLAY 的脚本秒，保护时钟从脚本零点起算。
  /// 从 DSC 文件名后缀选择判定表。EX EXTREME 与未知后缀沿用 EXTREME 的索引 3。
  static int DifficultyOf(std::string_view name);
  /// 解析指定分支并按到达时间稳定排序。难度为负时从文件名推断。
  /// mode 是原版 Q+0 的运行模式，决定区间是否在演奏中生效，不影响预扫的原始区间。
  /// 缺少时间、同组超过四个目标或类型不支持时抛出带谱面位置的异常。
  static RhythmChart Read(const DscScript& script, int branch = 1,
                          int difficulty = -1, int mode = 1);
};

/// 一帧可结算多组。[first,end) 覆盖所有结算组，judge 和 error 只指最后一次普通判定。
/// time 用音轨秒，error 用毫秒，漏键和无普通判定的采样保留 NaN。
struct RhythmSample {
  double time{}, error = std::numeric_limits<double>::quiet_NaN();
  int pressed{}, held{}, pressed_keys{}, released_keys{}, source_keys{};
  std::size_t first{}, end{};
  std::string judge;
  int code = 21;  // 21 表示本次采样没有普通判定。
  int score{}, life{}, combo{};

  /// 同轨多键的单独按下或释放也算输入变化。
  bool Edge() const { return pressed_keys || released_keys || pressed; }
};

/// 奖励动画绑定实际得分的组号和音轨秒，跨帧追赶时不借用下一组的判定位置。
struct RhythmAward {
  double time = -std::numeric_limits<double>::infinity();
  std::size_t group{};
  int points{};
};

/// 特殊目标组完成时的原始判定。group 从 0 起计，time 是应用校准后的音轨秒。
/// code 为同押换码之前的组判定，保留 0/1 供对照，和当前正在播放的 DSC 路径互相独立。
struct BranchHit {
  std::size_t group{};
  double time{};
  int code{};
};

/// C# 结果画面的五行统计。最后一行合并错键和漏键，与原始两排判定桶分开。
/// percent 以百分之一百分点计。提前失败时分母仍是整张谱面的普通判定组数。
struct RhythmResultRows {
  std::array<int, 5> count{}, percent{};
  int multi_hold{};  // 2D358 同押基础分与 HOLD 总和，可能与 SLIDE 分项重叠。
};

/// HOLD 的 ROM 显示状态。松手后保留最后一次组合用于退场，mask 为零表示未过初始门槛。
struct HoldDisplay {
  int mask{};
  bool added{}, full{};
  double start{}, end = std::numeric_limits<double>::infinity();
};

enum class HitTiming { kEarly, kCenter, kLate };

/// 单次判定产生的输入反馈。与设备及 ROM 编号无关，慢帧可依次跨过多个连滑点。
enum class RhythmCue {
  kButton,
  kSlide,
  kChainFirst,
  kChainSub,
  kChainSuccess,
  kChainFailure
};

/// 一次设备采样。逻辑轨道为 △○×□、左滑、右滑。来源位号对应原版映射槽，
/// 一枚组合键可以同时出现在多个方向中。16 位虚拟键仅用于显示和输入历史。
struct RhythmInputFrame {
  int pressed{}, held{}, pressed_keys{}, source_keys{};
  HoldState::Sources fresh{}, down{};
  // 每个方向独立记录当前仍按住的原始槽。相同方向的两路在逻辑位上不可区分。
  std::array<std::uint64_t, 2> slide_down{};
  bool pv_end{};  ///< 本轮派发了自然结束指令，退出、失败和暂停不产生此信号。
};

class RhythmGame {
 public:
  RhythmChart chart;
  bool no_fail;
  bool practice;  ///< 区分练习与普通演奏中的不失败选项，控制提示和结算文案。
  std::size_t next{};
  int hit_mask{}, score{}, combo{}, max_combo{}, life = 127;
  int hold_mask{}, hold_score{}, multi_score{}, slide_score{}, bonus_score{};
  int life_bonus{}, combo_bonus{}, chain_bonus{}, reference_score{};
  int border_basis{}, border_points{};
  std::array<int, 6> counts{};  // COOL, FINE, SAFE, SAD, WRONG, WORST
  // 0–3 单键，4–7 错键，8 漏键，9–20 为双、三、四押各四档。连滑续点不入桶。
  std::array<int, 21> code_counts{};
  int last_code = 21;
  bool assist = true;  ///< 同押辅助只抑制相应错键的负生命增量，不改判定与分数。
  int last_almost{};   ///< 最近普通组的辅助图层编号，0 为不显示。
  int life_before_floor = 127;
  bool floor_hit{};  ///< 本轮触及保护下限，包括恰好相等。

  /// 返回 COOL 至 SAD 和 WORST 五桶。首排把四档 WRONG 并入对应时间档，次排排除 WRONG。
  std::array<int, 5> ResultCounts(bool include_wrong) const;
  /// ROM 与 ImGui 共用逐项舍入后的显示统计，不为补足 100% 重分配余数。
  RhythmResultRows ResultRows() const;

  /// 是否使用包含 SLIDE 分项的结果布局。构造时按整张谱面判断，提前失败不改变布局。
  bool HasSlides() const { return slides_; }

  /// 特殊目标组的下标。没有这类目标时返回空值。
  std::optional<std::size_t> BranchGroup() const { return branch_index_; }

  /// 按当前判定模型是否首次命中分支目标。实际演出路径仍由播放器决定。
  bool BranchSuccess() const { return branch_hit_.has_value(); }

  /// 第一次命中的音轨秒，未触发时返回负无穷。不会被后续失误或结算覆盖。
  double BranchSuccessTime() const {
    return branch_hit_ ? branch_hit_->time
                       : -std::numeric_limits<double>::infinity();
  }

  /// 只借用到本局结束或重试。可在 ImGui 中按组号和原始判定查验同押触发时刻。
  const BranchHit* FirstBranchHit() const {
    return branch_hit_ ? &*branch_hit_ : nullptr;
  }

  bool failed{}, finished{};
  double last_hit = -std::numeric_limits<double>::infinity();
  double last_error{};  // 毫秒，早按为负。
  std::string last_judge;
  /// 仅选择早、准、晚动画，中心 ±1/120 秒含边界，不改变计分。
  HitTiming GetHitTiming() const;
  RhythmAward slide_award, chance_award;
  static constexpr std::size_t kTargetSlots =
      64;  ///< 原版活动目标池按成员分配。
  static constexpr std::size_t kHistoryLimit = 128;
  std::deque<RhythmSample> history;
  int hold_origin{}, max_award{};
  double max_award_time = -std::numeric_limits<double>::infinity();

  /// 当前 HOLD 组合开始或追加按键时的音轨秒。仅在 hold_mask 非零时有效。
  double HoldSince() const { return hold_start_; }

  /// 显示生命周期与物理按键分离。画面可按音轨秒采样，重绘不会重新触发动画。
  const HoldDisplay& HoldVisual() const { return hold_display_; }

  /// 最后一次采样的音轨秒，首次输入前为负无穷。
  double SampledUntil() const { return last_time_; }

  /// 输入跟踪使用的物理按键掩码，可含映射到同一轨道的多个来源。
  int SourceMask() const { return keys_; }

  /// 本轮判定对分轨歌声和后续口型的指令。空值表示原开关不变。
  std::optional<bool> VocalCommand() const { return vocal_command_; }

  /// 本局可参与普通判定的总组数，不计纯连滑续点与练习起点前的组。
  int JudgementCount() const { return judged_groups_; }

  /// 从 DSC 零点计算的练习秒数。零代表从脚本开头播放，包括负时间预滚。
  double PracticeStart() const { return practice_start_; }

  /// 接管谱面并计算参考分。难度钳至 0–3，同押超过四键时拒绝构造。
  /// on_practice 是独立模式。保险开关只允许生命耗尽后继续演奏，不能变更模式。
  RhythmGame(RhythmChart chart, int difficulty, bool on_practice,
             bool insurance = false, double practice_start = 0.);
  /// 实时演奏每轮采样一次，time 为歌曲时钟，dt 为有效推进秒数，offset_ms 为两项校准之和。
  /// 只判当前队首组。新目标读取校准，已在途的目标保留自己的倒计时。
  void AdvanceFrame(double time, float dt, const RhythmInputFrame& input,
                    int offset_ms = 0);
  /// 图标与判定共用倒计时。离线定位时改用预扫时刻，正值表示尚未到达。
  float Remaining(std::size_t group, double time) const;
  /// 返回目标派发时写入的归一化时长，单位秒，允许刚分配即到达。
  float FlightSeconds(std::size_t group) const;

  /// 当前图标已经推进的秒数。AET 指针从本轮判定前的位置采样。
  float DisplayStep() const { return step_; }

  /// 返回最近的逻辑帧距当前时刻的秒数，供轨迹重采样。未积累足够历史时返回最早值。
  float PreviousStepAge(std::size_t index) const {
    return index < frame_ages_.size() ? frame_ages_[index] : frame_ages_.back();
  }

  /// 组内成员是否已命中。同向滑动按成员序号区分，不能只按方向着色。
  bool MemberHit(std::size_t group, std::size_t member) const;
  /// 仅实时模式过滤尚未派发或已结算的组。静态预览由调用方裁剪。
  bool Active(std::size_t group) const;
  /// 已派发区间的右开端点。队满时区间内可能有空洞，逐组调用 Active 检查。
  std::size_t ActiveEnd() const;
  /// 实际派发的组内容，保留满槽边界之前已成功分配的成员。原始谱面保持不变。
  const RhythmGroup& Group(std::size_t index) const;

  /// 最近一次普通判定的谱面组号，跳过未分配目标和纯连滑续点。
  std::size_t JudgedGroup() const { return last_judged_; }

  /// 实时活动槽逐成员计数。同押可消耗多个槽，已判成员待整组完成才释放。
  std::size_t ActiveSlots() const { return active_slots_; }

  /// 因 64 个活动槽均被占用而未分配的成员数，仅用于诊断。
  std::size_t DroppedTargets() const { return dropped_targets_; }

  /// 离线稀疏事件回放。time 为校准后的音轨秒，倒退时沿用上次时间，非有限值或已结束时忽略。
  /// pressed 为新按下的轨道，held 为按下后的状态，位 0–5 对应 △○×□、左滑、右滑。
  /// 可选的物理来源掩码仅供跟踪，省略时用逻辑轨道代替。同向双滑的独立来源须用 AdvanceFrame。
  void Advance(double time, int pressed, int held, int pressed_keys = -1,
               int source_keys = -1);

  /// 借用本次判定的反馈，下一次 Advance 会清空。暂停与离线回放不主动播放声音。
  const std::vector<RhythmCue>& Cues() const { return cues_; }

  /// 正常结束时结算剩余组的超时，生命耗尽后立即停止。重复调用不会重复计分。
  void Finish();
  /// 仅在普通演奏结束后返回 VP 查表键。未通关为 -1，练习与未完成为无值。
  std::optional<int> VpGrade() const;
  /// 当前 HOLD 持续秒数，上限 5 秒，无长按时为 0。
  double HoldSeconds() const;

  struct ScoreSnapshot {
    int total{}, hold{}, chain{}, multi{}, slide{};
  };

  /// 暂停改校准时锁定本局有效分数。实时总分继续增长，重新挑战建立新实例。
  void FreezeScore();
  /// 读取达成率、结果页和本地记录共用的有效分项。
  ScoreSnapshot ResultScore() const;
  /// 返回未截断的百分比，允许超过 100。空谱面无参考分时为 0。
  double Accuracy() const;
  /// 按原版结果块以单精度乘 100 后向零截断，单位为 0.01 个百分点。
  int PackedAccuracy() const;
  /// 结算评级。HARD 在 40% 至不足 60% 时也可显示 STANDARD。
  std::string Grade() const;
  /// 按生命和实际通关线判断，用于 CLEAR 图标与成绩保存资格。
  bool Cleared() const;
  /// GREAT 的达成率下限，单位为百分比。
  int GreatLine() const;
  /// EXCELLENT 的达成率下限，单位为百分比。
  int ExcellentLine() const;
  /// 普通单曲的静态通关线，单位为百分比。
  int ClearLine() const;
  /// 按已结算组的预扫累计分计算进度，包含符合标记的 CHANCE 奖励。
  float BorderProgress() const;
  /// 当前动态通关线，单位为百分比。按 246250 单精度先乘后除，空谱面返回零。
  float CurrentClearLine() const;
  /// 普通单曲的保护秒数，和是否允许生命耗尽后继续演奏相互独立。
  int SafetyDuration() const;
  /// 用当前音轨秒换算脚本保护剩余秒数，截止时刻返回零。
  float SafetyRemaining(double time) const;
  /// 安全期内判定后生命最低为 76。判定和界面使用同一音轨时钟。
  bool SafetyAt(double time) const;
  /// 在每组理论命中时刻输入按键，供无音频的确定性回归使用。
  static RhythmGame Replay(RhythmChart chart, int difficulty);

 private:
  // 允许测试直接注入无法通过物理键构造的判定，例如占满面键的四押 WRONG。
  friend struct RhythmScoreProbe;
  std::optional<ScoreSnapshot> frozen_score_;
  double practice_start_{};
  int difficulty_, judged_groups_{}, border_combo_{}, border_section_{};
  int section_count_{}, chain_count_{}, keys_{};
  int sustained_{}, armed_{}, hold_points_{}, worst_ = -1, slide_fallback_ = 8;
  std::size_t worst_slot_{};
  bool intact_{}, slides_{};
  std::vector<RhythmCue> cues_;
  bool chain_input_{};  // 已用于连滑的方向输入不能再触发普通滑动音。
  std::optional<bool> vocal_command_;
  std::optional<std::size_t> branch_index_;
  std::optional<BranchHit> branch_hit_;
  double last_time_ = -std::numeric_limits<double>::infinity();
  double hold_start_{}, worst_error_{}, fallback_error_{};
  HoldDisplay hold_display_;
  HoldState hold_;
  float step_{};
  std::array<float, 20>
      frame_ages_{};  // 零号为当前帧。全部目标共用同一份历史。
  float history_seconds_{};
  unsigned slide_hits_{};  ///< 双滑的已判成员，位号为组内谱面顺序。

  struct TargetTime {
    float remaining{}, initial{};
    std::size_t index{};     // 脚本组序号，不能与同押编号混用。
    float slide_distance{};  // T+3C 每点累计，不随松手清除。
  };

  // 26E8E0 对每个成员独立分配。脚本游标可越过满槽期间未进队的组。
  std::deque<TargetTime> targets_;
  std::size_t dispatched_{}, active_slots_{}, dropped_targets_{},
      last_judged_{};
  // 仅缓存满槽时部分成功的组，保留给最近判定和命中特效，原谱仍可供重试。
  std::map<std::size_t, RhythmGroup> partial_groups_;
  const TargetTime* FindTarget(std::size_t index) const;
  void ReleaseHead(const RhythmGroup& group);
  int accumulated_{};  // 有成员得到新判定的采样中，按下的所有逻辑方向。
  void DispatchTargets(double time, int offset_ms);
  void AdvanceTargets(int held);
  void JudgeSingleSlide(const RhythmGroup& group, double time, double error,
                        int window, const RhythmInputFrame& input);
  void BeginHoldFrame(double time, float dt, int pressed, int held,
                      const HoldState::Sources& fresh,
                      const HoldState::Sources& down);
  void RecordHoldMember(double time, bool slide);
  void RecordInput(double time, int pressed, int held, int pressed_keys,
                   int source_keys, std::size_t first, int judged);
  std::string GradeAt(int clear_line) const;
  void EndHold(double now, bool full);
  void UpdateHold(double now, int held);
  void AppendHold(const RhythmGroup& group, double now, int held);
  void JudgeGroups(double time, int pressed, int held,
                   const RhythmInputFrame* input = nullptr);
  void JudgeSlidePair(const RhythmGroup& group, double time, double error,
                      int window, const RhythmInputFrame& input);
  void RecordMember(std::size_t slot, int code, double error);
  void RecordChord(const RhythmGroup& group, int match, int code, double error);
  void Timeout(const RhythmGroup& group);
  void ScoreBase(const RhythmGroup& group, int code);
  void ScoreJudgement(const RhythmGroup& group, int code, double time,
                      double error);
  void ScoreSlide(const RhythmGroup& group, bool success, double time,
                  int held);
  void Resolve(const RhythmGroup& group, int code, double time, double error,
               int held);
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_GAMEPLAY_RHYTHM_H_
