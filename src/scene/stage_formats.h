#ifndef ANYDIVA_SRC_SCENE_STAGE_FORMATS_H_
#define ANYDIVA_SRC_SCENE_STAGE_FORMATS_H_

#include <cstdint>

namespace anydiva {

/// 完整压缩链可原样交给后端，普通图像和不完整链使用 RGBA8。
enum class MipFormat : std::uint8_t { kRgba8, kBc1, kBc3, kBc5 };

/// 渲染线程在会话开始时记录支持的舞台纹理格式。离线资源审计默认读取所有原生链。
struct StageFormats {
  bool bc1 = true;
  bool bc3 = true;
  bool bc5 = true;
  // 部分后端只支持二维 BC 纹理。离线加载未单独指定时沿用二维能力。
  bool cube_bc1 = bc1;
  bool cube_bc3 = bc3;

  /// 仅原生支持的完整 BC 链可以按压缩尺寸计入舞台预算。
  constexpr bool CanPack(MipFormat format) const {
    switch (format) {
      case MipFormat::kBc1:
        return bc1;
      case MipFormat::kBc3:
        return bc3;
      case MipFormat::kBc5:
        return bc5;
      default:
        return false;
    }
  }
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_SCENE_STAGE_FORMATS_H_
