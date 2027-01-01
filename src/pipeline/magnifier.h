#ifndef ANYDIVA_SRC_PIPELINE_MAGNIFIER_H_
#define ANYDIVA_SRC_PIPELINE_MAGNIFIER_H_

#include <cstdint>

namespace anydiva::pipeline_detail {

/// 使用本帧 ContentViewport 已求出的物理像素范围，包含黑边偏移。
struct MagnifierViewport {
  int left, top, width, height;

  struct Pixel {
    int x, y;
    bool operator==(const Pixel&) const = default;
  };

  /// SDL/ImGui 鼠标为逻辑坐标。先换算到交换链，再去掉内容区偏移。
  /// 指针在黑边或移出窗口时维持原有的画面中心预览。
  constexpr Pixel Cursor(float x, float y, float scale_x, float scale_y) const {
    const Pixel center{width / 2, height / 2};
    if (!(x >= 0 && y >= 0 && scale_x > 0 && scale_y > 0))
      return center;
    const float px = x * scale_x, py = y * scale_y;
    if (px >= left && px < left + width && py >= top && py < top + height)
      return {int(px) - left, int(py) - top};
    return center;
  }

  /// 对应放大镜网格中的像素中心。画质倍率会使最终纹理和输出尺寸不同，
  /// 左下原点后端只在读取纹素时翻转行号。
  constexpr Pixel Texel(Pixel cursor, int tex_w, int tex_h, bool flip) const {
    auto sample = [](int pixel, int output, int texture) {
      return int(((2 * std::int64_t(pixel) + 1) * texture) / (2LL * output));
    };
    const int row = flip ? height - 1 - cursor.y : cursor.y;
    return {sample(cursor.x, width, tex_w), sample(row, height, tex_h)};
  }
};

}  // namespace anydiva::pipeline_detail

#endif  // ANYDIVA_SRC_PIPELINE_MAGNIFIER_H_
