#ifndef ANYDIVA_SRC_MENU_CUSTOM_PREVIEW_H_
#define ANYDIVA_SRC_MENU_CUSTOM_PREVIEW_H_

#include <memory>
#include <string_view>

#include <imgui.h>

namespace anydiva {
struct Rom;
struct ShirtDesign;

/// 自定义菜单专用的单演员预览。后台任务只读 ROM，图形资源只在渲染线程创建和释放。
class CustomPreview {
 public:
  CustomPreview();
  ~CustomPreview();
  CustomPreview(const CustomPreview&) = delete;
  CustomPreview& operator=(const CustomPreview&) = delete;

  /// 以菜单秒数采样当前造型。返回本帧借用的 640×960 预乘纹理编号。
  /// 编辑器可传入只读笔迹快照，同一轮预览应复用同一个指针。
  /// 同一帧内每个独立模型需要不同的 channel，范围 0–5。未就绪或失败时返回 0。
  ImTextureID Draw(const Rom& rom, std::string_view outfit, bool toon,
                   double time, int turn, int zoom,
                   std::shared_ptr<const ShirtDesign> draft = {},
                   int channel = 0);
  /// 离开页面时中止待提交的任务。迟到结果不允许覆盖下一套造型。
  void Clear();
  /// 回收已取消且已完成的任务，不阻塞菜单帧等待磁盘读取。
  void CollectCancelled();
  /// 比较当前服装和已保存印花版本，试穿草稿不能匹配普通衣橱。
  bool Matches(std::string_view outfit) const;
  /// 在提交当前帧之前转交缓存。后台任务引用的 State 对象地址保持不变。
  void Swap(CustomPreview& other) noexcept;
  /// 当前所选模型的动态网格与预览目标均已可用。
  bool Ready() const;
  /// 加载或上传失败时显示恢复提示，避免将永久失败误报为正在加载。
  bool Failed() const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_CUSTOM_PREVIEW_H_
