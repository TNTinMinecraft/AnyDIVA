#ifndef ANYDIVA_SRC_SPRITES_SONG_ART_H_
#define ANYDIVA_SRC_SPRITES_SONG_ART_H_

#include <functional>
#include <string>

#include "sprites/sprites.h"

namespace anydiva {
struct Song;

namespace sprites {

enum class JacketSource { kNone, kOriginal, kSharedAudio, kThumbnail };

struct SongArt {
  // 固定键 song_bg、song_jk、song_logo。图块持有自身原始图集，不借用调用者的缓存。
  Atlas layers;
  JacketSource jacket = JacketSource::kNone;
};

using AtlasLookup = std::function<Atlas(const std::string&)>;

/// 按曲目、共用音轨、选曲缩略图依次补缺。调用者决定语言层，可复用已加载的缩略图。
SongArt ResolveSongArt(const Song& song, const AtlasLookup& load,
                       const Atlas* thumbnails = nullptr);

}  // namespace sprites
}  // namespace anydiva

#endif  // ANYDIVA_SRC_SPRITES_SONG_ART_H_
