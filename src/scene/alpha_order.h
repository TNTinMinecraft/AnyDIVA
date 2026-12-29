#ifndef ANYDIVA_SRC_SCENE_ALPHA_ORDER_H_
#define ANYDIVA_SRC_SCENE_ALPHA_ORDER_H_

#include <algorithm>
#include <cstdint>

namespace anydiva {

/// DSC 96 / 101 的提交顺序。普通透明材质在模式 2 和模式 1 之间绘制。
struct AlphaOrder {
  std::uint8_t queue{};
  std::uint8_t bucket{};
  float opacity =
      1.f;  ///< 顶点调试副本上的原始倍率，上传时还原材质自身覆盖率。

  /// 590859 与 249820 选择三组标志。透明度接近 1 时恢复普通材质队列。
  static AlphaOrder ForBatch(float alpha, int mode, bool cutout, bool blend) {
    if (!(alpha < 1.f - 1e-6f))
      return {};
    const int base = mode == 2 ? 0x1a : mode == 1 ? 0x17 : 0x14;
    // 45CF0E 依次区分原始不透明、镂空与透明网格。45B6C0 截断而非四舍五入。
    return {static_cast<std::uint8_t>(base + (blend    ? 2
                                              : cutout ? 1
                                                       : 0)),
            static_cast<std::uint8_t>(std::clamp(alpha * 255.f, 0.f, 255.f)),
            alpha};
  }

  /// 组内仅第三个子队列沿用材质的透明混合。其余网格仍按原始深度互相遮挡。
  bool Blended() const { return queue && (queue - 0x14) % 3 == 2; }

  /// 4DA76B、4DA85F、4DA88F 依次提交三组。45B87E 在组内从 255 向 0 扫描。
  int Key() const {
    constexpr int kGroup = 256 * 3;
    if (!queue)
      return kGroup;
    const int group = queue >= 0x1a ? 0 : queue >= 0x17 ? 2 : 3;
    return group * kGroup + (255 - bucket) * 3 + (queue - 0x14) % 3;
  }
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_ALPHA_ORDER_H_
