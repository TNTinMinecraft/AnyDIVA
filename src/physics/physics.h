#ifndef ANYDIVA_SRC_PHYSICS_PHYSICS_H_
#define ANYDIVA_SRC_PHYSICS_PHYSICS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "animation/motion.h"
#include "animation/rig_math.h"

namespace anydiva::rig {
struct PhysicsReport;
struct HairReport;
/// 小写骨骼名或布点键到矩阵的映射。矩阵所处的空间由 PhysicsFrame 字段决定。
using PhysicsPose = std::unordered_map<std::string, Mat>;

/// 原始对象集中的一件装备。data 借用完整 OBJ 成员，仅在 load() 期间有效。
/// 同一份成员数据可以由多个 index 共享。
struct SkinSource {
  std::string name;
  std::span<const std::uint8_t> data;
  std::size_t index{};
  int costume_slot =
      -1;  ///< chritm 的 sub_id。独立模型没有装备表时仅接收全局跟随指令。
};

/// CLS 正反面网格可共用一组模拟点，同一布点也可对应 UV 接缝上的多个顶点。
struct ClothBinding {
  std::string sheet;        ///< 布点键前缀，小写的「对象名/正面网格名/」。
  std::vector<int> points;  ///< 以网格原始顶点序号为下标，值为布点序号。
};

/// 一个时刻的动画输入。矩阵使用列向量，距离单位为米，物理求解在世界空间中进行。
struct PhysicsFrame {
  PhysicsPose skin;        ///< 物理介入前的模型空间蒙皮矩阵，已乘逆绑定矩阵。
  Mat model = Identity();  ///< 角色模型空间到世界空间的变换，不含相机。
  Vec wind{};              ///< 舞台原始风速，世界空间米/秒。
  PhysicsPose joints;      ///< 可选的模型空间绝对关节矩阵，未乘逆绑定矩阵。
  std::vector<MotionLayer>
      layers;  ///< 当前动作叠层，首层选择物理参数，所有层参与 OPD 混合。
  float wind_scale = 1.f;  ///< 本次采样的角色 WIND 倍率，允许负值。
};

/// 每名演员独立持有一套解算状态、碰撞体和回跳检查点，同装扮的演员也不能共用。
/// OSG 表示链状附属骨骼，CLS 表示布料网格，OPD 表示动作附带的预计算轨迹。
class Physics {
  // 仅允许逐阶段回归夹具构造指定起始状态，生产调用仍只通过 Sample 推进。
  friend struct OsageFixture;
  struct Impl;
  std::unique_ptr<Impl> impl_;

 public:
  /// 按秒采样历史动画。输入帧会复用，须覆盖所有有效的关节和蒙皮条目。
  /// 演员隐藏时返回 false，跳过该步物理更新。
  using History = std::function<bool(double, PhysicsFrame&)>;
  /// 将模型空间的骨架姿态绑定到装备，并求值服装辅助骨。只在装配期间同步调用。
  using PoseBinder =
      std::function<void(const std::array<Mat, 201>&, PhysicsFrame&)>;
  /// 创建空解算器，首次成功加载装备后才开始模拟。
  Physics();
  ~Physics();
  Physics(Physics&&) noexcept;
  Physics& operator=(Physics&&) noexcept;

  /// 从 ROM 读取装备并建立约束关系。解析失败会保留此前的模型和解算状态。
  void Load(const Rom& rom, const std::vector<SkinSource>& objects);
  /// 查询网格布点映射。未绑定时返回空指针，成功换装后旧指针失效。
  const ClothBinding* Cloth(std::string_view object,
                            std::string_view mesh) const;
  /// 按舞台事件和动作编号加载碰撞参数，同时复制演出槽位 performer（0–5）的步长轨。
  /// 生成该演员的 OSG 快照。未提供绑定器时只使用动作骨架，所有参数仅在调用期间借用。
  void LoadStage(const Rom& rom, const Song& song,
                 const ChartTimeline& timeline, int performer = 0,
                 const MotionPlayer* motion = nullptr,
                 const PoseBinder& bind = {});
  /// 丢弃实时状态和回跳检查点，保留装备、舞台和装载期生成的快照。
  void Reset();
  /// 仅供离线核验。禁用实时发束的额外接触修正和显示过渡，切换时清除历史。
  void SetRawOsage(bool enabled);

  /// 实时姿态不可用时只标记隐藏。低帧率跨过整帧本身不会造成角色重现。
  void HideRuntime();
  /// 后退必须先切回固定步，再求显示骨架和碰撞体。此查询不推进游标。
  bool CanAdvanceRuntime(double seconds) const;
  /// 已加载的 OSG 链数。
  std::size_t ChainCount() const;
  /// 已加载的 CLS 布片数，正反面合计一片。
  std::size_t SheetCount() const;
  /// OSG 粒子总数，不含布点。
  std::size_t NodeCount() const;
  /// 上次绘制时采用 OPD 回放的链数与布片数之和。
  std::size_t RecordedCount() const;
  /// 用显示时刻的姿态重建世界空间调试图元。接触记录来自最近一次物理步。
  void Inspect(const PhysicsFrame&, PhysicsReport&) const;
  /// 为离线审计复核当前实时发束的接触、方向和速度。请在 60 Hz 整步采样后调用。
  void InspectHair(HairReport&) const;
  /// 在乐曲时间 seconds 采样，将附属骨骼和布点矩阵写回 skin。
  /// 跳转时从目标步之前的检查点重演。未提供 history 时，缺失步沿用输入姿态，
  /// 只有提供一致的历史动画，跳转才可复现固定步轨迹。实时步间隔不能从秒数重建。
  /// merged_ratio 为正时一次调用代表一次实际更新，不能再补做中间整步。
  /// wind 为全局风，wind_scale 仅用于 OSG。CLS 在预热和普通步均取原始风。
  void Sample(double seconds, PhysicsPose& skin, const Mat& model, Vec wind,
              const History& history = {}, const PhysicsPose* joints = nullptr,
              std::span<const MotionLayer> layers = {},
              float merged_ratio = 0.f, float wind_scale = 1.f);

  void Sample(double seconds, PhysicsFrame& frame, const History& history = {},
              float merged_ratio = 0.f) {
    Sample(seconds, frame.skin, frame.model, frame.wind, history, &frame.joints,
           frame.layers, merged_ratio, frame.wind_scale);
  }
};
}  // namespace anydiva::rig

#endif  // ANYDIVA_SRC_PHYSICS_PHYSICS_H_
