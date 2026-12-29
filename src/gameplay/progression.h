#ifndef ANYDIVA_SRC_GAMEPLAY_PROGRESSION_H_
#define ANYDIVA_SRC_GAMEPLAY_PROGRESSION_H_

#include <array>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace anydiva {

/// 同一时刻的玩家经验。total 是累计值，frame 仅用于 0..100 的画廊与选曲 AET。
struct PlayerRank {
  int level = 1;
  int total = 0;
  int lower = 0;
  int upper = 0;
  int frame = 0;
  bool available = false;
  bool maxed = false;

  /// 满级或无数据时没有下一档，返回零。
  int Remaining() const;
};

/// 结算条单帧值。effect_frame 为负表示本帧不应绘制升级特效。
struct RankGauge {
  int level = 1;
  float frame = 0;
  int total = 0;
  float effect_frame = -1;
  bool complete = true;
  bool growing = false;  ///< 仅当经验条正在增长时置位，升级停顿和满级时均为假。
};

/// 一次已提交的普通结算。原包最高权重 50，低于最小级差 69，一局最多跨一档。
struct RankChange {
  PlayerRank before, after;
  /// 返回已落盘的经验差，不受计数动画和用户跳页影响。
  int Earned() const;
  /// 以进入奖励页后的秒数采样 rank_gauge 和 eff_rankup，重复调用不改变经验。
  RankGauge At(double seconds) const;
};

/// 只读的 Steam game_db.txt 数值。无有效门槛时可照常记录演奏成绩。
class RankTable {
 public:
  /// 从 ROM 根目录读取。跳过旧平台的具名阈值，连续编号遇到缺键即止。
  static RankTable Load(const std::filesystem::path& rom_root);

  /// 用累计点数查级，命中门槛的当下进入新等级。满级后保留累计值。
  PlayerRank At(int total) const;
  /// 画廊分开接收等级与经验，末帧按 AET 实际时长钳位。
  PlayerRank AtLevel(int level, int total, int last_frame = 100) const;
  /// 单谱评级权重。普通 0..3 和 Mix 0..2 分表，追加版 4 暂借普通 3 的权重。
  int Points(int difficulty, int grade, bool mix = false) const;
  /// 普通结算的 VP 请求额。difficulty 为 0..4，追加版 4 独立查表。
  /// reward_grade 为外层通关比较后的 1..5 或未通关 -1。缺键、非法参数或
  /// 运算溢出时返回空值，不推测奖励。只在调用方确认进入结算后使用。
  std::optional<int> Vp(int difficulty, int reward_grade, bool insured,
                        bool mix = false) const;

 private:
  // 缺键和明确配置为零的含义不同。只有后者会触发 6529C0 的一次回退。
  struct VpMode {
    using Grades = std::array<std::optional<int>, 6>;
    std::array<Grades, 4> original{}, extra{};
    std::optional<int> not_clear;
  };

  /// 从一条去掉 vocaloid_point. 前缀的配置中读取金额或不切歌百分数。
  void ReadVp(std::string_view key, int value);

  using Weights = std::array<int, 6>;
  std::array<Weights, 4> arcade_{};
  std::array<Weights, 3> mix_{};
  std::vector<int> borders_;
  VpMode arcade_vp_, mix_vp_;
  std::optional<int> safety_percent_;
};

/// 将本机成绩字符串映射到原版评级下标。未知或未登记返回 -1。
int RankGrade(std::string_view grade);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_GAMEPLAY_PROGRESSION_H_
