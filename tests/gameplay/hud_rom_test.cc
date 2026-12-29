#include "gameplay/hud_rom.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

#include "gameplay/hud_life.h"
#include "gameplay/note_display.h"
#include "gameplay/progression.h"
#include "gameplay/rhythm.h"
#include "menu/menu_locale.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;

void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 直接检查原始 AET 和 SPR 的可见绘制命令，无需 GPU、音频或窗口。
bool Visible(const HudRom& hud, std::string_view image) {
  return std::any_of(
      hud.Draws().begin(), hud.Draws().end(), [image](const auto& draw) {
        return draw.sprite.image && draw.sprite.Visible() && draw.alpha > 0 &&
               draw.sprite.image->name == image;
      });
}

// t 以音轨秒为单位。每帧从空队列开始，避免旧场景的指令造成误判。
void Render(HudRom& hud, const RhythmGame& game, double t) {
  hud.begin();
  Check(hud.Draws().empty(), "old draw list survived begin()");
  if (!hud.DrawPlay(game, t, "HARD", false, .35f))
    throw std::runtime_error(hud.Status());
}

// 构造中心位置、飞行一秒的面键、HOLD 或右连滑，用于隔离 HUD 对命中结果的响应。
RhythmGroup Target(double hit, int kind = 0) {
  RhythmGroup g;
  g.spawn = hit - 1;
  g.hit = hit;
  g.notes.push_back({kind, kind == 16 ? 5 : kind % 4, 240, 136});
  return g;
}

// 对照 3F5021 检查旧端点、19 次等待、暂停冻结、再次变化与回跳。
void LifeDisplay(HudRom& hud) {
  hud_internal::LifeGauge gauge;
  gauge.Advance(0, 127, 0);
  gauge.Advance(1, 103, 0);
  for (int i = 0; i < 90; ++i)
    gauge.Advance(1, 103, 0);
  for (int i = 1; i <= 19; ++i)
    gauge.Advance(1 + i / 60., 103, 0);
  Check(gauge.trailing() == 127, "Life gauge advanced during pause or wait");
  gauge.Advance(2, 103, 0);
  Check(gauge.trailing() == 126, "Life gauge lost delayed damage");
  gauge.Advance(2.1, 105, 0);
  Check(gauge.trailing() == 103,
        "Second life change retained the wrong endpoint");
  for (int i = 1; i <= 20; ++i)
    gauge.Advance(2.1 + i / 60., 105, 0);
  Check(gauge.trailing() == 104, "Life gauge recovery did not advance by one");
  gauge.Advance(0, 127, 0);
  Check(gauge.trailing() == 127, "Life gauge survived rewind");

  // 离线回放要消费所有中间步。保护结束后归零，保险底色上不应残留之前的红色槽。
  RhythmGame empty(RhythmChart{{Target(60)}}, 2, false, true);
  empty.life = 0;
  gauge.Advance(29, 76, 0);
  for (int tick = 0; tick < 96; ++tick)
    gauge.Advance(30 + tick / 60., empty.life, 0);
  hud.begin();
  Check(hud.DrawPlay(empty, 32, "HARD", false, 0, &gauge) &&
            Visible(hud, "gam_cmn_gauge_insu_txt") &&
            !Visible(hud, "gam_cmn_gauge_bar_mid_red") &&
            !Visible(hud, "gam_cmn_gauge_bar_mid_safe") &&
            !Visible(hud, "gam_cmn_gauge_bar_mid"),
        "An empty protected gauge kept a stale damage stripe");
  gauge.Advance(0, 127, 0);

  for (bool insurance : {false, true}) {
    RhythmGame game(RhythmChart{{Target(60)}}, 2, false, insurance);
    for (int life : {63, 64, 75, 76}) {
      game.life = life;
      Render(hud, game, 59.);
      // 蓝、红变化层始终在下方。警报时最上方本色条也切成红色。
      Check(Visible(hud, "gam_cmn_gauge_bar_mid_red") &&
                Visible(hud, "gam_cmn_gauge_bar_mid_blue") &&
                Visible(hud, "gam_cmn_gauge_bar_mid") ==
                    (insurance || life >= 64),
            "Low-life warning must follow coarse HP and insurance");
    }
    auto draw = [&](double time) {
      gauge.Advance(time, game.life, game.life_bonus);
      hud.begin();
      Check(hud.DrawPlay(game, time, "HARD", false, 0, &gauge),
            "Life gauge AET unavailable");
    };
    game.life = 245;
    draw(59);
    game.life = 255;
    draw(59.1);
    Check(Visible(hud, "gam_cmn_gauge_bar_mid_blue") &&
              !Visible(hud, "gam_cmn_life_bonus_txt"),
          "Filling the gauge should not award a bonus");
    game.Advance(60, 1, 1);
    draw(60);
    draw(60.15);
    Check(Visible(hud, "gam_cmn_life_bonus_txt") &&
              Visible(hud, "gam_cmn_life_bonus_num_01") &&
              Visible(hud, "gam_cmn_life_bonus_num_00"),
          "Full-life bonus must use ROM text and digit anchors");
    draw(61.1);
    Check(!Visible(hud, "gam_cmn_life_bonus_txt"), "Expired life bonus");
  }
}

