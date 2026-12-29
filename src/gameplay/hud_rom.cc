#include "gameplay/hud_rom.h"

#include <array>
#include <bit>
#include <numbers>

#include "gameplay/hud_life.h"
#include "gameplay/note_display.h"
#include "gameplay/note_ribbon.h"
#include "gameplay/progression.h"
#include "gameplay/rhythm.h"
#include "menu/menu_locale.h"
#include "resources/rom.h"
#include "sprites/song_art.h"

namespace anydiva {
namespace {

using namespace sprites;
constexpr float kUiScale = 1280.f / 1920.f;
constexpr Affine kViewport{kUiScale, 0, 0, kUiScale};
constexpr const char* kShapes[]{"sankaku", "maru", "batsu", "shikaku"};
constexpr const char* kPauseButtons[]{"resume", "retry", "timing", "option",
                                      "back"};
constexpr const char* kModifiers[]{"", "hispeed", "hidden", "sudden"};
constexpr const char* kHoldLayers[]{"", "sync_info_single", "sync_info_double",
                                    "sync_info_triple", "sync_info_quadruple"};
// 273D10 的异键追加独立使用 BEAB10 表。首格沿用双键，合法追加至少两键。
constexpr const char* kHoldAddLayers[]{
    "", "sync_info_double_add", "sync_info_double_add", "sync_info_triple_add",
    "sync_info_quadruple_add"};
constexpr const char* kPlaces[]{"001", "010", "100", "1000"};
// 04a–04h 的单键顶点色。左右滑动暂沿用原有金色，抓帧未覆盖其配色。
constexpr std::uint32_t kTrailColors[]{0xf1ffaf, 0xee4449, 0xb4ffff,
                                       0xffceff, 0xffad32, 0xffad32};

constexpr const char* kDirectionSuffix[]{"", "_01", "_02", "_03"};

// 固定目标、飞行按钮和 HOLD 栏的三张表不是同一命名规则。
// Xbox 左键在 BEB190 复用 button_xbtn，273814 的 HOLD 图块 08D0 是 sync_icon_batsu。
struct MelodyFamily {
  const char* target[4];
  const char* button[4];
  const char* hold[4];
};

constexpr MelodyFamily kLetters{
    {"xbtn", "abtn", "bbtn", "ybtn"},
    {"button_xbtn", "button_abtn", "button_bbtn", "button_ybtn"},
    {"xbtn", "abtn", "bbtn", "ybtn"}};
constexpr MelodyFamily kXbox{
    {"ybtn", "bbtn", "abtn", "xbtn"},
    {"button2_ybtn", "button2_bbtn", "button2_abtn", "button_xbtn"},
    {"ybtn2", "bbtn2", "abtn2", "batsu"}};

struct MelodyLayers {
  std::string target[2][2];  // HOLD、同押
  std::string button[2];     // 同押
  std::string shadow;        // 普通单键独立投影，同押只提交飞行键。
  std::string hold;
};

// 演奏与结算图集的难度后缀不同，选层前统一映射。
std::string Difficulty(std::string_view label, bool result) {
  if (label.ends_with("EX EXTREME"))
    return result ? "extreme_ex" : "extreme_extra";
  if (label.ends_with("EXTREME"))
    return "extreme";
  if (label.ends_with("HARD"))
    return "hard";
  if (label.ends_with("NORMAL"))
    return "normal";
  return "easy";
}

using Pt = hud_internal::RibbonPoint;

// 谱面轨迹先在 480×272 上求值，再映射到 1920×1080 的 AET 舞台。
Pt Pos(const RhythmNote& n, float left = 0) {
  auto [x, y] = n.Flight(left);
  return {x * 4, y * (1080.f / 272)};
}

struct Slot {
  float x{}, y{}, w{}, h{}, sx{}, sy{}, alpha{};

  // 按钮布局与指针已换算到 1920×1080 设计空间，空槽永远不可点击。
  bool Contains(float px, float py) const {
    return w > 0 && h > 0 && std::abs(x - px) * 2 <= w &&
           std::abs(y - py) * 2 <= h;
  }
};

struct Painter {
  SceneImage empty;
  Canvas canvas{empty};
  SceneImage black{1, 1, {0, 0, 0, 255}, 1},
      white{1, 1, {255, 255, 255, 255}, 2};
  std::uint64_t revision = 2;
  int visits{};
  int modifier{};
  int clear_marks{};

  // 演奏和暂停共用一张 1×1 黑色纹理，透明度以 0–1 传入。
  void Dim(float alpha) {
    if (!(alpha > 0))
      return;
    Quad q({}, kScreenW, kScreenH);
    q.Bind(black);
    canvas.Draw(q, 3, std::clamp(alpha, 0.f, 1.f));
  }

  // 在两个操作按钮后方增加横带。保持透明度叠加顺序，不能同时压暗按钮本身。
  void ShadeBand(float center_y, float height, float alpha) {
    Region(black, {1920, 0, 0, height, 0, center_y - height * .5f}, alpha);
  }

  // 轨迹切片用单位遮罩裁到自身旋转矩形内，避免露出同图集的相邻区域。
  void Region(const SceneImage& im, Affine rect, float alpha, float u = 0,
              float v = 0, float du = 1, float dv = 1) {
    Quad q(kViewport * rect, 1, 1);
    if (!q.Visible())
      return;
    Quad clip = q;
    q.inverse = Affine{du, 0, 0, dv, u, v} * q.inverse;
    q.Bind(im);
    if (du == 1 && dv == 1 && u == 0 && v == 0)
      canvas.Draw(q, 3, alpha);
    else {
      clip.Bind(white);
      canvas.Draw(q, 3, alpha, &clip);
    }
  }
};

struct Sheet {
  Painter& p;
  Bank bank;
  std::string prefix;
  Atlas atlas;
  std::map<std::pair<const Tile*, Pixels>, SceneImage> cache;

  // 从主合成向前补齐可单独播放的子层，同名入口优先使用主合成记录。
  Sheet(Painter& painter, const Rom& rom, const std::string& name)
      : p(painter),
        bank(Read(AnimationPath(rom.root, name), 64u << 20)),
        prefix(name + "_"),
        atlas(Load(rom.root, name)) {
    if (atlas.empty())
      throw std::runtime_error("Missing SPR " + name);
    for (auto comp = bank.comps.rbegin(); comp != bank.comps.rend(); ++comp)
      for (const auto& layer : *comp)
        bank.roots.try_emplace(layer.name, &layer);
  }

  // 关键动画缺失时仅放弃当前画页，其他 HUD 资源仍由 HudRom 独立持有。
  void Require(std::initializer_list<const char*> names) const {
    for (const char* key : names)
      if (!bank.roots.contains(key))
        throw std::runtime_error(std::string("Missing AET ") + key);
  }

  // 坐标与图块名称相同也可能有多种透明度用途。缓存与图集同寿命，版本号在整个 HUD 内唯一。
  const SceneImage* Image(const std::string& name,
                          Pixels usage = Pixels::kColor) {
    auto it = atlas.find(name);
    if (it == atlas.end())
      return nullptr;
    auto [slot, fresh] = cache.try_emplace(std::make_pair(&it->second, usage));
    if (fresh) {
      slot->second = it->second.Decode();
      Premultiply(slot->second, usage);
      slot->second.revision = ++p.revision;
      slot->second.name = prefix + it->first;
    }
    return &slot->second;
  }

