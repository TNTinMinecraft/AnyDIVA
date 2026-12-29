#ifndef ANYDIVA_SRC_ACTORS_COSTUME_H_
#define ANYDIVA_SRC_ACTORS_COSTUME_H_

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "actors/assets.h"

namespace anydiva {

/// 数值对应 chritm_prop 角色表中的 sub_id，独立于界面顺序和 cstm_item.id。
enum class CostumeSlot {
  kHair = 1,
  kHead = 0,
  kFace = 4,
  kNeck = 8,
  kBack = 16
};

struct CostumeOption {
  int id;  ///< 菜单缩略图与存档使用的 cstm_item.id，0 是有效的面饰。
  std::string name;
  int module;  ///< 发型关联的 bind_module，通用饰品通常为 -1。
};

/// 按原始 sort_index 枚举角色可用的独立发型或饰品，不包含默认项和卸下项。
std::vector<CostumeOption> CostumeOptions(const Rom& rom,
                                          std::string_view outfit,
                                          CostumeSlot slot);
/// 菜单已持有衣橱时直接查询当前快照，按键、滚动无需重新访问文件系统。
std::vector<CostumeOption> CostumeOptions(const Wardrobe& list,
                                          std::string_view outfit,
                                          CostumeSlot slot);
/// 读取显式选择。-1 为服装原有部件，-2 为卸下饰品，非负数为物品编号。
int CostumeSelection(std::string_view outfit, CostumeSlot slot);
/// 返回修改单个槽后的完整造型键，保持其他槽和印花。无效编号或跨角色发型会抛出。
std::string SetCostumeOption(const Rom& rom, std::string_view outfit,
                             CostumeSlot slot, int id);
/// 当编辑的是已解出的整套造型时可在相同目录中完成替换，避免切换 ROM 时串用装备。
std::string SetCostumeOption(const Wardrobe& list, std::string_view outfit,
                             CostumeSlot slot, int id);
/// 只取整套造型的编号与印花。缩略图和服装列表定位都使用此键。
std::string OutfitBase(std::string_view outfit);
/// 同角色更换衣服和印花时保留独立装备，换人时清除旧角色的选择。
std::string ReplaceOutfitBase(std::string_view outfit, std::string_view base);
/// 校验该次挂载的配置，并按固定槽位顺序编码。调用者已经确认基础造型存在。
std::string ValidateEquipment(const Wardrobe& list, std::string_view outfit);

/// 单个装备槽。纯纹理部件可能没有网格，仍需加载其声明的贴图集和替换关系。
struct CostumePart {
  int slot{};
  std::vector<std::string> sets, objects;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> swaps;
  bool from_extension{};  ///< 仅追加表部件允许经过验证的别名和可选贴图回退。
};

/// 解析后的模型与印花。−1 保留衣服原纹理，0–32 使用 ROM 预设，33–37 为设计 A–E。
struct Costume {
  std::vector<CostumePart> parts;
  int shirt = -1;
  std::uint32_t shirt_texture = UINT32_MAX;
  std::string character;  ///< 实际造型的角色代号，独立于曲目的默认演出者。
  float face_depth{};     ///< 已装备物品的最大遮挡代理前移量，单位为米。
};

/// 将从 1 开始的服装号和可选印花号编码为 CODE:NNN[:PP]。这里只格式化，合法性由目录校验。
std::string OutfitKey(std::string_view code, int number, int print = -1);
/// 解析指定造型的全部部件，缺失造型或纹理时抛出，调用者仍持有上一次有效的阵容。
Costume ResolveCostume(const Rom& rom, std::string_view outfit);
/// 返回原始模块表的缩略图编号。未知造型返回 −1。
int CostumeModule(const Rom& rom, std::string_view outfit);
/// 从当前衣橱查找模块 ID，适合在同一帧绘制多张卡片。缺少目录或模块时返回 −1。
int CostumeModule(const Wardrobe& list, std::string_view outfit);
/// 合并本体和 DLC 的造型表，返回按角色和模块显示顺序排列的独立副本。
Wardrobe CostumeList(const std::filesystem::path& root);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_COSTUME_H_
