#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_ROUTE_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_ROUTE_H_

namespace anydiva::rig::solver {

/// 590560 与 590E50 共用 OSG 阶段选择。full 属于整件装备，calc_type 来自本链实际生效的根。
struct OsageRoute {
  int calc_type{};
  bool full{};

  /// 194A2660 遍历对象全表，或仅遍历加入 O+1D0 子表的类型 2。
  bool CallsStages() const { return full || calc_type == 2; }

  /// 5946E0 的类型 1 提前返回，不写完成位。已完成阶段 5 的链跳过播放槽 4 或预演槽 10。
  bool Combined() const { return !CallsStages() || calc_type == 1; }

  /// 有效且未暂停的链正常只预测一次。0 表示合并解算，1 和 2 对应预测的阶段号。
  int PredictPhase(bool early) const {
    return Combined() ? 0 : (early ? 1 : 2);
  }

  /// round 从零计算，只统计该链实际执行的合并轮次。六阶段继续使用角色时钟的步长。
  float Step(int round, float staged_step = 1.f) const {
    if (!Combined())
      return staged_step;
    return round == 0 ? 4.f : round == 1 ? 2.f : 1.f;
  }
};

/// 对象 O+1B8 的已知来源。BOC 必须成功绑定两端，仅有声明不能开启全表。
inline bool NeedsFullStages(int collision, bool specialized, bool bound_boc,
                            bool normal_refs) {
  return (specialized ? collision > 0 : collision != 0) || bound_boc ||
         normal_refs;
}

}  // namespace anydiva::rig::solver

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_ROUTE_H_