  // 以设计画布上的中心坐标提交图块。负宽度可绘制计量条的镜像边缘。
  void Sprite(const std::string& key, float x, float y, float w, float h,
              float alpha = 1) {
    if (auto im = Image(key))
      p.Region(*im, {w, 0, 0, h, x - w * .5f, y - h * .5f}, alpha);
  }

  void Sprite(const std::string& key, Slot s) {
    Sprite(key, s.x, s.y, s.w, s.h, s.alpha);
  }

  // frame 为父合成帧。调用方按当前请求链选择像素变体，遮罩始终保留原始 alpha。
  bool Bind(Quad& q, const Layer& layer, float frame, Pixels usage) {
    if (!q.Visible())
      return false;
    const auto* name = layer.Source(frame);
    if (!name || !name->starts_with(prefix))
      return false;
    auto key = name->substr(prefix.size());
    auto im = Image(key, usage);
    if (!im && key.ends_with('_')) {
      im = Image(key.substr(0, key.size() - 1), usage);
      const auto& video = *layer.video;
      if (im && (im->width != video.width || im->height != video.height))
        return false;
    }
    if (im)
      q.Bind(*im);
    return im != nullptr;
  }

  // 菜单锚点可能隐藏或挂在无帧视频上，定位时沿用父层变换，但单独遍历。
  using Layout = std::map<std::string, Slot>;
  Layout layout;

  // 入口确定坐标精度后，子合成、遮罩和锚点共用同一种规则。f 始终保留小数帧。
  void Visit(const Layer& l, float f, Affine parent, float alpha, bool locate,
             PixelGrid grid, int depth = 0) {
    if (++p.visits > 100000 || depth >= 32 || !l.Contains(f) ||
        (!locate && !l.active))
      return;
    auto m = parent * l.Project(f, grid);
    alpha *= l.Opacity(f);
    if (!locate && !(alpha > .001f))
      return;
    if (l.video) {
      if (locate) {
        if (!l.name.starts_with("p_"))
          return;
        auto [x, y] = l.LayoutAnchor(f, m);
        float sx = std::hypot(m.a, m.b), sy = std::hypot(m.c, m.d);
        layout.try_emplace(l.name, Slot{x, y, sx * l.video->width,
                                        sy * l.video->height, sx, sy, alpha});
      } else {
        Quad q(kViewport * m, l.video->width, l.video->height);
        if (Bind(q, l, f, PixelsFor(l.blend)))
          p.canvas.Draw(q, l.blend, alpha);
      }
    } else if (l.children) {
      auto local = l.Time(f);
      const auto& children = *l.children;
      for (int i = int(children.size()) - 1; i >= 0; --i) {
        const auto& child = children[i];
        if (locate || child.matte == TrackMatte::kNone || !i) {
          Visit(child, local, m, alpha, locate, grid, depth + 1);
          continue;
        }
        const auto& cut = children[--i];
        if (!child.active || !child.video || !cut.video ||
            !child.Contains(local) || !cut.Contains(local))
          continue;
        Quad front(kViewport * m * child.Project(local, grid),
                   child.video->width, child.video->height);
        Quad mask(kViewport * m * cut.Project(local, grid), cut.video->width,
                  cut.video->height);
        // 与演出图层一致，关联的两张精灵由链首遮罩决定混合状态。
        if (Bind(front, child, local, PixelsFor(cut.blend)) &&
            Bind(mask, cut, local, PixelsFor(cut.blend, child.matte)))
          p.canvas.Draw(front, cut.blend,
                        alpha * child.Opacity(local) * cut.Opacity(local),
                        &mask);
      }
    }
  }

  // f 从指定入口的首帧开始计数。未指定纵向比例时使用与横向相同的缩放。
  void At(const std::string& key, float f, Pt pt = {}, float alpha = 1,
          float scale = 1, float sy = -1) {
    auto it = bank.roots.find(key);
    if (it == bank.roots.end())
      return;
    const auto& l = *it->second;
    Visit(l, l.start + f, {scale, 0, 0, sy < 0 ? scale : sy, pt.x, pt.y}, alpha,
          false, l.EntryGrid());
  }

  // 每次重新定位仅保留当前入口的锚点，查找失败时不会借用前一个面板的按钮位置。
  void Locate(const std::string& key, float frame, Pt origin = {}) {
    layout.clear();
    auto it = bank.roots.find(key);
    if (it != bank.roots.end())
      Visit(*it->second, it->second->start + frame,
            {1, 0, 0, 1, origin.x, origin.y}, 1, true, it->second->EntryGrid());
  }

  // 缺少定位层时使用透明空槽，避免在画布左上角错误绘制。
  Slot GetPoint(const std::string& key) const {
    auto it = layout.find(key);
    return it == layout.end() ? Slot{} : it->second;
  }

  // 取入场自身的有效区间，不把第一帧或最后一帧重复播放一次。
  // 部分原始合成以空格分隔后缀，入口与循环名必须分别解析。
  void Enter(const std::string& entry, const std::string& loop, float age) {
    auto duration = [&](const std::string& name) {
      auto it = bank.roots.find(name);
      return it == bank.roots.end()
                 ? 0.f
                 : std::max(0.f, it->second->end - it->second->start);
    };
    const float start = duration(entry);
    if (age < start) {
      At(entry, age);
      return;
    }
    const float cycle = duration(loop);
    if (cycle > 0)
      At(loop, std::fmod(age - start, cycle));
  }
};

struct Play : Sheet {
  std::array<SceneImage, 7> trails;
  std::array<MelodyLayers, 4> melody;
  int icon_style = -1;

  // 仅在切换样式时解析名称。旧图集缺少某一变体时保留该轨道的默认几何图标。
  void SelectIcons(int style) {
    if (style < 0 || style >= HudRom::kIconStyles)
      style = 0;
    if (style == icon_style)
      return;
    const int layout = HudRom::IconFamily(style);
    const auto& family = layout == 2 ? kXbox : kLetters;
    for (int lane = 0; lane < 4; ++lane) {
      auto& names = melody[lane];
      const int arrow = HudRom::IconDirection(style, lane);
      const char* suffix = kDirectionSuffix[arrow];
      const bool shape = layout == 0 || arrow;
      const std::string face = kShapes[lane];
      const std::string target = shape ? face : family.target[lane];
      const std::string button = shape ? "button_" + face : family.button[lane];
      for (int sync : {0, 1}) {
        const char* pair = sync ? "_sync" : "";
        auto& key = names.button[sync];
        key = button + pair + suffix;
        if (!bank.roots.contains(key))
          key = "button_" + face + pair;
        for (int hold : {0, 1}) {
          const char* variant = hold ? (sync ? "_synchold" : "_hold") : pair;
          auto& fixed = names.target[hold][sync];
          fixed = "target_" + target + variant + suffix;
          if (!bank.roots.contains(fixed))
            fixed = "target_" + face + variant;
        }
      }
      names.shadow = "shadow_" + target + suffix;
      if (!bank.roots.contains(names.shadow))
        names.shadow = "shadow_" + face;
      names.hold = "sync_icon_" + (shape ? face : family.hold[lane]) + suffix;
      if (!atlas.contains(names.hold))
        names.hold = "sync_icon_" + face;
    }
    icon_style = style;
  }

