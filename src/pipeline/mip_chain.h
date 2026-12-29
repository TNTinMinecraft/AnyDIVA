#ifndef ANYDIVA_SRC_PIPELINE_MIP_CHAIN_H_
#define ANYDIVA_SRC_PIPELINE_MIP_CHAIN_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace anydiva {
struct SceneImage;
class StageScene;

namespace material {
using MipBuffers = std::vector<std::vector<std::uint8_t>>;

/// 工作线程收集静态材质的完整 mip 数据，顺序与场景图像槽一致。
/// 消耗原图，流式材质仍由动画持有。取消或异常时必须丢弃整个候选场景。
MipBuffers PrepareMips(StageScene& scene, const std::atomic_bool& cancelled);
/// 检查原图尺寸及源层级，返回完整 BC 链或解码后的 RGBA8 链字节数。无效数据抛异常。
std::uint32_t MipBytes(const SceneImage& image);

/// 保留每面的原始 mip，补齐缺失末级。目标空间须独立且长度等于 MipBytes，可在加载线程运行。
void WriteMips(const SceneImage& image, std::span<std::uint8_t> destination);
}  // namespace material
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_MIP_CHAIN_H_
