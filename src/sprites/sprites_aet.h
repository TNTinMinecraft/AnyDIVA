#ifndef ANYDIVA_SRC_SPRITES_SPRITES_AET_H_
#define ANYDIVA_SRC_SPRITES_SPRITES_AET_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "sprites/sprites.h"

namespace anydiva::sprites {

struct Affine {
  float a = 1, b = 0, c = 0, d = 1, x = 0, y = 0;
  bool operator==(const Affine&) const = default;

  /// 左乘父空间变换。a/b、c/d 分别是 X、Y 的基向量，x/y 是左上原点的像素坐标。
  Affine operator*(const Affine& m) const {
    return {a * m.a + c * m.b, b * m.a + d * m.b,     a * m.c + c * m.d,
            b * m.c + d * m.d, a * m.x + c * m.y + x, b * m.x + d * m.y + y};
  }
};

// 二进制字段越界或数量超限时放弃当前资源，由调用方选择缺图回退策略。
inline void CheckAet(bool valid) {
  if (!valid)
    throw std::runtime_error("Invalid AET composition");
}

struct Curve {
  struct Key {
    float frame, value, tangent;
  };

  std::vector<Key> keys;

  /// 读取一条曲线，并从当前场景的关键帧预算扣除其节点数。
  void Read(const File& f, std::size_t offset, std::size_t& remaining);
  /// 帧间按 Hermite 插值，范围外保持端点。缺少曲线时由通道指定默认值。
  float At(float frame, float fallback = 0) const;
};

struct Video {
  int width = 0, height = 0;
  float rate = 1;
  std::vector<std::string> names;
};

// AET TrackMatte 存在被裁剪层上，遮罩来源是它的前一层。仅列出本机演出资源使用的类型。
enum class TrackMatte : std::uint8_t { kNone = 0, kAlpha = 1, kLuma = 3 };

// 位置取整以 AET 实例的入口层为准。摄像机、窗口缩放和曲线时间均不在此处量化。
enum class PixelGrid : std::uint8_t { kRounded, kSubpixel };

struct Layer;
using Composition = std::vector<Layer>;

struct Layer {
  std::string name;
  float start = 0, end = 0, offset = 0, scale = 1;
  bool active = false, three_d = false;
  TrackMatte matte = TrackMatte::kNone;
  int blend = 3;
  std::size_t parent_address = 0;
  const Layer* parent = nullptr;
  const Video* video = nullptr;
  const Composition* children = nullptr;
  std::array<Curve, 16> curves;

  /// 父合成帧有效区间为 [start,end)，时间轴倒退时也直接按绝对帧求值。
  bool Contains(float frame) const { return frame >= start && frame < end; }

  /// 从父合成帧换算到子合成或帧序列的局部时间，offset 的单位仍是帧。
  float Time(float frame) const { return (frame - start) * scale + offset; }

  /// 图层不透明度曲线采样于父合成时间，之后再由遍历端乘父层与遮罩权重。
  float Opacity(float frame) const {
    return std::clamp(curves[7].At(frame, 1), 0.f, 1.f);
  }

  /// 仅在入口调用一次。原版 28E880–28E8AD 以 __f 后缀决定整个实例保留小数或逐层取整。
  PixelGrid EntryGrid() const {
    return name.ends_with("__f") ? PixelGrid::kSubpixel : PixelGrid::kRounded;
  }

  /// 布局路径 290C90 在局部素材帧重新采样原始锚点，再用父合成帧计算的矩阵投影到设计画布。
  std::pair<float, float> LayoutAnchor(float frame, const Affine& matrix) const;

  /// 在父合成帧选择序列中的精灵名。无图像的菜单锚点返回空指针，名称归 Bank 所有。
  const std::string* Source(float frame) const;

  /// 在三维父链内分别变换原点和两个基向量，最后投影到合成平面 XY，保留旋转造成的缩短。
  Affine Project(float frame, PixelGrid grid = PixelGrid::kSubpixel) const;

  /// 编辑特效按原版矩阵右乘顺序应用复合旋转，遮罩与内容共用同一投影。
  Affine ProjectEffect(float frame, PixelGrid grid) const;
};

// Classic AET 的指针是文件内偏移。校验记录边界后才绑定到已分配的向量，绑定后禁止复制节点。
struct Bank {
  std::vector<Video> videos;
  std::vector<Composition> comps;
  std::map<std::string, const Layer*> roots;
  float fps = 60;
  Affine viewport;
  Bank(const Bank&) = delete;
  Bank& operator=(const Bank&) = delete;
  Bank(Bank&&) noexcept = default;
  Bank& operator=(Bank&&) noexcept = default;

  /// 取 MAIN 场景，缺少命名场景时沿用首项。菜单标记表和主解析器共用同一选择规则。
  static std::size_t SceneOffset(const File& f);

  /// 解析当前场景的帧率、视口和图层。所有名称与曲线均复制到 Bank，构造完成后可释放文件。
  explicit Bank(const File& f);
};

}  // namespace anydiva::sprites

#endif  // ANYDIVA_SRC_SPRITES_SPRITES_AET_H_
