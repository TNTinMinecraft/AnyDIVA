#ifndef ANYDIVA_SRC_DEBUG_DEBUG_DSC_H_
#define ANYDIVA_SRC_DEBUG_DEBUG_DSC_H_

#include <vector>

namespace anydiva {

class ChartTimeline;

/// 每场演出独立持有 DSC 筛选条件和跟随游标，F10 直接恢复默认状态。
class DscInspector {
  char search_[96]{};
  int filter_{}, anchor_ = -1;
  bool skipped_ = true, follow_ = true;
  // 只缓存本场不可变脚本内的行号，不跨演出持有指令、参数或 ImGui 指针。
  bool indexed_ = false;
  std::vector<int> rows_;

  // 仅在筛选条件变化时扫描整份脚本。渲染帧只二分当前指令，再绘制可见行。
  void Rebuild(const ChartTimeline& timeline);

 public:
  /// 在已开始的 ImGui 窗口中绘制指令。allow_seek 为假时只能检查，不改 seek_to。
  /// seconds 和 seek_to 都以音频原点为零，跳转不直接修改播放器时钟。
  void Draw(const ChartTimeline& timeline, double seconds, bool allow_seek,
            double& seek_to);
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_DEBUG_DEBUG_DSC_H_
