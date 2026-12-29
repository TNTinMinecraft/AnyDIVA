#ifndef ANYDIVA_SRC_PIPELINE_CAPTIONS_H_
#define ANYDIVA_SRC_PIPELINE_CAPTIONS_H_

#include <span>

#include "pipeline/render.h"
#include "sprites/lyrics.h"

namespace anydiva {

/// 一场演出只保留一个字库，MV、节奏游戏和 F7 备用面板共用。
/// 加载线程生成 CPU 数据。首次绘制后纹理由本对象持有，必须在 bgfx 退出前销毁。
class Captions {
  LyricAtlas atlas_;
  Texture texture_;

  /// 将 1080p 设计坐标投影到 16:9 画面内，按原纹素 UV 提交。空行或上传失败返回 false。
  bool Draw(std::span<const LyricQuad> quads, float bottom_inset);

 public:
  /// 只读本曲使用的 ROM 字形，资源读取失败由调用方决定回退样式。
  Captions(const Rom& rom, const Song& song);

  /// 演奏界面左上角的曲名，与歌词开关无关。
  bool Title();
  /// key 已由本拍的歌词时钟选好。bottom_inset 是 MV 控制栏遮挡的屏幕像素高度。
  bool Line(int key, bool gameplay, float bottom_inset = 0);
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_PIPELINE_CAPTIONS_H_
