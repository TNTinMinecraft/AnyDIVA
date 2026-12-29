#ifndef ANYDIVA_SRC_GAMEPLAY_HUD_LIFE_H_
#define ANYDIVA_SRC_GAMEPLAY_HUD_LIFE_H_

#include <algorithm>

namespace anydiva::hud_internal {

// 275169 用每 16 点一档的生命粗值决定警告，独立于限时保护的标线。
inline bool LifeWarning(int life, bool insurance) {
  return !insurance && life / 16 <= 3;
}

// 3F5021–3F5157 每次 HUD 更新至多追赶一点。生命实际值由判定模块持有，
// 这里只保存滞后的端点和满生命奖励的展示状态，F7 切换不会重复推进。
class LifeGauge {
 public:
  // 歌曲回跳或重试后直接对齐，两次采样相同歌曲时刻时不消耗等待次数。
  // bonus_total 是本局累计奖励，只在本次采样发生增加时触发原始动画。
  void Advance(double time, int life, int bonus_total) {
    if (!initialized_ || time < time_ || bonus_total < bonus_total_) {
      initialized_ = true;
      trailing_ = life;
      wait_ = 0;
      bonus_ = 0;
    } else {
      if (life != previous_) {
        trailing_ = previous_;
        wait_ = 19;  // 变化当次已将 20 减至 19。
      } else if (time > time_) {
        if (wait_ > 0)
          --wait_;
        else
          trailing_ += std::clamp(life - trailing_, -1, 1);
      }
      if (bonus_total > bonus_total_) {
        bonus_ = bonus_total - bonus_total_;
        bonus_since_ = time;
      }
    }
    if (life < 255)
      bonus_ = 0;
    previous_ = life;
    time_ = time;
    bonus_total_ = bonus_total;
  }

  int trailing() const { return trailing_; }

  int bonus() const { return bonus_; }

  double bonus_since() const { return bonus_since_; }

 private:
  bool initialized_{};
  double time_{}, bonus_since_{};
  int previous_{}, trailing_{}, wait_{};
  int bonus_total_{}, bonus_{};
};

}  // namespace anydiva::hud_internal

#endif  // ANYDIVA_SRC_GAMEPLAY_HUD_LIFE_H_