  // 保留同押图集原色，其余六轨在初始化时预乘各自的衰减色，避免每帧重解码。
  Play(Painter& painter, const Rom& rom) : Sheet(painter, rom, "gam_cmn") {
    Require({"frame_up", "frame_bottom", "life_gauge", "song_energy_base",
             "target_maru", "button_maru", "target_slide18_l",
             "value_text_cool01"});
    SelectIcons(0);
    for (int i = 0; i < 7; ++i) {
      bool multi = i == 6;
      auto tile = atlas.find(multi ? "kiseki_sync" : "kiseki");
      if (tile == atlas.end())
        continue;
      auto& strip = trails[i];
      // Canvas 用裁剪而非循环采样。把图块水平平铺两次，跨 U=1 的片段
      // 就能使用一次采样。普通轨迹只用翻转后的上半图，另一半属于其他效果。
      const auto image = tile->second.Decode();
      strip.width = image.width * 2;
      strip.height = multi ? image.height : image.height / 2;
      strip.revision = ++p.revision;
      strip.name = tile->first;
      strip.rgba.resize(strip.width * strip.height * 4);
      for (int y = 0; y < strip.height; ++y)
        for (int x = 0; x < strip.width; ++x) {
          const auto* src =
              image.rgba.data() + 4 * (y * image.width + x % image.width);
          auto* dst = strip.rgba.data() + 4 * (y * strip.width + x);
          std::copy_n(src, 4, dst);
          if (!multi)
            for (int j = 0; j < 3; ++j)
              dst[j] = std::uint8_t(kTrailColors[i] >> (16 - j * 8));
        }
      Premultiply(strip, Pixels::kColor);
    }
  }

  // 按原版的 20 个截面建立相邻矩形。画布不支持逐顶点色，取两端平均亮度，
  // 斜边略微重叠以免低分辨率下产生接缝。UV 和时间均按推进后的位置计算。
  void Ribbon(const SceneImage& strip, const hud_internal::NoteDisplay& display,
              const std::array<Pt, hud_internal::kRibbonPoints>& points,
              Pt axis, bool sync) {
    const float length = std::hypot(axis.x, axis.y);
    if (length < .01f || !strip.height)
      return;
    const float scale = display.TargetScale();
    const float elapsed = display.duration - display.remaining;
    const float width = hud_internal::RibbonWidth(axis.x, axis.y);
    for (int i = 1; i < hud_internal::kRibbonPoints; ++i) {
      const float alpha = (hud_internal::RibbonAlpha(i - 1, sync, scale) +
                           hud_internal::RibbonAlpha(i, sync, scale)) /
                          510.f;
      if (!alpha)
        continue;
      const Pt start = points[i - 1];
      const float dx = points[i].x - start.x, dy = points[i].y - start.y;
      const float len = std::hypot(dx, dy);
      if (len < .5f)
        continue;
      const float extend = 1 + .4f / len;
      const float norm = (sync ? -1.f : 1.f) * width / length;
      const float nx = -axis.y * norm, ny = axis.x * norm;
      const float a = hud_internal::RibbonU(elapsed, i - 1, sync);
      const float b = hud_internal::RibbonU(elapsed, i, sync);
      const float u = a - std::floor(std::min(a, b));
      p.Region(strip,
               {dx * extend, dy * extend, nx, ny, start.x - nx * .5f,
                start.y - ny * .5f},
               display.alpha * alpha, u * .5f, 0, (b - a) * .5f, 1);
    }
  }

  // 已飞行时间不足时把尾端截在出生位置。静态预览没有帧历史，用固定间隔代替。
  void Trail(const RhythmGame& game, const RhythmNote& note,
             const hud_internal::NoteDisplay& display) {
    if (display.duration <= 0 || display.left >= 1)
      return;
    std::array<Pt, hud_internal::kRibbonPoints> points;
    for (int i = 0; i < hud_internal::kRibbonPoints; ++i) {
      const float age =
          game.DisplayStep() > 0 ? game.PreviousStepAge(i) : i / 30.f;
      points[i] =
          Pos(note, std::min(1.f, display.left + age / display.duration));
    }
    const float angle = note.angle * std::numbers::pi_v<float> / 180;
    Ribbon(trails[note.lane], display, points,
           {std::sin(angle), -std::cos(angle)}, false);
  }

  // 同押的纹理连接飞行键，端点在屏外时中间仍可能穿过整个可见区域。
  void Connect(const RhythmGroup& group,
               const hud_internal::NoteDisplay& display) {
    std::array<Pt, 4> buttons;
    std::transform(group.notes.begin(), group.notes.end(), buttons.begin(),
                   [&](const auto& n) { return Pos(n, display.left); });
    for (const auto& [a, b] : hud_internal::SyncEdges(
             std::span(buttons).first(group.notes.size()))) {
      std::array<Pt, hud_internal::kRibbonPoints> points;
      for (int i = 0; i < hud_internal::kRibbonPoints; ++i) {
        const float weight = i / float(hud_internal::kRibbonPoints - 1);
        points[i] = {std::lerp(a.x, b.x, weight), std::lerp(a.y, b.y, weight)};
      }
      Ribbon(trails[6], display, points, {b.x - a.x, b.y - a.y}, true);
    }
  }

  // 固定靶与指针使用推进前的相位。只在越过到达点后缩放固定靶，130 ms
  // 是最外层判定窗口。04f 与 04h 的目标各缩为 0.36485、0.68312，飞行键仍为原大。
  void DrawTarget(const RhythmNote& note,
                  const hud_internal::NoteDisplay& display, bool multi,
                  bool continuation, bool hit) {
    const float scale = display.TargetScale();
    if (!scale)
      return;
    const Pt point = Pos(note);
    const float alpha = hit ? .52f : 1.f;
    if (note.lane < 4) {
      At(melody[note.lane].target[note.Hold()][multi], display.Phase(), point,
         alpha, scale);
    } else {
      std::string key = continuation ? "target_slide26_" : "target_slide18_";
      key += note.lane == 4 ? 'l' : 'r';
      At(multi ? key + "_sync" : key, display.Phase(), point, alpha, scale);
    }
    const float flash = display.Flash();
    if (!continuation && flash >= 0 && flash < 49)
      At("target_eff", flash, point);
  }

  // 按钮与影子使用同一个飞行坐标，AET 中已包含图案自身的锚点偏移。
  // 04a–04h 仅单键分配独立的 shadow。同押用带描边的 sync 素材。
  void DrawFlying(const RhythmNote& note,
                  const hud_internal::NoteDisplay& display, Pt point,
                  bool multi, bool continuation, bool shadow) {
    if (shadow && multi)
      return;
    const float phase = std::min(display.Phase(), 369.f);
    if (note.lane < 4) {
      const auto& layers = melody[note.lane];
      At(shadow ? layers.shadow : layers.button[multi], phase, point,
         display.alpha);
      return;
    }
    std::string key;
    if (shadow)
      key = continuation ? "shadow_slide_s25_" : "shadow_slide_l18_";
    else
      key = continuation ? "button_slide25_" : "button_slide18_";
    key += note.lane == 4 ? 'l' : 'r';
    At(multi ? key + "_sync" : key, phase, point, display.alpha);
  }

