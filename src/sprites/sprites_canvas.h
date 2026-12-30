#ifndef ANYDIVA_SRC_SPRITES_SPRITES_CANVAS_H_
#define ANYDIVA_SRC_SPRITES_SPRITES_CANVAS_H_

#include <algorithm>
#include <cstdint>
#include <stop_token>
#include <vector>

#include "scene/scene.h"
#include "sprites/sprites_aet.h"

namespace anydiva::sprites {

inline constexpr int kScreenW = 1280, kScreenH = 720;
using Byte = std::uint8_t;

/// 两个无符号归一化通道相乘并四舍五入到 8 位。
inline int Mul255(int x, int y) {
  return (x * y + 127) / 255;
}

// 同一 SPR 可同时用于绘制和遮罩。变体参与缓存键，避免复用改写过的透明度。
enum class Pixels : std::uint8_t { kColor, kAdd, kMultiply };

/// sprite_pct2_ps 对普通遮罩使用 t0.a，对双平面图使用解码前的 t0.g。
/// 0x28F6C9 只判断遮罩标记是否非零。类型 1 和 3 都从解码后的 alpha 读取覆盖率。
inline Pixels PixelsFor(int blend, TrackMatte matte = TrackMatte::kNone) {
  if (matte != TrackMatte::kNone)
    return Pixels::kColor;
  if (blend == 5)
    return Pixels::kAdd;
  if (blend == 6)
    return Pixels::kMultiply;
  return Pixels::kColor;
}

/// 仅处理刚解码的直通 RGBA。CPU 合成器和 bgfx 的 fs_aet 共用预乘纹理与遮罩 alpha。
void Premultiply(SceneImage& image, Pixels usage);
/// 后台预乘按块检查取消。返回 false 时图块可能只写了一部分，调用方必须丢弃。
bool Premultiply(SceneImage& image, Pixels usage, std::stop_token stop);

struct Quad {
  int left = 0, right = 0, top = 0, bottom = 0;
  Affine inverse;
  const SceneImage* image = nullptr;
  // 非零时借用当前帧预乘的离屏画面，存储纹理编号加一。image 只提供图块尺寸。
  std::uint32_t render_texture{};
  bool operator==(const Quad&) const = default;

  Quad() = default;
  /// 将原始图层的 w×h 矩形投影并裁到 1280×720，逆变换从目标像素中心映射到 [0,1)。
  Quad(Affine m, int w, int h);

  /// 右、下边界均为开区间。不可见时可以跳过图块解码。
  bool Visible() const { return left < right && top < bottom; }

  /// 每个 Quad 绑定一次。图像由缓存持有，提交批次或 CPU 合成结束前不可释放。
  void Bind(const SceneImage& im);

  /// 在纹理像素中心双线性采样，边缘复制最外一列或一行，遮罩路径只读 alpha。
  template <bool alphaOnly>
  bool Sample(int x, int y, int* out) const {
    if (render_texture)
      return false;
    const auto& m = inverse;
    float u = m.a * x + m.c * y + m.x, v = m.b * x + m.d * y + m.y;
    int w = image->width, h = image->height;
    if (!(u >= 0 && u < w && v >= 0 && v < h))
      return false;
    u = std::max(0.f, u - .5f);
    v = std::max(0.f, v - .5f);
    int i = int(u), j = int(v), a = int((u - i) * 256), b = int((v - j) * 256);
    auto p = image->rgba.data() + (j * w + i) * 4;
    auto q = j + 1 < h ? p + 4 * w : p;
    int next = i + 1 < w ? 4 : 0;
    for (int c = alphaOnly ? 3 : 0; c < 4; ++c) {
      int top = (256 - a) * p[c] + a * p[c + next];
      int bottom = (256 - a) * q[c] + a * q[c + next];
      out[c] = ((256 - b) * top + b * bottom + 32768) >> 16;
    }
    return true;
  }
};

/// 预取完成的原始图块，front 选择后续提交使用的独立目标缓存。
struct UpcomingSprite {
  const SceneImage* image{};
  bool front{};
};

struct Draw {
  Quad sprite, mask;
  int mode, alpha;
  bool operator==(const Draw&) const = default;
};

struct Canvas {
  /// 导出与菜单使用直通 RGBA。场景叠加使用预乘 RGB，A 仅代表对下层的遮挡比例。
  enum class Output { kStraight, kScene };
  SceneImage& image;
  bool drawn = false;
  Output output;
  std::vector<sprites::Draw> pending;
  std::vector<sprites::Draw>* previous;

  /// 借用输出图像和可选的上一帧命令。历史仅允许在同一目标与相同输出格式之间复用。
  explicit Canvas(SceneImage& target,
                  std::vector<sprites::Draw>* history = nullptr,
                  Output format = Output::kStraight)
      : image(target), output(format), previous(history) {}

  /// 仅在第一条 CPU 绘制命令执行时分配和清屏，纯 GPU 提交路径无需画布。
  void Prepare();

  /// 在预乘空间合成一个像素，alpha 是合并过图层、父级与遮罩的 8 位权重。
  void Blend(Byte* dst, const int* src, int mode, int alpha) const;

  /// 缓存可见交集，不改变纹理变换。遮罩绑定失败时丢弃被遮层，避免泄漏未裁剪图像。
  void Draw(const Quad& sprite, int mode, float opacity,
            const Quad* mask = nullptr);

  /// 每个工作线程独占 [first,last) 的行，按原图层顺序写入，所有线程只读命令与纹理。
  void Raster(int first, int last);

  /// 任务创建失败时主线程接管未分配的行。jthread 离开作用域后才能释放命令。
  void Flush();

  /// 嵌套合成先分别展开内容与遮罩，再按覆盖率合并，旧命令无法表示这次写入，需禁用历史复用。
  void Composite(Canvas& content, Canvas& mask);

  /// 完成 CPU 图层。场景叠加保留预乘颜色和覆盖率，直通图像仅在此处反预乘一次。
  bool Finish();
};

}  // namespace anydiva::sprites

#endif  // ANYDIVA_SRC_SPRITES_SPRITES_CANVAS_H_
