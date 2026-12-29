#ifndef ANYDIVA_SRC_SPRITES_SPRITES_H_
#define ANYDIVA_SRC_SPRITES_SPRITES_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "scene/scene.h"

namespace anydiva {

/// 使用曲库已选定的音轨路径查共用封面，最后尝试缩略图。缺图或格式无效时返回空图。
SceneImage LoadCover(const std::filesystem::path& rom, int pv,
                     const std::filesystem::path& audio = {});
/// 读取预设 T 恤 BODY，保留材质 UV 方向。缺图或图集布局不符时抛出异常。
SceneImage ShirtImage(const std::filesystem::path& rom_root, int shirt);

namespace sprites {

using Bytes = std::vector<std::uint8_t>;

struct File {
  Bytes data;
  /// 从文件偏移读取小端整数，越界抛出异常。
  std::uint32_t U32(std::size_t offset) const;
  /// 读取有限的 IEEE 754 单精度值，拒绝 NaN 和无穷值进入变换或尺寸计算。
  float Real(std::size_t offset) const;
  /// 读取最多 4095 字节、以零结尾的资源名。保留 AET 锚点中的空格。
  std::string Name(std::size_t offset) const;
  /// 返回文件拥有的只读区间，调用方不可在文件释放或移动后继续使用。
  std::span<const std::uint8_t> Slice(std::size_t pos, std::size_t size) const;
};

/// 按字节上限读取普通文件，路径不存在时返回空文件，读取失败或超限时抛出异常。
File Read(const std::filesystem::path& path, std::size_t limit);
/// 仅折叠资源键的 ASCII 大小写，保留其余 UTF-8 字节。
std::string Lower(std::string key);
/// ROM 中的歌曲与图集编号至少占三位，超过三位时不截断。
std::string PvCode(int pv);

// 共享只读的 SPR/TXP 文件，图块记录纹理内的像素矩形和数据偏移，可见后才分配 RGBA。
struct Tile {
  int x{}, y{}, width{}, height{}, texture_width{}, texture_height{}, format{};
  std::shared_ptr<const File> file;
  std::size_t begin{}, size{}, chroma{};
  /// 返回独立持有的直通 RGBA8。菜单和 MV 默认翻转到左上原点，材质印花传 false。
  SceneImage Decode(bool flip_y = true) const;
  /// 图块预取按行检查退出请求，切歌时不必等整张大图解完。取消返回空图。
  SceneImage Decode(bool flip_y, std::stop_token stop) const;
};

using Atlas = std::map<std::string, Tile>;
/// stem 不含 spr_ 前缀，先读取散装 BIN，再尝试同名 FARC。未找到时返回空图集。
Atlas Load(const std::filesystem::path& rom, const std::string& stem);
/// 依 AET 表的集名查找动画，缺少映射时沿用标准名称。路径仍属于原挂载。
std::filesystem::path AnimationPath(const std::filesystem::path& rom,
                                    const std::string& stem);

}  // namespace sprites
}  // namespace anydiva

#endif  // ANYDIVA_SRC_SPRITES_SPRITES_H_
