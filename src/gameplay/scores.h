#ifndef ANYDIVA_SRC_GAMEPLAY_SCORES_H_
#define ANYDIVA_SRC_GAMEPLAY_SCORES_H_

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "gameplay/progression.h"

namespace anydiva {

class RhythmGame;
struct Rom;

struct Song;

struct Best {
  int score = 0;
  double accuracy = 0;
  std::string grade;
  // 1D9A70 的评级历史按位记录，1..5 各占一位，同档不计次数。
  unsigned grade_flags = 0;

  /// 按结果块 24B97D 的单精度运算截断到百分位，五位数字显示限于 0–99999。
  /// 存档与排行仍用原始 double，以免舍入把不同成绩合为同分。
  int PackedAccuracy() const {
    if (!(accuracy > 0))
      return 0;
    if (accuracy >= 999.99)
      return 99999;
    return static_cast<int>(static_cast<float>(accuracy) * 100.f);
  }
};

enum class ScoreView { kAll, kPlayed, kByScore, kByAccuracy };

/// 画廊使用值快照，保存成绩替换映射后仍可绘制。空评级表示未游玩。
struct ScoreRow {
  int pv, level;
  std::string title;
  const char* difficulty;
  Best best;
};

/// 分数是否破纪录与本局获得经验属于两条独立结果。
struct ScoreUpdate {
  RankChange rank;
  bool new_score = false;
};

class Scores {
 public:
  /// 缺少文件时从空表开始。损坏、格式未知或不可读时保留原文件，本实例禁止写入。
  explicit Scores(const std::filesystem::path& file);
  /// 按当前 ROM 的有效谱面和经验表重建旧档。载入本身不会改写文件。
  Scores(const std::filesystem::path& file, const Rom& rom);

  /// 画廊与选曲读取最近成功提交的快照。无有效门槛或存档不可读时 unavailable。
  PlayerRank Rank() const { return rank_; }

  /// 使用同一份 game_db 表读取结算 VP，无条目时返回空，不写入钱包。
  std::optional<int> VpAward(int level, const RhythmGame& game) const;

  /// 仅在一局结束时调用。失败、练习、不切歌、特殊音符选项和教学关不发经验。
  ScoreUpdate Submit(int pv, int level, const RhythmGame& game, int modifier);

  /// 难度 0–5 对应 EASY 至 ENCORE。无有效评级时返回空，指针仅在下次 save 前有效。
  const Best* Get(int pv, int level) const;
  /// 排除教程和缺失谱面，每曲每难度保留一项。两种排行只含有效成绩，完全相同时沿用曲库顺序。
  std::vector<ScoreRow> List(const std::vector<Song>& songs,
                             ScoreView view) const;

  /// 调用方负责排除练习和未通关局。仅成功提交更高分时返回 true。
  /// 未破纪录返回 false 且 error 为空。写入失败时报告 error，不发布未提交的成绩。
  bool Save(int pv, int level, Best best);
  std::string error;

 private:
  using Records = std::map<std::string, Best>;
  /// 根据每个有效谱面的最高评级重建总点，未持有或未知谱面的存档仍原样保留。
  PlayerRank CalculateRank(const Records& records) const;
  /// 同一把临时文件锁下提交分数及评级。传入 rank 时按独立历史合并三项纪录。
  bool Commit(int pv, int level, Best best, RankChange* rank);

  std::filesystem::path path_;
  RankTable table_;
  std::map<std::string, int> charts_;
  PlayerRank rank_;
  Records entries_;
  bool readable_ = false;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_GAMEPLAY_SCORES_H_