// 以 04a–04h 的原始 GPU 提交为依据检查音符、框体、得分和判定的遮挡顺序。
// 裁剪矩形取整到 1280×720，几何断言允许每侧一个逻辑像素。
void LayerOrder(HudRom& hud) {
  RhythmGame game(RhythmChart{{Target(0), Target(1, 1)}}, 2, false, true);
  game.Advance(.14, 0, 0);
  Render(hud, game, .29);
  auto index = [&](std::string_view name) {
    for (std::size_t i = 0; i < hud.Draws().size(); ++i) {
      const auto& draw = hud.Draws()[i];
      if (draw.sprite.image && draw.sprite.image->name == name && draw.alpha)
        return i;
    }
    throw std::runtime_error("Missing layer: " + std::string(name));
  };
  std::size_t last = 0;
  for (const char* key :
       {"button_sdw_maru", "tgt_maru", "target_hand", "button_maru",
        "frame_btm_ft", "frame_top_ft", "score_num_00", "gauge_bar_mid_blue",
        "gauge_bar_mid_red", "gauge_bar_mid", "gauge_bar_mid_safe",
        "gauge_safe_txt", "gauge_insu_txt", "valu_worst", "ene_base_bg_ft",
        "energy_num_00", "energy_num_per", "ene_border_line"}) {
    const auto current = index(std::string("gam_cmn_") + key);
    if (current <= last)
      throw std::runtime_error("Unexpected priority: " + std::string(key));
    last = current;
  }
  const auto& middle = hud.Draws()[index("gam_cmn_gauge_bar_mid")].sprite;
  const float end = 135.f + 1186.f * game.life / 255.f;
  Check(middle.left == 90 && middle.top == 40 &&
            std::abs(1.5f * middle.right - end) < 1.51f && middle.bottom == 55,
        "Life fill must extend behind both edge sprites");

  auto chord = Target(1, 1);
  chord.notes.push_back({2, 2, 300, 136});
  RhythmGame sync(RhythmChart{{chord}}, 2, false);
  Render(hud, sync, .6);
  Check(!Visible(hud, "gam_cmn_button_sdw_maru") &&
            !Visible(hud, "gam_cmn_button_sdw_batsu") &&
            Visible(hud, "gam_cmn_button_maru_sync"),
        "Synchronized buttons use their own outline");
}

// 两枚滑键可能方向相同。验证第一来源只点亮同侧成员，不能按共享轨道整个变色。
void SlideMembers(HudRom& hud) {
  for (int lane : {4, 5}) {
    auto group = Target(1);
    const int kind = lane == 4 ? 12 : 13;
    group.notes = {{kind, lane, 360, 136}, {kind, lane, 120, 136}};
    RhythmGame game(RhythmChart{{group}}, 2, false);
    game.AdvanceFrame(0, 1.f, {}, 16);
    RhythmInputFrame input{1 << lane, 1 << lane};
    input.slide_down[lane - 4] = 1;
    game.AdvanceFrame(1, 0, input, 16);
    Render(hud, game, 1);
    int left = 0, right = 0;
    for (const auto& draw : hud.Draws()) {
      const auto& q = draw.sprite;
      if (q.image && q.image->name == "gam_cmn_tgt_slide20_s")
        (q.left < 640 ? left : right) = draw.alpha;
    }
    Check(game.next == 0 && left && right &&
              (lane == 4 ? left < right : right < left),
          "Same-direction slide feedback must follow the member");
  }
}

// 过滤尚未派发的目标。校准修改只影响新目标，图标与判定共用原始剩余秒数。
void LiveTargets(HudRom& hud) {
  RhythmGame game(RhythmChart{{Target(1), Target(2, 1)}}, 2, false);
  game.AdvanceFrame(0., .25f, {}, 116);
  game.AdvanceFrame(.25, 0.f, {}, -100);
  const auto display =
      hud_internal::NoteDisplay::Sample(game.chart, 0, .25, 0, &game);
  Check(std::abs(display.duration - .9f) < 1e-6f &&
            std::abs(display.remaining - .65f) < 1e-6f &&
            std::abs(display.left - .65f / .9f) < 1e-6f,
        "Display ignored dispatched countdown");
  // 将绘画采样移到第二目标之后，未推进判定时仍只显示第一组。
  Render(hud, game, 1.5);
  Check(
      Visible(hud, "gam_cmn_tgt_sankaku") && !Visible(hud, "gam_cmn_tgt_maru"),
      "HUD dispatched a target by drawing ahead of the live clock");
  auto chord = Target(1);
  chord.notes.push_back(Target(1, 1).notes[0]);
  for (bool assist : {false, true}) {
    constexpr float errors[]{0.f, .05f, .08f, .11f};
    for (int i = 0; i < 4; ++i) {
      RhythmGame wrong(RhythmChart{{chord}}, 2, false);
      wrong.assist = assist;
      wrong.AdvanceFrame(0, 1 + errors[i], {}, 16);
      wrong.AdvanceFrame(1 + errors[i], 0.f, {.pressed = 5, .held = 5}, 16);
      Render(hud, wrong, 1.15 + errors[i]);
      const bool almost = assist && i < 3;
      const std::string stem =
          almost ? "gam_cmn_valu_almost0" : "gam_cmn_valu_wrong0";
      Check(wrong.last_code == i + 4 &&
                wrong.last_almost == (almost ? i + 1 : 0) &&
                Visible(hud, stem + std::to_string(i + 1)),
            "ALMOST and WRONG must share the original error code");
    }
  }
}

