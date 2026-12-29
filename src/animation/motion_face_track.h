#ifndef ANYDIVA_SRC_ANIMATION_MOTION_FACE_TRACK_H_
#define ANYDIVA_SRC_ANIMATION_MOTION_FACE_TRACK_H_

#include <cstdint>
#include <span>
#include <stdexcept>

#include "animation/motion_internal.h"
#include "resources/asset_io.h"

namespace anydiva::mot {

/// MOTHEAD 的表情与视线分别派发。同一张角色动作表的首项由两套槽号引用。
struct FaceMotionChannels {
  bool expression{};
  bool gaze{};

  /// 只识别当前资源中从第零帧同步、无过渡和偏移的首槽请求。
  /// 其他眼球槽（如 224）仍读取主动作。截断或错误的可选表不覆盖原有姿态。
  static FaceMotionChannels Decode(std::span<const std::uint8_t> bytes,
                                   int motion_id) {
    if (motion_id < 0 || bytes.size() < 16 || bytes.size() > (32u << 20))
      return {};
    Reader input{bytes};
    if (input.Word(0) == 2) {
      const int offset = input.Word(4);
      if (offset < 8 || offset > int(bytes.size()) - 16)
        return {};
      input.bytes = bytes.subspan(offset);
    }
    const int first = input.Word(4), last = input.Word(8);
    const int table = input.Word(12), size = int(input.bytes.size());
    if (first < 0 || motion_id < first || motion_id > last || table < 16 ||
        table + 4LL * (std::int64_t(last) - first + 1) > size)
      return {};
    const int entry = input.Word(table + 4 * (motion_id - first));
    if (entry < 16 || entry > size - 32)
      return {};
    // 磁盘 +18h 指向 12 字节的事件表。+14h 是独立的静态预演参数。
    const int start = input.Word(entry + 0x18);
    if (start < 16)
      return {};
    FaceMotionChannels channels;
    for (int at = start; at <= size - 12; at += 12) {
      const int op = input.Word(at);
      if (op < 0 || op > 255 || input.Word(at + 4) > 0)
        break;
      if ((op != 0x35 && op != 0x39) || input.Word(at + 4) != 0)
        continue;
      // 4F0CC0 / 4F0E50 把 20 字节的载荷传给表情和视线控制器。
      const int data = input.Word(at + 8);
      if (data < 16 || data > size - 20)
        return {};
      const bool sync =
          input.Number(data + 4) == 0 && input.Number(data + 8) == 0 &&
          input.Word(data + 12) == 1 && input.Number(data + 16) == 0;
      if (op == 0x35)
        channels.expression = sync && input.Word(data) == 214;
      else
        channels.gaze = sync && input.Word(data) == 226;
    }
    return channels;
  }

  /// 与 MOT 相同，按实际动作库名和数据库 ID 寻址。缺少可选资源时保留 DSC。
  static FaceMotionChannels Load(const Rom& rom, const MotionEntry& entry) {
    try {
      const auto path = rom.Local("rob/mothead_" + entry.set + ".bin");
      if (AssetIsFile(path))
        return Decode(LoadFile(path, 32u << 20), entry.id);
    } catch (const std::runtime_error&) {
      return {};
    }
    return {};
  }
};

}  // namespace anydiva::mot

#endif  // ANYDIVA_SRC_ANIMATION_MOTION_FACE_TRACK_H_