  // 对照实机 AET 优先级 7、8、9。每层按派发顺序提交，轨迹在所有音符下方。
  // 先判定再绘制，已经摘链的目标不能重新套用未校准的谱面时刻。
  void Board(const RhythmGame& g, double time) {
    enum class Pass { kTrail, kShadow, kTarget, kButton };
    const auto end = g.ActiveEnd();
    for (auto pass :
         {Pass::kTrail, Pass::kShadow, Pass::kTarget, Pass::kButton}) {
      for (std::size_t i = g.next; i < end; ++i) {
        if (!g.Active(i))
          continue;
        const auto& group = g.Group(i);
        const auto display =
            hud_internal::NoteDisplay::Sample(g.chart, i, time, p.modifier, &g);
        if (display.start > time || (!display.alpha && pass != Pass::kTarget))
          continue;
        const bool multi = group.notes.size() > 1;
        if (pass == Pass::kTrail) {
          if (multi)
            Connect(group, display);
          else if (!group.notes.empty() && !group.PureContinuation())
            Trail(g, group.notes.front(), display);
          continue;
        }
        for (std::size_t member = 0; member < group.notes.size(); ++member) {
          const auto& note = group.notes[member];
          const bool part = note.Chain() && group.continuation;
          if (pass == Pass::kTarget) {
            DrawTarget(note, display, multi, part, g.MemberHit(i, member));
            continue;
          }
          const auto point = Pos(note, display.left);
          if (point.x < -240 || point.x > 2160 || point.y < -240 ||
              point.y > 1320)
            continue;
          DrawFlying(note, display, point, multi, part, pass == Pass::kShadow);
        }
      }
    }
  }

  // 2794C0–279546 的中心档仅 COOL 有 JUST。三位数且为 50 的倍数时优先脉冲层。
  void Combo(const RhythmGame& g, bool cool, float age, Pt pt) {
    int count = g.combo, width = count >= 1000  ? 3
                                 : count >= 100 ? 2
                                 : count >= 10  ? 1
                                                : 0;
    auto timing = g.GetHitTiming();
    std::string key = timing == HitTiming::kLate             ? "combo_tempo_"
                      : timing == HitTiming::kCenter && cool ? "combo_just_"
                                                             : "combo_";
    key += cool ? "cool" : "fine";
    key += kPlaces[width];
    if (width == 2 && count % 50 == 0 && bank.roots.contains(key + "_b"))
      key += "_b";
    if (!bank.roots.contains(key))
      key = std::string(cool ? "combo_cool" : "combo_fine") + kPlaces[width];
    At(key, age, pt);
    Locate(key, age, pt);
    for (int j = 0; j <= width; ++j, count /= 10)
      Sprite("cmb_num_0" + std::to_string(count % 10),
             GetPoint(std::string("p_combo_num") + kPlaces[j] + "_c"));
  }

  // 录屏 04:31 的前一个音符仍在消散，下一处已显示新的连击数字。
  // 依据成功事件独立推进命中特效，按原始图层的出点结束。松开、空按、
  // 未凑齐的同押以及无普通判定的连滑续点均没有独立的判定动画。
  void HitEffects(const RhythmGame& g, double time) {
    for (const auto& sample : g.history) {
      const float age = float((time - sample.time) * bank.fps);
      if (age < 0 || age >= 40 || sample.end <= sample.first ||
          sample.end > g.chart.groups.size() ||
          (sample.judge != "COOL" && sample.judge != "FINE"))
        continue;
      auto index = sample.end - 1;
      while (index > sample.first && g.Group(index).PureContinuation())
        --index;
      const auto& group = g.Group(index);
      if (group.PureContinuation())
        continue;
      for (const auto& n : group.notes) {
        const char* key =
            n.Slide()
                ? (n.lane == 4 ? "hit_eff_slide01_l" : "hit_eff_slide01_r")
                : (sample.judge == "COOL" ? "hit_eff00" : "hit_eff01");
        At(key, age, Pos(n));
      }
    }
  }

  // 续点和未派发的目标没有独立判定。按上次普通判定位置显示，以音轨秒差计算 AET 帧龄。
  void Judgement(const RhythmGame& g, double time) {
    float age = float((time - g.last_hit) * bank.fps);
    // 原始 combo 合成长度 50，value_text_* 合成长度 60。各自按素材终点裁剪。
    if (!g.next || age < 0 || age >= 60)
      return;
    const auto& notes = g.Group(g.JudgedGroup()).notes;
    if (notes.empty())
      return;
    bool cool = g.last_judge == "COOL";
    auto pt = Pos(notes[0]);
    pt.x = std::clamp(pt.x, 145.f, 1775.f);
    if (g.combo > 0)
      Combo(g, cool, age, pt);
    else if (g.last_code >= 4 && g.last_code <= 7) {
      // 辅助只替换命中特效，原始错键码和判定桶仍用于结算与回放。
      const std::string almost =
          "value_text_almost0" + std::to_string(g.last_almost);
      const bool supported = g.last_almost && bank.roots.contains(almost);
      At(supported ? almost
                   : "value_text_wrong0" + std::to_string(g.last_code - 3),
         age, pt);
    } else
      At(g.last_judge == "SAFE"  ? "value_text_safe"
         : g.last_judge == "SAD" ? "value_text_sad"
                                 : "value_text_worst",
         age, pt);
  }

  // MAX 包含最后一段增量。例如第四个续点的完整奖励为 1000 + 40。
  void Award(const RhythmGame& g, const RhythmAward& award, double time,
             bool slide) {
    float age = float((time - award.time) * bank.fps);
    if (award.points <= 0 || age < 0 || age >= 60 ||
        award.group >= g.chart.groups.size())
      return;
    const auto& notes = g.chart.groups[award.group].notes;
    if (notes.empty())
      return;
    // 244FD2、2756A0 在 480×272 谱面坐标内加偏移，然后才换算为 HUD 像素。
    Pt pt = Pos(notes.front());
    pt.y = (slide ? std::max(48.f, notes.front().y + 40)
                  : std::max(58.f, notes.front().y)) *
           (1080.f / 272);
    const bool max_slide = slide && award.points >= 1000;
    auto digits = std::to_string(award.points);
    bool odd = digits.size() % 2 == 0;  // 加号也占一个槽位。
    std::string key = max_slide ? "max_slide_point_" : "chance_point_";
    key += odd ? "odd" : "even";
    if (max_slide)
      At(key, age, pt);
    Locate(key, age, pt);
    // 个位从最右槽开始，连同加号一起在六槽或七槽布局内居中。
    int first = 1 + ((odd ? 7 : 6) - int(digits.size()) - 1) / 2;
    for (int i = 0; i <= int(digits.size()); ++i) {
      auto slot =
          GetPoint("p_chance_point_num0" + std::to_string(first + i) + "_c");
      if (!slot.w || !slot.alpha)
        continue;
      auto suffix = i == int(digits.size())
                        ? std::string("plus")
                        : std::string("0") + digits[digits.size() - 1 - i];
      if (max_slide)
        At("max_slide_num_" + suffix, age, {slot.x, slot.y}, slot.alpha);
      else
        Sprite(std::string(slide ? "slide_num_" : "chance_num_") + suffix,
               slot);
    }
  }

  // 从最右侧槽位向左填入 HOLD 增量，最后一个非数字槽为加号，零分保留一位。
  void Points(int score) {
    for (int i = 0; i < 8; ++i, score /= 10) {
      auto key = "p_sync_score_" + std::string(7 - i, '0') + "1" +
                 std::string(i, '0') + "_c";
      bool plus = i > 0 && score == 0;
      Sprite(plus ? "sync_num_plus" : "sync_num_0" + std::to_string(score % 10),
             GetPoint(key));
      if (plus)
        break;
    }
  }