// 在原始达成率遮罩上检查同帧暂停、恢复和帧内叠加均不影响冻结的演奏画面。
void MaskAndPause(HudRom& hud) {
  RhythmGame game(RhythmChart{{Target(1), Target(2), Target(3), Target(4),
                               Target(5), Target(6)}},
                  2, false);
  game.Advance(1, 1, 1);
  Render(hud, game, 1);
  const auto held = hud.Draws();
  auto found = std::find_if(held.begin(), held.end(), [](const auto& draw) {
    return draw.mask.image && draw.mask.image->name == "gam_cmn_ene_msk";
  });
  Check(found != held.end() && found->mask.image->width == 1800 &&
            found->mask.image->height == 54,
        "Missing ROM energy matte");
  Check(hud.Pause(0, .25) && hud.Draws().size() > held.size() &&
            std::equal(held.begin(), held.end(), hud.Draws().begin()),
        "Pause overwrote held HUD");
  Render(hud, game, 1);
  Check(hud.Draws() == held, "Resume changed a held HUD frame");
}

// 前一击与新一击各自消散。与只保留最新一次命中的对照组比较左侧图层。
void Overlap(HudRom& hud) {
  auto left = Target(0.);
  auto right = Target(.16, 1);
  left.notes[0].x = 105;
  right.notes[0].x = 375;
  RhythmGame game(RhythmChart{{left, right}}, 2, false);
  game.Advance(0., 1, 1);
  game.Advance(.16, 2, 2);
  auto latest = game;
  latest.history.pop_front();
  auto layers = [&](const RhythmGame& g, double time) {
    Render(hud, g, time);
    return std::count_if(hud.Draws().begin(), hud.Draws().end(),
                         [](const auto& d) {
                           return d.sprite.right < 700 &&
                                  d.sprite.bottom > 120 && d.sprite.top < 590;
                         });
  };
  Check(layers(game, .20) > layers(latest, .20), "previous hit was cut short");
  Check(layers(game, .75) == layers(latest, .75), "previous hit never expired");
}

// 覆盖半帧判定、按错键、漏击和高连击数字的特殊动画。
void Judgement(HudRom& hud) {
  const float edge = 1.f / 120, outside = std::nextafter(edge, 1.f);

  struct Cue {
    double error;
    const char* image;
  };

  for (auto [error, name] :
       {Cue{-outside, "cool01"}, Cue{-edge, "cool04"}, Cue{0, "cool04"},
        Cue{edge, "cool04"}, Cue{outside, "cool03"}, Cue{-.05, "fine01"},
        Cue{.05, "fine03"}, Cue{.08, "safe"}, Cue{.11, "sad"}}) {
    RhythmGame game(RhythmChart{{Target(0)}}, 2, false);
    game.Advance(error, 1, 1);
    Render(hud, game, error + .15);
    if (!Visible(hud, std::string("gam_cmn_valu_") + name))
      throw std::runtime_error(std::string("missing judgement ") + name);
    if (game.combo)
      Check(Visible(hud, "gam_cmn_cmb_num_01"), "missing combo digit");
  }
  for (int i = 0; i < 4; ++i) {
    RhythmGame wrong(RhythmChart{{Target(0)}}, 2, false);
    constexpr double error[]{0, .05, .08, .11};
    wrong.Advance(error[i], 3, 3);
    Render(hud, wrong, error[i] + .15);
    Check(Visible(hud, "gam_cmn_valu_wrong0" + std::to_string(1 + i)),
          "wrong-key variant");
    Check(!Visible(hud, "gam_cmn_cmb_num_01"),
          "wrong key retained combo digits");
  }
  RhythmGame miss(RhythmChart{{Target(0)}}, 2, false);
  miss.Advance(.14, 0, 0);
  Render(hud, miss, .28);
  Check(Visible(hud, "gam_cmn_valu_worst"), "timeout artwork");

  // 第 2 帧的 100_b 合成使用 140% 缩放，普通三位数为 120%，按实际提交宽度比较。
  auto width = [&](int combo) {
    RhythmGame hit(RhythmChart{{Target(0)}}, 2, false);
    hit.combo = combo - 1;
    hit.Advance(0, 1, 1);
    Render(hud, hit, 2. / 60);
    for (const auto& draw : hud.Draws())
      if (draw.sprite.image && draw.sprite.image->name == "gam_cmn_cmb_num_01")
        return draw.sprite.right - draw.sprite.left;
    return 0;
  };
  int normal = width(101);
  Check(normal > 0 && width(100) > normal && width(150) > normal &&
            width(1000) > 0,
        "combo pulse or fourth digit");
}

