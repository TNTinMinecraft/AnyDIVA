#ifndef ANYDIVA_SRC_ACTORS_SHIRT_H_
#define ANYDIVA_SRC_ACTORS_SHIRT_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anydiva {

struct SceneImage;

inline constexpr int kShirtSlots = 5;
inline constexpr int kShirtFirstDesign = 33;
inline constexpr int kShirtSize = 512;

/// 五个设计共用同一套正反面，所有角色均读取同一份用户笔迹。
/// 画布原点在左上角，像素为未预乘的 RGBA，透明处沿用 ROM 原始布料。
using ShirtPixel = std::array<std::uint8_t, 4>;

struct ShirtDesign {
  using Side = std::vector<ShirtPixel>;
  std::array<Side, 2> sides{Side(kShirtSize * kShirtSize),
                            Side(kShirtSize * kShirtSize)};
  /// 按画布像素坐标画连续圆头线，半径 1–64。透明色为橡皮。
  void Stroke(int side, int x0, int y0, int x1, int y1, int radius,
              ShirtPixel pixel);
  /// 四连通区域填色。可选的单通道遮罩与画布同尺寸，低于半透明的像素阻断连通。
  void Fill(int side, int x, int y, ShirtPixel pixel,
            std::span<const std::uint8_t> mask = {});
};

/// 从任意已验证的 CODE:NNN:PP 印花键生成 A–E，保留其独立装备。
std::string ShirtKey(std::string_view outfit, int slot);
/// 读取自定义印花号，普通衣服和预设印花返回 −1。
int ShirtSlot(std::string_view outfit) noexcept;
/// 启动时绑定 AnyDIVA 自有存档目录。调用本身不创建目录，不改 ROM 或 Steam 存档。
void SetShirtDirectory(const std::filesystem::path& directory);
/// 返回独立草稿。未保存过的槽位透明，损坏或不可读时抛出，不会擅自覆盖。
ShirtDesign LoadShirt(int slot);
/// 两面同时写入临时文件，成功替换后才使菜单及演员缓存失效。
void SaveShirt(int slot, const ShirtDesign& design);
/// 返回演员加载时复用的纹理版本键。−1 表示非自定义造型，返回零。
std::uint64_t ShirtRevision(int slot);
/// 以第 0 张原版 BODY 为布料底图，将两面笔迹合入原始 UV，返回完整材质图。
SceneImage CustomShirtImage(const std::filesystem::path& rom, int slot);
/// 仅用于编辑器未保存的试穿快照，不修改已保存图像或全局目录。
SceneImage CustomShirtImage(const std::filesystem::path& rom,
                            const ShirtDesign& draft);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_SHIRT_H_