  // MAX 可在松开后继续显示 120 帧。常规累计从首个 HOLD 的得分基线起算。
  // 按原始根层标记循环。收尾只播放动画，不再提交活动图标或动态分数。
  void Hold(const RhythmGame& g, double t) {
    float bonus = float((t - g.max_award_time) * bank.fps);
    if (bonus >= 0 && bonus < 120 && g.max_award) {
      At("sync_info_max_add", bonus);
      Locate("sync_info_max_add", bonus);
      Points(g.max_award);
    }
    const auto& visual = g.HoldVisual();
    const int count = std::popcount(unsigned(visual.mask) & 15u);
    if (!count || t < visual.start)
      return;
    const auto* key = visual.added ? kHoldAddLayers[count] : kHoldLayers[count];
    constexpr float kChargeEnd = 60.f, kLoopEnd = 169.f, kEnd = 180.f;
    if (t >= visual.end) {
      const float exit = (visual.full ? kChargeEnd : kLoopEnd) +
                         float((t - visual.end) * bank.fps);
      if (exit < kEnd)
        At(key, exit);
      return;
    }
    if (!g.hold_mask)
      return;
    const float loop = visual.added ? 20.f : 10.f;
    float frame = float((t - visual.start) * bank.fps);
    if (frame >= kLoopEnd)
      frame = loop + std::fmod(frame - loop, kLoopEnd - loop);
    At(key, frame);
    Locate(key, frame);
    int slot = 0;
    for (int lane = 0; lane < 4; ++lane)
      if (g.hold_mask & (1 << lane))
        Sprite(melody[lane].hold,
               GetPoint("p_sync_icon0" + std::to_string(++slot) + "_c"));
    Points(std::max(0, g.hold_score - g.hold_origin));
  }

  // 3F50AE 分开选择保险动画。原始三个位锚从右向左排列，序号 1 是个位。
  void LifeBonus(const RhythmGame& g, const hud_internal::LifeGauge& gauge,
                 double t) {
    if (!gauge.bonus())
      return;
    const std::string key = g.no_fail ? "life_bonus_insu" : "life_bonus";
    const auto found = bank.roots.find(key);
    const float age = float((t - gauge.bonus_since()) * bank.fps);
    if (found == bank.roots.end() || age < 0 ||
        age >= found->second->end - found->second->start)
      return;
    At(key, age);
    Locate(key, age);
    int points = std::min(gauge.bonus(), 999);
    for (int i = 1; points; ++i, points /= 10) {
      Sprite("life_bonus_num_0" + std::to_string(points % 10),
             GetPoint("p_life_bonus_num" + std::to_string(i) + "_c"));
    }
  }

  // 04a EID 2526：中片从左端铺满整个宽度，端盖覆盖在中片上。
  // 变化层只画左盖。实际值与保护层另有右盖，贴图横向反转，避免露出接缝。
  void LifeBar(int amount, const std::string& variant, bool capped) {
    const float width = 1186.f * amount / 255.f;
    if (width <= 0)
      return;
    const float edge = std::min(width, 12.f);
    Sprite("gauge_bar_mid" + variant, 135 + width * .5f, 71, width, 22);
    Sprite("gauge_bar_edge" + variant, 135 + edge * .5f, 71, edge, 22);
    if (capped)
      Sprite("gauge_bar_edge" + variant, 135 + width - edge * .5f, 71, -edge,
             22);
  }

  // 04a–04d 三层依次为蓝、红和生命本色。当前与滞后端点相同时仍重叠提交，
  // 保护槽单独覆盖，不能把 76 点当成低生命警报阈值。
  void Life(const RhythmGame& g, double t, float clock,
            const hud_internal::LifeGauge* gauge) {
    At("life_gauge", 79);
    const int trailing = gauge ? gauge->trailing() : g.life;
    LifeBar(g.life, "_blue", false);
    LifeBar(trailing, "_red", false);
    LifeBar(std::min(trailing, g.life),
            hud_internal::LifeWarning(g.life, g.no_fail) ? "_red" : "", true);
    if (g.life == 255)
      At("life_gauge_full", std::fmod(clock, 80.f));
    if (g.SafetyAt(t))
      LifeBar(76, "_safe", true);
    if (gauge && g.life == 255)
      LifeBonus(g, *gauge, t);
  }

  // 保护起点按 DSC 脚本秒计算，由核心统一补回 MUSIC_PLAY 原点。
  void LifeLabels(const RhythmGame& g, double t) {
    if (const float left = g.SafetyRemaining(t); left > 0) {
      const Pt center{135 + 1186 * 38 / 255.f, 71};
      At("life_safe_txt", 59, center);
      // 录屏 270–280s 依次显示 10 到 0。数字相对 SAFETY 锚点定位，个位始终显示。
      if (left < 11) {
        const int n = static_cast<int>(left);
        Locate("life_safe_txt", 59, center);
        if (n >= 10)
          Sprite("life_safe_num_01", GetPoint("p_life_safe_num_10_c"));
        Sprite("life_safe_num_0" + std::to_string(n % 10),
               GetPoint("p_life_safe_num_01_c"));
      }
    }
    if (g.no_fail)
      At("life_gauge_insurance", 79);
  }

  // 顶部边框随 MM 或 FT 切换，分数固定保留七位，负音轨时间停在起始帧。
  void Frame(const RhythmGame& g, double t, std::string_view level, bool toon,
             Sheet* tutorial, const hud_internal::LifeGauge* gauge) {
    std::string style = toon ? "" : "_ft";
    float clock = float(std::max(t, 0.) * bank.fps),
          loop = std::fmod(clock, 60.f);
    // 按实机 AET 优先级 10–13，框体、得分、生命、曲名与难度、保护文本依次提交。
    At("frame_bottom" + style, std::fmod(clock + 60, 300.f));
    At("frame_up" + style, std::fmod(clock + 60, 300.f));
    int score = g.score;
    for (int i = 0; i < 7; ++i, score /= 10)
      Sprite("score_num_0" + std::to_string(score % 10), 1868.f - i * 48, 40,
             52, 54);
    Life(g, t, clock, gauge);
    At("song_icon_loop", loop);
    if (tutorial && tutorial->bank.roots.contains("level_info_tutorial")) {
      tutorial->At("level_info_tutorial", loop);
    } else {
      const char* variant = g.practice ? "_prac" : g.no_fail ? "_insu" : "";
      At("level_info_" + Difficulty(level, false) + variant, loop);
    }
    if (p.modifier)
      At(std::string("option_info_") + kModifiers[p.modifier] + "_a", loop);
    At("stage_info01", std::fmod(clock, 180.f));
    LifeLabels(g, t);
  }