// 检查连续滑动的分数增量、断链和 CHANCE 奖励的显示时段。
void Awards(HudRom& hud) {
  RhythmChart chart;
  for (int i = 0; i < 5; ++i) {
    auto& group = chart.groups.emplace_back(Target(1 + i * .1, 16));
    group.chain_head = i == 0;
    group.continuation = i > 0;
    group.chain_end = i == 4;
  }
  RhythmGame chain(chart, 2, false);
  chain.Advance(1, 32, 32);
  chain.Advance(1.11, 0, 32);
  Render(hud, chain, 1.18);
  Check(chain.slide_award.points == 10 &&
            Visible(hud, "gam_cmn_slide_num_plus") &&
            Visible(hud, "gam_cmn_slide_num_01"),
        "initial slide increment");
  chain.Advance(1.6, 0, 0);
  Check(chain.slide_award.points == 1040 && chain.slide_award.group == 4 &&
            std::abs(chain.slide_award.time - 1.4) < 1e-7,
        "MAX SLIDE timestamp or amount");
  Render(hud, chain, 1.8);
  Check(Visible(hud, "gam_cmn_txt_maxslide") &&
            Visible(hud, "gam_cmn_slide_num_plus") &&
            Visible(hud, "gam_cmn_slide_num_01") &&
            Visible(hud, "gam_cmn_slide_num_04"),
        "MAX SLIDE +1040");
  Render(hud, chain, 2.5);
  Check(!Visible(hud, "gam_cmn_txt_maxslide") &&
            !Visible(hud, "gam_cmn_slide_num_plus"),
        "expired MAX SLIDE");

  RhythmGame dropped(chart, 2, false);
  dropped.Advance(1, 32, 32);
  dropped.Advance(1.11, 0, 0);
  dropped.Advance(1.2, 32, 32);
  dropped.Advance(1.6, 0, 0);
  Render(hud, dropped, 1.8);
  Check(dropped.slide_award.points < 1000 &&
            !Visible(hud, "gam_cmn_txt_maxslide"),
        "broken chain got MAX SLIDE");

  auto bonus = Target(1);
  bonus.bonus = true;
  RhythmGame chance(RhythmChart{{bonus}}, 2, false);
  chance.Advance(1, 1, 1);
  Render(hud, chance, 1.2);
  Check(chance.chance_award.points == 10 &&
            Visible(hud, "gam_cmn_chance_num_plus") &&
            Visible(hud, "gam_cmn_chance_num_01"),
        "CHANCE points");
}

// 检查 HOLD 追加后保留第一段分数。MAX 额外奖励独立显示两秒，不与普通累计重复显示。
void HoldAwards(HudRom& hud) {
  RhythmGame game(RhythmChart{{Target(1, 4), Target(3, 5)}}, 2, false);
  game.Advance(1, 1, 1);
  game.Advance(1.15, 0, 1);
  Render(hud, game, 1.15);
  Check(!game.hold_score && !Visible(hud, "gam_cmn_sync_icon_sankaku") &&
            !Visible(hud, "gam_cmn_sync_num_plus"),
        "HOLD display must wait for the first segment");
  game.Advance(2, 0, 1);
  Render(hud, game, 2);
  Check(game.hold_score == 600 && Visible(hud, "gam_cmn_sync_icon_sankaku") &&
            !Visible(hud, "gam_cmn_sync_icon_maru") &&
            Visible(hud, "gam_cmn_sync_num_06"),
        "Single HOLD +600");
  game.Advance(3, 2, 3);
  game.Advance(4, 0, 3);
  Render(hud, game, 4);
  Check(game.hold_score == 2400 && Visible(hud, "gam_cmn_sync_icon_sankaku") &&
            Visible(hud, "gam_cmn_sync_icon_maru") &&
            Visible(hud, "gam_cmn_sync_num_02") &&
            Visible(hud, "gam_cmn_sync_num_04"),
        "Double HOLD +2400");
  game.Advance(8, 0, 3);
  Render(hud, game, 8.3);
  Check(game.hold_score == 10200 && Visible(hud, "gam_cmn_sync_info_txt5a") &&
            Visible(hud, "gam_cmn_sync_num_03") &&
            !Visible(hud, "gam_cmn_sync_icon_maru"),
        "MAX HOLD +3000");
  Render(hud, game, 10.);
  Check(!Visible(hud, "gam_cmn_sync_info_txt5a") &&
            !Visible(hud, "gam_cmn_sync_num_plus"),
        "Expired MAX HOLD");
}

// 图集横排 13 个等宽格。取绘制矩形中心逆变换后的列号，验证当前 ROM 的实际数字。
int ResultDigit(const HudRom& hud, int x, int y,
                std::string_view atlas = "nswgam_result_sco_num34x32") {
  for (const auto& d : hud.Draws()) {
    const auto& q = d.sprite;
    if (!q.image || q.image->name != atlas || d.alpha <= 0 || x < q.left ||
        x >= q.right || y < q.top || y >= q.bottom)
      continue;
    const auto& m = q.inverse;
    float u =
        m.a * (q.left + q.right) * .5f + m.c * (q.top + q.bottom) * .5f + m.x;
    return int(u * 13.f / q.image->width);
  }
  return -1;
}

