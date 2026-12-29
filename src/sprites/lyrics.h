#ifndef ANYDIVA_SRC_SPRITES_LYRICS_H_
#define ANYDIVA_SRC_SPRITES_LYRICS_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

namespace anydiva {
class ChartTimeline;
struct Rom;
struct Song;

/// 一个原版文字精灵。位置按 1920×1080 左上角为原点，UV 归一化并与 R8 数据同向。
struct LyricQuad {
  float x{}, y{}, w{}, h{};
  float u0{}, v0{}, u1{}, v1{};
};

/// 单曲字库。像素和几何均由本对象持有，调用方上传 R8 后可以释放 alpha。
struct LyricAtlas {
  int width{}, height{};
  std::vector<std::uint8_t> alpha;
  std::size_t
      missing{};  ///< 标题与歌词中缺少的不同码点数，缺字的整条文本不生成几何。
  std::vector<LyricQuad> title;
  std::map<int, std::vector<LyricQuad>> mv, game;

  /// 从当前 ROM 的 fontmap 和 fnt_36 读取字形。本函数不访问 GPU，可在加载线程运行。
  /// 源文件损坏时抛出异常，不返回部分图集。缺字或没有歌词不视作损坏。
  static LyricAtlas Load(const Rom&, const Song&);

  /// 按音轨秒数查最后生效的歌词，允许回跳。无歌词、清屏或缺字时返回空视图。
  /// 返回值借用本对象的几何数据，调用方不可跨换歌持有。
  std::span<const LyricQuad> Line(const ChartTimeline&, double seconds,
                                  bool gameplay) const;
  /// 主播放已按实际派发时钟解析歌词键，负值表示清屏。
  std::span<const LyricQuad> Line(int key, bool gameplay) const;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_SPRITES_LYRICS_H_
