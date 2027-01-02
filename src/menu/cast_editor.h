#ifndef ANYDIVA_SRC_MENU_CAST_EDITOR_H_
#define ANYDIVA_SRC_MENU_CAST_EDITOR_H_

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include <SDL3/SDL_keycode.h>

#include "actors/assets.h"

namespace anydiva {

/// 曲库筛选与角色卡片共用同一套 ROM 代号，首项表示不按角色筛选。
inline constexpr const char* kCastFilters[]{"全部角色", "MIK", "RIN", "LEN",
                                            "LUK",      "MEI", "KAI", "NER",
                                            "HAK",      "SAK", "TET"};

/// 播放器传入本帧的渲染风格与预览快捷键，编辑器回传按钮请求。
/// 选曲界面无需传入这些工具，只有演出中的编辑器显示 F2 和 F7。
struct LiveCastTools {
  bool toon{}, preview{}, toggle_style{};
};

/// 曲库与演出共用的阵容编辑器。调用方在 UI 线程驱动输入和绘制。
/// 每次打开会建立独立草稿，跨次打开只复用同一份 ROM 的目录与解码缓存。
class CastEditor {
  struct CastPortraits;
  struct Draft;
  const Rom& rom_;
  Wardrobe& outfits_;
  std::unique_ptr<CastPortraits> portraits_;
  std::unique_ptr<Draft> draft_;

 public:
  /// 返回草稿所属 PV，避免直接启动演出时误写曲库光标所在的歌曲。
  /// 临时预览保留草稿，最终应用仍需由播放器确认资源加载成功。
  struct Change {
    int pv;
    std::string selection;
    bool temporary;
  };

  /// ROM 和服装目录由曲库持有，两者都须比编辑器活得更久。
  CastEditor(const Rom& rom, Wardrobe& outfits);
  /// 先在 UI 线程释放草稿纹理，再停止并等待后台读取线程。
  ~CastEditor();

  /// 在标题或选曲期间预读角色首屏。歌曲引用必须来自已挂载的 ROM。
  void WarmUp(const Song& song, std::string initial);
  /// 从已保存的替换串中临时剔除当前 ROM 缺少的造型，不修改偏好或其他演出位置。
  static std::string AvailableSelection(const Song& song,
                                        const Wardrobe& outfits,
                                        const std::string& saved);
  /// 使用实际演出曲目和现有替换串打开草稿。资源异常由曲库展示。
  void Open(const Song& song, const std::string& initial, bool clothes);
  /// 处理编辑器独占的按键。返回 true 时由外层在本帧关闭弹窗。
  bool Key(SDL_Keycode key, bool ctrl);
  /// 在已打开的 ImGui 弹窗中绘制并上传纹理，只有预览和应用才产生结果。
  std::optional<Change> Draw(bool open, bool& dismiss, LiveCastTools* tools);
  /// 撤回当前页尚未完成的读取，保留可复用的解码结果，不阻塞 UI。
  void CancelPortraits();
  /// 可见项已上传或确定缺图后才能截图。decoded 只统计取到原图的条目。
  bool PortraitsReady(std::size_t* decoded) const;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_CAST_EDITOR_H_