// 结算条是同一张 720×46 的纹理。实际进度来自第二张图的遮罩宽度。
int RankWidth(const HudRom& hud) {
  for (const auto& draw : hud.Draws()) {
    if (draw.alpha <= 0 || !draw.sprite.image ||
        draw.sprite.image->name != "nswgam_result_rank_bar")
      continue;
    const auto& mask = draw.mask;
    Check(mask.image && mask.image->name == "nswgam_result_rank_bar_mask" &&
              mask.top >= 540 && mask.bottom <= 580,
          "Rank gauge must be masked in the third VP row");
    return mask.right - mask.left;
  }
  return 0;
}

// 使用本机原始门槛和合成，验证入场、跨级、回看与满级停帧。所有数值只在内存构造。
void RankResult(HudRom& hud, const Rom& rom) {
  const auto table = RankTable::Load(rom.root);
  const RankChange change{table.At(65), table.At(85)};
  RhythmGame game(RhythmChart{{Target(1), Target(2)}}, 2, false);
  game.Advance(1, 1, 1);
  game.Advance(2, 1, 1);
  game.Finish();
  constexpr std::string_view numbers = "nswgam_result_vp_num58x58";
  constexpr double intro = 65. / 60.;
  auto draw = [&](double seconds, const RankChange* rank) {
    hud.begin();
    Check(hud.RankEffectFrame() < 0 && !hud.RankGrowing(),
          "Previous rank state survived begin");
    Check(hud.DrawVp(game, "HARD", seconds, 12, 432, rank),
          "Missing VP result page");
  };
  draw(.5, &change);
  const int initial = RankWidth(hud);
  Check(initial > 440 && initial < 470 && hud.RankEffectFrame() < 0 &&
            !hud.RankGrowing(),
        "Rank should hold during VP entry");
  draw(intro, &change);
  Check(RankWidth(hud) == initial && hud.RankGrowing() &&
            ResultDigit(hud, 1066, 559, numbers) == 1 &&
            ResultDigit(hud, 1066, 316, numbers) == 2 &&
            ResultDigit(hud, 1066, 437, numbers) == 2,
        "VP digits and starting rank");
  // 升级时暂停增长，再填入剩余 16 点。升级特效和增长音使用独立的窗口。
  double t = 0;
  while (t < 10 && change.At(t).effect_frame < 1)
    t += 1. / 60;
  draw(intro + t, &change);
  Check(!hud.RankGrowing() && RankWidth(hud) >= 478,
        "Level break must pause the growth sound");
  while (t < 10 && change.At(t).total <= change.before.upper)
    t += 1. / 60;
  draw(intro + t, &change);
  Check(hud.RankGrowing() && hud.RankEffectFrame() >= 0,
        "Remaining points must restart the growth sound");
  // 取升级效果已展开的时刻，不把本地经验增速当作原版固定参数。
  while (t < 10 && change.At(t).effect_frame < 50)
    t += 1. / 60;
  Check(t < 10, "No level change in sample");
  draw(intro + t, &change);
  Check(std::abs(hud.RankEffectFrame() - change.At(t).effect_frame) < .01f &&
            Visible(hud, "nswgam_result_txt_rnk_r") &&
            ResultDigit(hud, 1066, 559, numbers) == 2,
        "Rank up must play independently of the 60-frame background");
  draw(12, &change);
  Check(RankWidth(hud) > 95 && RankWidth(hud) < 115 && !hud.RankGrowing() &&
            hud.RankEffectFrame() < 0 &&
            !Visible(hud, "nswgam_result_txt_rnk_r") &&
            ResultDigit(hud, 983, 525, numbers) == 0 &&
            ResultDigit(hud, 964, 525, numbers) == 2 &&
            ResultDigit(hud, 945, 525, numbers) == 10,
        "Final rank bar and +20 points");
  draw(.5, &change);
  Check(RankWidth(hud) == initial && hud.RankEffectFrame() < 0,
        "Replaying an earlier frame must be deterministic");
  const RankChange empty{table.At(69), table.At(69)};
  draw(12, &empty);
  Check(!RankWidth(hud) && ResultDigit(hud, 1066, 559, numbers) == 2 &&
            hud.RankEffectFrame() < 0,
        "An exact threshold must not leave the previous rank bar visible");
  const RankChange capped{table.At(6745), table.At(6745)};
  draw(12, &capped);
  Check(RankWidth(hud) >= 478 && hud.RankEffectFrame() < 0 &&
            !hud.RankGrowing() && ResultDigit(hud, 1035, 559, numbers) == 3 &&
            ResultDigit(hud, 1066, 559, numbers) == 9 &&
            ResultDigit(hud, 983, 525, numbers) == -1,
        "Level 39 requires a full bar without a second bonus");
  draw(12, nullptr);
  Check(!RankWidth(hud) && !hud.RankGrowing() &&
            ResultDigit(hud, 1066, 559, numbers) == -1 &&
            ResultDigit(hud, 1066, 316, numbers) == 2,
        "Legacy VP without rank must remain available");
}