  // 优先级 16 位于判定层上方。达成率槽只支持 0–100 帧，数字允许超过 100%。
  void Energy(const RhythmGame& g, double time, bool toon) {
    const std::string style = toon ? "" : "_ft";
    const float loop = std::fmod(float(std::max(time, 0.) * bank.fps), 60.f);
    float rate = std::clamp(float(g.Accuracy()), 0.f, 100.f);
    float progress = g.BorderProgress(), border = g.CurrentClearLine();
    bool clear = rate >= border, warning = g.no_fail ? !g.life : !clear;
    At("song_energy_base" + style, float(g.ClearLine()));
    At(clear ? "song_energy_reach" : "song_energy_normal", rate);
    if (g.next)
      At(clear ? "song_energy_eff_reach" : "song_energy_eff_normal", rate);
    At("song_energy_clear_txt", float(g.ClearLine()));
    if (p.clear_marks != 2)
      At("song_energy_border_great", progress * g.GreatLine());
    if (p.clear_marks != 1)
      At("song_energy_border_excellent", progress * g.ExcellentLine());
    At("song_energy_edge_line02", float(g.ClearLine()));
    constexpr float x[]{177, 153, 129, 114, 90, 66, 45};
    int digits = std::max(0, g.PackedAccuracy());
    for (int i = 1; i < 7; ++i) {
      if (i == 3) {
        Sprite("energy_num_dot", x[i], 1050, 24, 36);
        continue;
      }
      if (i >= 5 && !digits)
        break;
      Sprite("energy_num_0" + std::to_string(digits % 10), x[i], 1050, 24, 36);
      digits /= 10;
    }
    Sprite("energy_num_per", x[0], 1050, 24, 36);
    if (warning)
      At("song_energy_not_clear", loop);
    At("song_energy_border", border);
    if (warning)
      At("song_energy_not_clear_txt", loop);
  }
};

struct Result : Sheet {
  bool tutorial;
  float rank_effect_frame = -1.f;
  bool rank_growing{};

  // 结算页和封面分别选择来源。大部分语言仅提供菜单与结算页，仍需使用基础库的封面。
  Result(Painter& painter, const Rom& rom, const Song& song,
         const MenuLocale& locale)
      : Sheet(painter, rom, "nswgam_result"), tutorial(song.tutorial) {
    Require({"win_arcard_loop", "win_arcard_slide loop", "win_achieve_in",
             "bg_img_loop"});
    // 插图缺件时仅略过相应的占位层，其他结算动画和成绩仍能正常显示。
    const auto art = ResolveSongArt(
        song, [&](const auto& stem) { return locale.Atlas(stem); });
    for (const std::string key : {"song_bg", "song_jk", "song_logo"}) {
      auto tile = art.layers.find(key);
      if (tile != art.layers.end())
        atlas[key + "_dummy"] = tile->second;
      else
        atlas.erase(key + "_dummy");
    }
  }

  // 从最右槽向左取数字，digits 给出最少位数，百分位不足两位时补零。
  void Number(const std::string& key, int value, bool large = false,
              int digits = 1) {
    auto s = GetPoint(key);
    auto im = Image(large ? "sco_num46x44" : "sco_num34x32");
    if (!im || !s.alpha)
      return;
    float cell = large ? 48.f : 36.f, step = (cell - 2) * s.sx,
          height = (cell - 4) * s.sy;
    float x = s.x + (digits == 2 ? step : s.w * .5f);
    do {
      x -= step;
      p.Region(*im, {step, 0, 0, height, x, s.y - height * .5f}, s.alpha,
               (value % 10) / 13.f, 0, (cell - 2) / (13 * cell),
               (cell - 4) / (cell - 2));
      value /= 10;
    } while (--digits > 0 || value > 0);
  }

  // 评级与明细共用画面边框。入场结束后只循环图案，不重放滑入。
  void Header(const RhythmGame& game, std::string_view level, float age) {
    Enter("result_tit_in", "result_tit_loop", age);
    Enter("belt_gam_rslt_in", "belt_gam_rslt_loop", age);
    if (game.no_fail)
      Enter("mode_tit_arcade comp_in", "mode_tit_arcade comp_loop", age);
    else
      Enter("mode_tit_arcade_in", "mode_tit_arcade loop", age);
    const std::string tag = tutorial ? "tutorial" : Difficulty(level, true);
    Enter("g_level_" + tag + "_in", "g_level_" + tag + "_loop", age);
    Enter("win_option_base_in", "win_option_base_loop", age);
    if (p.modifier) {
      const auto icon = std::string("win_option_") + kModifiers[p.modifier];
      Enter(icon + "_a_in", icon + "_a_loop", age);
    }
  }

  // 录屏 301–304s 的 NOT CLEAR 是逐字显现的大幅合成，达成率与通过时共用一组锚点。
  void Rating(const RhythmGame& game, std::string_view level, double seconds) {
    Require({"eff_clear", "eff_not_clear", "eff_clear_ahv"});
    const float age = static_cast<float>(std::max(0., seconds) * bank.fps);
    Enter("bg_img_in", "bg_img_loop", age);
    At(game.Cleared() ? "eff_clear" : "eff_not_clear", age);
    At("eff_clear_ahv", age);
    Achievement(game.PackedAccuracy(), "eff_clear_ahv", age);
    Header(game, level, age);
  }

  // 评级层和 CLEAR 图标独立选择。time 为明细页局部秒数，跳过入场时直接进入循环段。
  void Draw(const RhythmGame& g, std::string_view level, double time, bool best,
            bool entering) {
    const float age =
        float(std::max(0., time) * bank.fps) + (entering ? 0 : 130);
    const float frame = std::fmod(age, 60.f);
    const auto grade = "tit_value_" + Lower(g.Grade());
    const bool clear = g.Cleared();
    const bool slides = g.HasSlides();
    best = best && clear && !g.no_fail;
    const std::string board =
        slides ? "win_arcard_slide loop" : "win_arcard_loop";
    const std::string entry = slides ? "win_arcard_slide in" : "win_arcard in";
    const std::string count =
        slides ? "win_arcard_slide_count" : "win_arcard_count";
    const std::string band =
        clear ? "nswgam_result_clear_base_s" : "nswgam_result_notclear_base_s";
    At("bg_img_loop", frame);
    Enter(band + "_in", band + "_loop", age);
    Enter("jk_img_in", "jk_img_loop", age);
    Enter("logo_img_in", "logo_img_loop", age);
    // 入场和计数是两个独立合成。计数层的 p_count_* 槽按各行原始时序出现。
    constexpr float kBoardIn = 65;
    if (age < kBoardIn && bank.roots.contains(entry))
      At(entry, age);
    else if (age < 130 && bank.roots.contains(count)) {
      At(count, age - kBoardIn);
      Locate(count, age - kBoardIn);
    } else {
      At(board, frame);
      Locate(board, frame);
    }
    At("nswgam_result_scorebord_total_01", (best ? 68 : 0) + frame);
    Enter("win_achieve_in", "win_achieve_loop", age);
    Enter(grade + "_in", grade + "_loop", age);
    Header(g, level,
           age + static_cast<float>(HudRom::kRatingSeconds * bank.fps));
    if (clear)
      Enter("tit_clear_in", "tit_clear_loop", age);
    else
      Enter("tit_not_clear_in", "tit_not_clear_loop", age);
    if (age >= kBoardIn)
      Breakdown(g, slides);
    // 总分先于分项出现。入场的图层中无总分锚点，以稳定面板的位置为准。
    if (age >= 30) {
      Locate(board, frame);
      Number("p_score_num_rt", g.ResultScore().total, true);
    }
    Achievement(g.PackedAccuracy(), "win_achieve_in", std::min(41.f, age));
    if (best)
      At(" eff_record_scorebord_total", 49 + std::fmod(age, 260.f));
  }

  // vp_num 的 13 个横向格各占 60 像素。锚点定义在最右端，按个位向左排版。
  void VpNumber(const Slot& slot, int value, bool plus) {
    const auto* image = Image("vp_num58x58");
    if (!slot.alpha || !image)
      return;
    const float step = 58 * slot.sx;
    const float height = 58 * slot.sy;
    float x = slot.x + slot.w * .5f;
    auto digit = [&](int index) {
      x -= step;
      p.Region(*image, {step, 0, 0, height, x, slot.y - height * .5f},
               slot.alpha, index / 13.f, 0, 58.f / 780, 58.f / 60);
    };
    do {
      digit(value % 10);
      value /= 10;
    } while (value > 0);
    if (plus)
      digit(10);
  }

