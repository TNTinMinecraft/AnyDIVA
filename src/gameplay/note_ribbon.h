#ifndef ANYDIVA_SRC_GAMEPLAY_NOTE_RIBBON_H_
#define ANYDIVA_SRC_GAMEPLAY_NOTE_RIBBON_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

namespace anydiva::hud_internal {

// 原始按键彩带是 20 对顶点。坐标以 1920 × 1080 的演奏画布为单位。
inline constexpr int kRibbonPoints = 20;

struct RibbonPoint {
  float x, y;
};

struct RibbonEdge {
  RibbonPoint from, to;
};

// 双押只连接一次。三、四押按飞行键围成的外缘连线，避免直接按谱面顺序
// 交叉穿过中央。共线时依坐标排序，重合的线段由绘制端略过。
inline std::vector<RibbonEdge> SyncEdges(std::span<const RibbonPoint> buttons) {
  if (buttons.size() < 2 || buttons.size() > 4)
    return {};
  if (buttons.size() == 2)
    return {{buttons.front(), buttons.back()}};
  RibbonPoint center{};
  for (auto p : buttons) {
    center.x += p.x / buttons.size();
    center.y += p.y / buttons.size();
  }
  std::vector<RibbonPoint> ring(buttons.begin(), buttons.end());
  std::stable_sort(ring.begin(), ring.end(), [center](auto a, auto b) {
    const auto angle = [center](auto p) {
      return std::atan2(p.y - center.y, p.x - center.x);
    };
    if (angle(a) != angle(b))
      return angle(a) > angle(b);
    return a.x == b.x ? a.y < b.y : a.x < b.x;
  });
  std::vector<RibbonEdge> edges;
  edges.reserve(ring.size());
  for (std::size_t i = 0; i < ring.size(); ++i)
    edges.push_back({ring[i], ring[(i + 1) % ring.size()]});
  return edges;
}

// elapsed 是按钮推进后的已飞行秒数。同押跨完整的一个贴图周期，单键反向滚动。
inline float RibbonU(float elapsed, int index, bool sync) {
  return 1.f + elapsed + (sync ? index / 19.f : -index / 20.f);
}

// 原版顶点色为 8 位。同押两端渐隐，单键前半亮度恒定。过期目标只留下
// 前十个截面，亮度随固定靶缩放，飞行按钮本身的大小不随之变化。
inline int RibbonAlpha(int index, bool sync, float scale) {
  if (sync) {
    constexpr int kFade[]{0, 42, 85, 128, 171, 214, 255};
    return kFade[std::min({index, 19 - index, 6})];
  }
  if (scale < 1.f)
    return index < 10 ? int(127.5f * std::max(0.f, scale)) : 0;
  // 先做单精度减法再截断，例如第 11 个采样为 101，整数约分会得到 102。
  return index == 0 ? 0 : std::min(127, int((.95f - .05f * index) * 255.f));
}

// 条带在谱面空间宽 8 单位。横纵缩放分别是 4 和 1080/272，不能统一乘 4。
inline float RibbonWidth(float dx, float dy) {
  const float length = std::hypot(dx, dy);
  if (length == 0)
    return 0.f;
  return 8.f * std::hypot(4.f * dy, (1080.f / 272) * dx) / length;
}

}  // namespace anydiva::hud_internal

#endif  // ANYDIVA_SRC_GAMEPLAY_NOTE_RIBBON_H_