// 第五行显示实际 7 次漏键与 70.00%。提前失败或练习不应出现新纪录动画。
void IneligibleResult(HudRom& hud) {
  for (bool practice : {false, true}) {
    RhythmChart chart;
    for (int i = 1; i <= 10; ++i)
      chart.groups.push_back(Target(30 + i));
    RhythmGame game(std::move(chart), 2, practice);
    if (practice)
      for (int i = 1; i <= 10; ++i)
        game.Advance(30 + i, 1, 1);
    game.Finish();
    Check(game.Cleared() == practice, "Practice and failed fixtures");
    hud.begin();
    Check(hud.DrawResult(game, "HARD", .4, false), "Result without record");
    const auto regular = hud.Draws();
    if (!practice) {
      Check(game.failed && ResultDigit(hud, 955, 410) == 7 &&
                ResultDigit(hud, 1026, 410) == 7 &&
                ResultDigit(hud, 1049, 410) == 0 &&
                ResultDigit(hud, 1081, 410) == 0 &&
                ResultDigit(hud, 1100, 410) == 0,
            "Failed result 7/10 must display 70.00%");
    }
    hud.begin();
    Check(hud.DrawResult(game, "HARD", .4, true) && regular == hud.Draws(),
          "Ineligible record layer");
  }
}

// 成绩评级与通关横幅独立，进入结算后不能保留旧的演奏图层。
void Result(HudRom& hud) {
  for (bool clear : {false, true}) {
    RhythmGame game(RhythmChart{{Target(1), Target(2)}}, 2, false);
    game.Advance(clear ? 1 : 1.05, 1, 1);
    game.Advance(2.08, 1, 1);
    game.Finish();
    hud.begin();
    if (!hud.DrawResult(game, "HARD", .4, false))
      throw std::runtime_error(hud.Status());
    Check(Visible(hud, "nswgam_result_value_std"), "HARD result grade");
    Check(Visible(hud, "nswgam_result_txt_clr") == clear &&
              Visible(hud, "nswgam_result_txt_nclr") != clear,
          "HARD grade and clear banner separation");
    Check(!Visible(hud, "gam_cmn_chance_num_plus"),
          "stale gameplay layers in result");
  }
}

// 中途调整时机后，演奏总分仍能从 500 增至 1000，ROM 结算应保留冻结的 500。
// 用总分专属大字图集提取每一位，避开五类判定数和达成率的小字图块。
void FrozenResult(HudRom& hud) {
  RhythmGame game(RhythmChart{{Target(1), Target(2)}}, 2, false);
  game.Advance(1, 1, 1);
  game.FreezeScore();
  game.Advance(2, 1, 1);
  game.Finish();
  Check(game.score == 1000 && game.ResultScore().total == 500,
        "Frozen score fixture");
  hud.begin();
  Check(hud.DrawResult(game, "HARD", 2., false), "Frozen score result");
  constexpr auto kDigits = "nswgam_result_sco_num46x44";
  int total = 0;
  int place = 1;
  for (const auto& draw : hud.Draws()) {
    const auto& q = draw.sprite;
    if (!q.image || q.image->name != kDigits || draw.alpha <= 0)
      continue;
    const int digit = ResultDigit(hud, int((q.left + q.right) * .5f),
                                  int((q.top + q.bottom) * .5f), kDigits);
    Check(digit >= 0 && digit <= 9, "Frozen score digit");
    total += place * digit;
    place *= 10;
  }
  Check(total == 500 && place == 1000,
        "Result displayed live score after timing adjustment");
}

// 录屏 298–311s 的不同阶段分开抽样。输入为合成失败局，背景、按钮和数字必须来自 ROM。
void ResultSequence(HudRom& hud) {
  RhythmChart chart;
  for (int i = 1; i <= 10; ++i)
    chart.groups.push_back(Target(30 + i));
  RhythmGame failed(std::move(chart), 2, false);
  failed.Finish();
  hud.begin();
  Check(hud.DrawFailure(failed, 37.13, "HARD", false, .2f, .9) &&
            Visible(hud, "gam_cmn_fail_info_txt_f") &&
            Visible(hud, "gam_cmn_fail_info_txt_dt"),
        "FAILED lettering");
  hud.begin();
  Check(hud.DrawRating(failed, "HARD", 2.5) &&
            Visible(hud, "nswgam_result_txt_nclr_r") &&
            Visible(hud, "nswgam_result_txt_ahv_num_00") &&
            !Visible(hud, "gam_cmn_fail_info_txt_f") &&
            !Visible(hud, "nswgam_result_value_mstk"),
        "NOT CLEAR title");
  hud.begin();
  Check(hud.DrawResult(failed, "HARD", .2, false, true) &&
            !Visible(hud, "nswgam_result_value_mstk"),
        "Grade entered early");
  hud.begin();
  Check(hud.DrawResult(failed, "HARD", 1.8, false, true) &&
            Visible(hud, "nswgam_result_value_mstk") &&
            ResultDigit(hud, 955, 410) == 7,
        "MISSxTAKE details");
  Check(hud.ResultActions(1, .5) &&
            Visible(hud, "nswgam_game_topmenu_txt_02") &&
            Visible(hud, "nswgam_game_topmenu_txt_05_on"),
        "Result action selection");
  Check(hud.ResultAt(640, 310) == 0 && hud.ResultAt(640, 408) == 1 &&
            hud.ResultAt(20, 20) == -1,
        "Result action hit regions");
}