  // 648D85 的等级条以中心锚点定位，填充和遮罩由同一 AET 逐帧采样。
  // win_vp_in 只有空条和定位层，等三行数字在循环层出现后再开始累计。
  void Rank(const RankChange& change, double seconds, bool entering) {
    const auto gauge = change.At(entering ? 0. : seconds);
    const Slot bar = GetPoint("p_rank_gauge_c");
    if (bar.alpha && gauge.frame > 0)
      At("rank_gauge", std::clamp(gauge.frame, 0.f, 359.f), {bar.x, bar.y},
         bar.alpha, bar.sx, bar.sy);
    if (entering)
      return;
    // 从空条开始的首帧遮罩宽度为零，但已有可见的底图，声音从这一帧开始。
    rank_growing =
        gauge.growing && bar.alpha > 0 && bank.roots.contains("rank_gauge") &&
        atlas.contains("rank_bar") && atlas.contains("rank_bar_mask");
    VpNumber(GetPoint("p_count_vp_num_03_rt"), gauge.level, false);
    // 原表只为等级留了两位。增量借用同一组数字，缩小后靠经验条右上方排版。
    if (bar.alpha && change.Earned() > 0) {
      const Slot bonus{bar.x + bar.w * .5f, bar.y - 50 * bar.sy, 0,        0,
                       .5f * bar.sx,        .5f * bar.sy,        bar.alpha};
      VpNumber(bonus, change.Earned(), true);
    }
    // eff_rankup 是 1920×1080 的独立合成，不继承等级条平移，也不循环播放。
    if (gauge.effect_frame >= 0 && gauge.effect_frame < 330.f) {
      const auto before = p.canvas.pending.size();
      At("eff_rankup", gauge.effect_frame);
      if (p.canvas.pending.size() > before)
        rank_effect_frame = gauge.effect_frame;
    }
  }

  // 入场、循环共用页面时钟。等级动画在循环层上独立推进，不能按背景的 60 帧取余。
  bool Vp(const RhythmGame& game, std::string_view level, double seconds,
          int earned, int total, const RankChange* rank) {
    rank_effect_frame = -1.f;
    rank_growing = false;
    if (!bank.roots.contains("win_vp_loop") || !Image("vp_num58x58"))
      return false;
    const float age = float(std::max(0., seconds) * bank.fps);
    const float frame = std::fmod(age, 60.f);
    At("bg_img_loop", frame);
    At(game.Cleared() ? "nswgam_result_clear_base_s_loop"
                      : "nswgam_result_notclear_base_s_loop",
       frame);
    At("jk_img_loop", frame);
    At("logo_img_loop", frame);
    At("win_achieve_loop", frame);
    At("tit_value_" + Lower(game.Grade()) + "_loop", frame);
    Header(game, level, age + 180);
    At(game.Cleared() ? "tit_clear_loop" : "tit_not_clear_loop", frame);
    Achievement(game.PackedAccuracy(), "win_achieve_in", 41);
    const auto intro = bank.roots.find("win_vp_in");
    const float duration = intro == bank.roots.end()
                               ? 0.f
                               : intro->second->end - intro->second->start;
    const bool entering = age < duration;
    const auto* entry = entering ? "win_vp_in" : "win_vp_loop";
    const float local = entering ? age : std::fmod(age - duration, 60.f);
    At(entry, local);
    Locate(entry, local);
    VpNumber(GetPoint("p_count_vp_num_01_rt"), earned, true);
    VpNumber(GetPoint("p_count_vp_num_02_rt"), total, false);
    if (rank && rank->after.available)
      Rank(*rank, seconds - duration / double(bank.fps), entering);
    return true;
  }

  // ROM 结果表的最后一个判定槽合并错键和漏键，五项比例都按普通判定组数计算。
  void Breakdown(const RhythmGame& g, bool slides) {
    const auto rows = g.ResultRows();
    const int extras[]{g.max_combo, g.bonus_score, rows.multi_hold,
                       g.ResultScore().slide};
    for (int i = 0; i < (slides ? 9 : 8); ++i) {
      auto suffix = "0" + std::to_string(i + 1) + "_rt";
      Number("p_count_num_" + suffix, i < 5 ? rows.count[i] : extras[i - 5]);
      if (i >= 5)
        continue;
      const int percent = rows.percent[i];
      Number("p_count_per_" + suffix, percent / 100);
      Number("p_count_per_f_" + suffix, percent % 100, false, 2);
    }
  }

  // 输入单位为 0.01 个百分点。五个数字槽中固定保留两位小数和个位。
  void Achievement(int packed, const std::string& layer, float frame) {
    Locate(layer, frame);
    int digits = std::clamp(packed, 0, 99999);
    for (int i = 5; i > 0; --i) {
      auto s = GetPoint("p_txt_ahv_num_0" + std::to_string(i) + "_c");
      Sprite("txt_ahv_num_0" + std::to_string(digits % 10),
             s.x - 35 * s.sx + s.w * .5f, s.y - 38 * s.sy + s.h * .5f, s.w, s.h,
             s.alpha);
      digits /= 10;
      if (i <= 3 && !digits)
        break;
    }
  }
};

}  // namespace

struct HudRom::Data {
  Painter painter;
  std::unique_ptr<Play> play;
  std::unique_ptr<Sheet> pause;
  std::unique_ptr<Result> result;
  std::array<Slot, 5> buttons;
  std::array<Slot, 2> actions;
  bool tutorial{};
  bool movie_result{};
  bool pause_failed{};
  std::string errors;

