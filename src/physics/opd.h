#ifndef ANYDIVA_SRC_PHYSICS_OPD_H_
#define ANYDIVA_SRC_PHYSICS_OPD_H_

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "animation/motion.h"
#include "animation/rig_math.h"
#include "resources/rom.h"

namespace anydiva::rig {

/// 一件装备上的发链和布料共用局部端点表。丢失或不兼容时，整件装备走实时解算。
class Opd {
  struct Sample {
    int left{}, right{};
    float weight{};
  };

 public:
  /// 仅缓存归档目录，解码后的轨迹由调用方持有。可选记录无效时返回空指针。
  static std::shared_ptr<const Opd> Load(const Rom& rom,
                                         const MotionLayer& layer,
                                         std::string_view object,
                                         int track_count);
  /// frames 是 MOT 帧数，OPD 省略重复的末帧，端点数量须和装备完全一致。
  static std::shared_ptr<const Opd> Decode(std::span<const std::uint8_t> bytes,
                                           int motion_id, int frames,
                                           int track_count);
  /// 返回插值后的局部坐标，frame 为动作局部帧号。非法轨迹索引抛出 out_of_range。
  Vec Tip(int track, double frame) const;

  /// 混合段长（米）和两个局部铰链角（弧度）。每层从旧到新依次合成。
  struct SpanPose {
    float length{}, y{}, z{};
    /// 以当前值为基准逐分量插值，不对跨越 ±π 的角度取最短弧。
    void Blend(const SpanPose& incoming, float weight);
    /// 481FC0 的带模式混合。snapshot 按节点跨步保存，与当前姿态独立。
    /// 只有已知原始 OPD 层模式时调用，不能用 DSC 过渡编号代替。
    void BlendLayer(const SpanPose& incoming, float weight, int mode,
                    SpanPose& snapshot);
    /// 最终写骨固定先 Z 后 Y，各限幅至 ±179°。返回段首矩阵，不推进链长。
    Mat Apply(const Mat& basis) const;
    /// 根据 Apply 后的骨矩阵，将已混合的世界段长换算成局部 X 轴推进量。
    /// 轴退化或只有单位矩阵的舍入误差时保留原长度。
    float LocalSpan(const Mat& bone) const;
  };

  struct Cursor {
    /// 按装备轨迹顺序采样下一段，分别保存相邻两帧的上一端点以计算真实段长。
    SpanPose Next();

   private:
    friend class Opd;
    const Opd* clip_{};
    Sample pair_;
    int track_{}, order_{};
    Mat upstream_{}, basis_{};
    Vec previous_a_{}, previous_b_{};
  };

  /// 从 first 轨开始，upstream 变换记录坐标，root 提供根方向。
  /// 游标只借用当前 Opd，一层一条链各持一份，不能跨越源对象生命周期。
  Cursor begin(int first, double frame, const Mat& upstream, const Mat& root,
               int order) const;

 private:
  int tracks_{}, frames_{};
  std::vector<Vec> tips_;
  Sample SampleAt(double frame) const;
};

}  // namespace anydiva::rig

#endif  // ANYDIVA_SRC_PHYSICS_OPD_H_