// HI SPEED 只压缩飞行时段。HIDDEN 和 SUDDEN 保留目标，交替显示移动符号与轨迹。
void NoteOptions(HudRom& hud) {
  RhythmChart chart{{Target(1)}};
  chart.longest_flight = 1;
  RhythmGame game(std::move(chart), 2, false);
  hud.SetModifier(1);
  Render(hud, game, .25);
  Check(!Visible(hud, "gam_cmn_tgt_sankaku") &&
            Visible(hud, "gam_cmn_icon_op_his_a"),
        "HI SPEED start");
  Render(hud, game, .75);
  Check(Visible(hud, "gam_cmn_tgt_sankaku") &&
            Visible(hud, "gam_cmn_button_sankaku"),
        "HI SPEED active");
  for (int mode : {2, 3}) {
    hud.SetModifier(mode);
    for (double t : {.25, .75}) {
      Render(hud, game, t);
      Check(Visible(hud, "gam_cmn_tgt_sankaku") &&
                Visible(hud, "gam_cmn_button_sankaku") ==
                    ((t < .5) == (mode == 2)),
            "HIDDEN or SUDDEN visibility");
    }
  }
  Check(game.next == 0 && game.score == 0 && game.chart.groups[0].spawn == 0,
        "Display modifiers changed the chart");
  game.Advance(1, 1, 1);
  game.Finish();
  hud.begin();
  Check(hud.DrawResult(game, "HARD", 0, false) && game.Cleared() &&
            Visible(hud, "nswgam_result_icon_op_sud_a"),
        "Option icon missing");
  hud.SetModifier(0);
}

// 直接检查原始合成实际提交的 SPR 图块，不能只比图层名。每行按上右下左，
// 0、1、2 分别为几何、XABY、YBAX，3、4、5 为三种方向图案。
void MelodyIcons(HudRom& hud) {
  constexpr int layouts[][4]{
      {0, 0, 0, 0}, {3, 0, 0, 3}, {0, 0, 3, 3}, {3, 3, 0, 0}, {3, 3, 3, 3},
      {1, 1, 1, 1}, {4, 1, 1, 4}, {1, 1, 4, 4}, {4, 4, 1, 1}, {2, 2, 2, 2},
      {5, 2, 2, 5}, {2, 2, 5, 5}, {5, 3, 2, 2}};
  static_assert(std::size(layouts) == HudRom::kIconStyles);
  constexpr const char* faces[][4]{{"sankaku", "maru", "batsu", "shikaku"},
                                   {"xbtn", "abtn", "bbtn", "ybtn"},
                                   {"ybtn", "bbtn", "abtn", "xbtn"},
                                   {"t", "r", "b", "l"},
                                   {"t", "r", "b", "l"},
                                   {"top", "", "bottom", "left"}};
  constexpr const char* xbox_buttons[]{"xbox_btn_y", "xbox_btn_b", "xbox_btn_a",
                                       "button_xbtn"};
  constexpr const char* xbox_holds[]{"ybtn2", "bbtn2", "abtn2", "batsu"};
  auto require = [&](int style, int lane, const std::string& sprite) {
    if (!Visible(hud, "gam_cmn_" + sprite))
      throw std::runtime_error("style " + std::to_string(style) + " lane " +
                               std::to_string(lane) + " missing " + sprite);
  };
  for (int style = 0; style < HudRom::kIconStyles; ++style) {
    hud.SetRhythmIcons(style);
    for (int lane = 0; lane < 4; ++lane) {
      int variant = layouts[style][lane];
      std::string face = faces[variant][lane];
      for (bool sync : {false, true}) {
        for (bool hold : {false, true}) {
          auto group = Target(1, lane + (hold ? 4 : 0));
          if (sync)
            group.notes.push_back(Target(1, (lane + 1) % 4).notes.front());
          RhythmChart chart{{group}};
          chart.longest_flight = 1;
          RhythmGame game(std::move(chart), 2, false);
          Render(hud, game, .5);
          std::string fixed = (variant == 5 ? "xbox_tgt_" : "tgt_") + face;
          std::string moving = (variant == 5   ? "xbox_btn_"
                                : variant >= 3 ? "btn_"
                                               : "button_") +
                               face;
          if (variant == 2)
            moving = xbox_buttons[lane];
          if (sync) {
            fixed += variant >= 3 ? "_sync" : "_s";
            moving += "_sync";
          }
          require(style, lane, fixed + (variant == 4 ? "2" : ""));
          require(style, lane, moving + (variant == 4 ? "2" : ""));
          if (!hold || sync)
            continue;
          game.Advance(1, 1 << lane, 1 << lane);
          game.Advance(2, 0, 1 << lane);
          Render(hud, game, 2);
          std::string held = variant == 2 ? xbox_holds[lane] : face;
          if (variant >= 3)
            held = std::string(faces[0][lane]) + "_0" +
                   std::to_string(variant - 2);
          require(style, lane, "sync_icon_" + held);
          Check(game.hold_score == 600, "melody artwork changed HOLD");
        }
      }
    }
  }
  RhythmChart chart{{Target(1)}};
  chart.longest_flight = 1;
  RhythmGame invalid(std::move(chart), 2, false);
  for (int style : {-1, 13}) {
    hud.SetRhythmIcons(style);
    Render(hud, invalid, .5);
    require(style, 0, "tgt_sankaku");
  }
  hud.SetRhythmIcons(0);
}