  // 演奏、暂停和结算图集可独立失败，合并错误以便调试页一次显示所有缺失项。
  void Report(const std::exception& ex) {
    if (!errors.empty())
      errors += " / ";
    errors += ex.what();
  }
};

HudRom::HudRom(const Rom& rom, const Song& song) : HudRom(rom, song, {}) {
}

HudRom::HudRom(const Rom& rom, const Song& song, std::string_view language,
               Pages pages)
    : data_(std::make_unique<Data>()) {
  // 构造完成后各页独立持有图集、合成和位图，不会保存局部语言包对象的引用。
  MenuLocale locale(rom, language);
  auto& d = *data_;
  d.tutorial = song.tutorial;
  d.movie_result = pages == Pages::kMovieResult;
  if (!d.movie_result) {
    try {
      d.play = locale.OpenPair("gam_cmn", [&](const Rom& assets) {
        return std::make_unique<Play>(d.painter, assets);
      });
    } catch (const std::runtime_error& ex) {
      d.Report(ex);
    }
  }
  try {
    d.pause = locale.OpenPair("nswgam_game", [&](const Rom& assets) {
      auto pause = std::make_unique<Sheet>(d.painter, assets, "nswgam_game");
      if (d.movie_result) {
        pause->Require({"pause_win_02", "gam_btn_retry", "gam_btn_back"});
      } else {
        pause->Require({"pause_win_01", "gam_btn_resume", "gam_btn_retry",
                        "gam_btn_timing", "gam_btn_option", "gam_btn_back"});
        pause->Locate("pause_win_01", 15);
        for (int i = 0; i < 5; ++i) {
          d.buttons[i] =
              pause->GetPoint("p_menu_btn_0" + std::to_string(i + 1) + "_c");
          if (!d.buttons[i].w)
            throw std::runtime_error("Missing pause button slot");
        }
      }
      // 六行布局中央两行的 y 分别为 466、612，与原版结算 311s 的按钮中心一致。
      // 语言包无此入口时仅让操作层退回 ImGui，不影响普通暂停。
      pause->Locate("pause_win_02", 15);
      d.actions = {pause->GetPoint("p_menu_btn_03_c"),
                   pause->GetPoint("p_menu_btn_04_c")};
      return pause;
    });
  } catch (const std::runtime_error& ex) {
    d.Report(ex);
  }
  if (d.movie_result)
    return;
  try {
    d.result = locale.OpenPair("nswgam_result", [&](const Rom& assets) {
      return std::make_unique<Result>(d.painter, assets, song, locale);
    });
  } catch (const std::runtime_error& ex) {
    d.Report(ex);
  }
}

HudRom::~HudRom() = default;

void HudRom::begin() {
  data_->painter.canvas.pending.clear();
  data_->painter.visits = 0;
  if (data_->result) {
    data_->result->rank_effect_frame = -1.f;
    data_->result->rank_growing = false;
  }
}

void HudRom::SetClearMarks(int marks) {
  data_->painter.clear_marks = marks >= 0 && marks <= 2 ? marks : 0;
}

void HudRom::SetRhythmIcons(int style) {
  if (data_->play)
    data_->play->SelectIcons(style);
}

void HudRom::SetModifier(int modifier) {
  data_->painter.modifier =
      modifier > 0 && modifier < int(std::size(kModifiers)) ? modifier : 0;
}

const std::vector<sprites::Draw>& HudRom::Draws() const {
  return data_->painter.canvas.pending;
}

std::string HudRom::Status() const {
  if (!data_->errors.empty())
    return data_->errors;
  return data_->movie_result ? "nswgam_game"
                             : "gam_cmn  /  nswgam_game  /  nswgam_result";
}

bool HudRom::DrawPlay(const RhythmGame& g, double t, std::string_view level,
                      bool toon, float dim,
                      const hud_internal::LifeGauge* gauge) {
  if (!data_->play)
    return false;
  try {
    auto& play = *data_->play;
    data_->painter.Dim(dim);
    play.Hold(g, t);
    play.Board(g, t);
    play.Frame(g, t, level, toon,
               data_->tutorial ? data_->pause.get() : nullptr, gauge);
    play.HitEffects(g, t);
    play.Judgement(g, t);
    play.Award(g, g.chance_award, t, false);
    play.Award(g, g.slide_award, t, true);
    play.Energy(g, t, toon);
    return true;
  } catch (const std::runtime_error& ex) {
    begin();
    data_->Report(ex);
    data_->play.reset();
    return false;
  }
}

bool HudRom::Pause(int choice, double seconds) {
  if (!data_->pause || data_->pause_failed)
    return false;
  auto& list = data_->painter.canvas.pending;
  auto count = list.size();
  try {
    data_->painter.Dim(144.f / 255);
    for (int i = 0; i < 5; ++i) {
      auto s = data_->buttons[i];
      data_->pause->At(
          std::string("gam_btn_") + kPauseButtons[i],
          i == choice ? 30 + float(std::fmod(seconds * 60, 60.)) : 0,
          {s.x, s.y}, 1, s.sx, s.sy);
    }
    return true;
  } catch (const std::runtime_error& ex) {
    list.resize(count);
    data_->Report(ex);
    // 本帧演奏层可能还引用此图集的教学标签。仅关闭暂停入口，保留图像所有者。
    data_->pause_failed = true;
    return false;
  }
}

int HudRom::PauseAt(float x, float y) const {
  if (data_->pause && !data_->pause_failed)
    for (int i = 0; i < 5; ++i)
      if (data_->buttons[i].Contains(x / kUiScale, y / kUiScale))
        return i;
  return -1;
}

bool HudRom::DrawFailure(const RhythmGame& game, double t,
                         std::string_view level, bool toon, float dim,
                         double seconds, const hud_internal::LifeGauge* gauge) {
  if (!data_->play || !data_->play->bank.roots.contains("failed_info") ||
      !DrawPlay(game, t, level, toon, dim, gauge))
    return false;
  try {
    auto& play = *data_->play;
    play.At("failed_info", static_cast<float>(seconds * play.bank.fps));
    return true;
  } catch (const std::runtime_error& ex) {
    begin();
    data_->Report(ex);
    return false;
  }
}

bool HudRom::DrawRating(const RhythmGame& game, std::string_view level,
                        double seconds) {
  if (!data_->result)
    return false;
  try {
    data_->result->Rating(game, level, seconds);
    return true;
  } catch (const std::runtime_error& ex) {
    // 部分语言包未包含整套入场效果。保留结果表供调用者直接进入明细。
    begin();
    data_->Report(ex);
    return false;
  }
}

bool HudRom::DrawResult(const RhythmGame& g, std::string_view level,
                        double seconds, bool best, bool entering) {
  if (!data_->result)
    return false;
  try {
    data_->result->Draw(g, level, seconds, best, entering);
    return true;
  } catch (const std::runtime_error& ex) {
    begin();
    data_->Report(ex);
    data_->result.reset();
    return false;
  }
}

bool HudRom::DrawVp(const RhythmGame& game, std::string_view level,
                    double seconds, int earned, int total,
                    const RankChange* rank) {
  if (!data_->result)
    return false;
  try {
    return data_->result->Vp(game, level, seconds, earned, total, rank);
  } catch (const std::runtime_error& ex) {
    begin();
    data_->Report(ex);
    return false;
  }
}

float HudRom::RankEffectFrame() const {
  return data_->result ? data_->result->rank_effect_frame : -1.f;
}

bool HudRom::RankGrowing() const {
  return data_->result && data_->result->rank_growing;
}

int HudRom::ResultAt(float x, float y) const {
  if (data_->pause)
    for (int i = 0; i < 2; ++i)
      if (data_->actions[i].Contains(x / kUiScale, y / kUiScale))
        return i;
  return -1;
}

bool HudRom::ResultActions(int choice, double seconds) {
  auto& d = *data_;
  if (!d.pause || !d.actions[0].w || !d.actions[1].w)
    return false;
  auto& draws = d.painter.canvas.pending;
  const auto saved = draws.size();
  try {
    // 操作层复用原始“重开”和“返回曲目选择”按钮，不借用文案不同的上传询问。
    constexpr const char* buttons[]{"gam_btn_retry", "gam_btn_back"};
    // MV 独立结束页为全黑背景，打歌操作层保留后面的成绩统计。
    d.painter.Dim(d.movie_result ? 1.f : .3f);
    if (!d.movie_result)
      d.painter.ShadeBand((d.actions[0].y + d.actions[1].y) * .5f, 494, .65f);
    const float focus = 30 + static_cast<float>(std::fmod(seconds * 60, 60.));
    for (int i = 0; i < 2; ++i) {
      const auto& slot = d.actions[i];
      const auto start = draws.size();
      d.pause->At(buttons[i], i == choice ? focus : 0, {slot.x, slot.y}, 1,
                  slot.sx, slot.sy);
      if (draws.size() == start) {
        draws.resize(saved);
        return false;
      }
    }
    return true;
  } catch (const std::runtime_error& ex) {
    draws.resize(saved);
    d.Report(ex);
    d.actions = {};
    return false;
  }
}

}  // namespace anydiva
