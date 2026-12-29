#ifndef ANYDIVA_SRC_RESOURCES_EDIT_CAMERA_CLOCK_H_
#define ANYDIVA_SRC_RESOURCES_EDIT_CAMERA_CLOCK_H_

#include <array>
#include <cstddef>
#include <optional>

namespace anydiva {
struct ChartTimeline;
struct EditCamera;

/// 只由演出主线程推进。原版 MOVE_CAMERA 与 EDIT_CAMERA 在派发帧从零起算，
/// 因此需要保留跨帧进度。历史拍照不修改主镜头的状态。
class EditCameraClock {
 public:
  /// 切歌、跳转或更换脚本分支后清空状态。切换画风不改变镜头。
  void Reset() { *this = {}; }

  /// 没有历史时按脚本起点重建当前镜头，时间用秒。恢复播放后沿用余量。
  void Position(const ChartTimeline& timeline, double seconds);

  /// 返回 38/74 实际派发后的秒数。历史姿态不借用当前呈现的进度。
  std::optional<float> MoveAge(int slot, double cue, double seconds) const;

  bool Started() const { return previous_.has_value(); }

  /// 每个主画面调用一次，seconds 是演出时间而非 GPU 呈现或墙钟时间。
  /// step_seconds 为独立步长钟的本轮秒数，零表示没有这项记录。
  void Advance(const ChartTimeline& timeline, double seconds,
               float step_seconds = 0.f);

  /// 仅向本次推进的镜头提供进度。早先照片不得消费或继承当前帧的状态。
  std::optional<float> Weight(const EditCamera& cue, double seconds) const;

 private:
  /// 按原版 256660 的左端速度积分，保留最后半毫秒步产生的余量。
  void Integrate(const EditCamera& cue, float delta);

  struct Move {
    std::optional<double> start;
    float age{};
  };

  std::array<Move, 6> moves_{};
  std::size_t next_move_{};
  std::optional<double> previous_;
  std::optional<double> dispatch_time_;  // 只有实际跨过指令才有派发时刻。
  int offset_ = -1;
  float elapsed_ = 0.f;     // 实际派发后累计的脚本秒数。
  float integrated_ = 0.f;  // 切分步推进到的秒数，可略超出 elapsed_。
  float progress_ = 0.f;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_RESOURCES_EDIT_CAMERA_CLOCK_H_