// 教学难度标签属于 nswgam_game，保护图层属于 gam_cmn。两个图集都必须可用。
void Tutorial(const Rom& rom) {
  Song song;
  song.id = 832;
  song.tutorial = true;
  HudRom hud(rom, song);
  RhythmGame game(RhythmChart{{Target(1)}}, 1, false, true);
  for (double start : {0., 1.75}) {
    game.chart.music_start = start;
    for (double t : {20., 29.1, 34.2, 39.9, 40.}) {
      hud.begin();
      Check(hud.DrawPlay(game, t - start, "NORMAL", false, 0) &&
                Visible(hud, "nswgam_game_lv_info_tut") &&
                Visible(hud, "gam_cmn_gauge_insu_txt"),
            "Tutorial header");
      Check(Visible(hud, "gam_cmn_gauge_safe_txt") == (t < 40) &&
                Visible(hud, "gam_cmn_life_safe_num_01") == (t == 29.1) &&
                Visible(hud, "gam_cmn_life_safe_num_05") == (t == 34.2) &&
                Visible(hud, "gam_cmn_life_safe_num_00") ==
                    (t == 29.1 || t == 39.9),
            "Safety countdown");
    }
  }
}

// 语言包的 AET 仍以原始设计坐标定位五个按钮。以点击接口遍历逻辑画布，避免硬编码译文宽度。
void LocalizedHud(const Rom& rom) {
  Song song;
  song.id = 262;
  const auto table = RankTable::Load(rom.root);
  const RankChange rank{table.At(95), table.At(100)};
  int loaded{};
  for (const auto& entry : kMenuLanguages) {
    MenuLocale pack(rom, entry.code);
    if (entry.code != "ja") {
      if (!pack.HasPair("nswgam_game"))
        continue;
      ++loaded;
    }
    HudRom hud(rom, song, entry.code);
    MaskAndPause(hud);
    std::array<bool, 5> slots{};
    for (int y = 0; y < 720; y += 8)
      for (int x = 0; x < 1280; x += 8)
        if (int i = hud.PauseAt(float(x), float(y)); i >= 0)
          slots.at(i) = true;
    for (int i = 0; i < 5; ++i) {
      hud.begin();
      Check(slots[i] && hud.Pause(i, .2) && hud.Draws().size() > 1,
            "Missing localized pause slot");
    }
    RhythmGame game(RhythmChart{{Target(1), Target(2)}}, 2, false);
    game.Finish();
    hud.begin();
    if (!hud.DrawResult(game, "HARD", .4, false))
      throw std::runtime_error(hud.Status());
    auto jacket = pack.Atlas("sel_pv262").at("song_jk262").Decode();
    sprites::Premultiply(jacket, sprites::Pixels::kColor);
    bool found = std::any_of(
        hud.Draws().begin(), hud.Draws().end(), [&](const auto& command) {
          auto* image = command.sprite.image;
          return image && image->name == "nswgam_result_song_jk_dummy" &&
                 image->rgba == jacket.rgba;
        });
    Check(found, "Incorrect localized result jacket");
    Check(hud.ResultActions(0, .5) && hud.ResultAt(640, 310) == 0 &&
              hud.ResultAt(640, 408) == 1,
          "Localized result choice");
    hud.begin();
    Check(hud.DrawVp(game, "HARD", 3, 10, 90, &rank) && RankWidth(hud) > 190 &&
              RankWidth(hud) < 210 && Visible(hud, "nswgam_result_rank_txt") &&
              hud.RankEffectFrame() < 0,
          "Localized rank layout");
  }
  std::cout << loaded << " optional ROM HUD languages checked.\n";
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc != 2)
      throw std::runtime_error("expected ROM folder");
    anydiva::Rom rom;
    rom.root = argv[1];
    anydiva::Song song;
    song.id = 832;
    anydiva::HudRom hud(rom, song);
    MaskAndPause(hud);
    LifeDisplay(hud);
    LayerOrder(hud);
    SlideMembers(hud);
    LiveTargets(hud);
    Overlap(hud);
    Judgement(hud);
    Awards(hud);
    HoldAwards(hud);
    Result(hud);
    FrozenResult(hud);
    IneligibleResult(hud);
    ResultSequence(hud);
    RankResult(hud, rom);
    NoteOptions(hud);
    MelodyIcons(hud);
    Tutorial(rom);
    LocalizedHud(rom);
    std::cout << "ROM HUD passed, " << hud.Status() << '\n';
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "ROM HUD failed: " << e.what() << '\n';
    return 1;
  }
}
