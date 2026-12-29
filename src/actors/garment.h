#ifndef ANYDIVA_SRC_ACTORS_GARMENT_H_
#define ANYDIVA_SRC_ACTORS_GARMENT_H_

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "animation/rig_math.h"

namespace anydiva {
class MotionPlayer;

namespace rig {
struct SkinSource;
struct PhysicsFrame;
}  // namespace rig

/// 每名表演者独立持有服装 EXP 和位置约束，驱动领口、肩袖、手套、荷叶边和衣摆。
/// 同一实例的采样会改写中间姿态，不能由多个表演者同时使用。
class GarmentDrivers {
 public:
  /// 创建空驱动集，首次加载前可安全采样。
  GarmentDrivers();
  /// 释放编译结果和姿态缓存，不持有 ROM 归档。
  ~GarmentDrivers();
  /// 复制已解析的依赖图和姿态，副本随后独立采样。
  GarmentDrivers(const GarmentDrivers&);
  /// 用另一套独立驱动替换当前驱动。
  GarmentDrivers& operator=(const GarmentDrivers&);
  /// 转移已编译的驱动，供加载流程按值返回。
  GarmentDrivers(GarmentDrivers&&) noexcept;
  /// 换装时接管新驱动，释放原来的缓存。
  GarmentDrivers& operator=(GarmentDrivers&&) noexcept;

  /// 按角色骨架和本次选中的对象重建驱动。对象字节只在调用期间借用。
  /// 不支持的表达式沿用模型原有挂接。损坏的二进制结构会抛出异常。
  void Load(const MotionPlayer& motion,
            std::span<const rig::SkinSource> objects);

  /// 返回编译成功的辅助骨数，含仅供下游表达式引用的中间骨。
  std::size_t size() const;

  /// 在本帧角色动作采样之后、物理解算之前调用。按列向量约定写入模型空间矩阵。
  /// 保留 frame 中已有的身体骨姿态。领口和手套等只补充蒙皮，袖裙及衣摆还写入 OSG 锚点。
  void Sample(const MotionPlayer& motion, rig::PhysicsFrame& frame);
  /// 从指定姿态求服装驱动，装配期预演不污染实时播放器的骨架、事件游标和动作层。
  void Sample(const std::array<rig::Mat, 201>& joints,
              rig::PhysicsFrame& frame);

 private:
  // 0 到 200 是原始骨库节点，后续编号按求值顺序映射到 drivers。
  static constexpr int kSkeletonSize = 201;
  struct Driver;
  std::vector<Driver> drivers_;
  std::array<int, kSkeletonSize> parents_{};

  // 每个对象单独解析命名空间，避免同名辅助骨跨模型引用。
  void Append(const MotionPlayer& motion, const rig::SkinSource& source);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_GARMENT_H_
