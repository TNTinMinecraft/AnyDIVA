#ifndef ANYDIVA_SRC_PLAYER_CHECKS_H_
#define ANYDIVA_SRC_PLAYER_CHECKS_H_

#include <memory>

namespace anydiva {
struct Rom;
struct Options;
class Renderer;
class Library;
class Scores;
class Input;

namespace player {
struct Show;
class LibraryHost;

/// 在同一窗口检查切换、取消与失败回退，所有偏好只保留在内存。
void TestReload(LibraryHost&, const Options&, Renderer&);

/// 重试必须在真正恢复音轨前重新提交开场。传入空曲库时只检查场景和时钟。
void TestRestart(std::unique_ptr<Show>& show, Renderer& renderer,
                 Library* library, bool keep_paused = false);

/// 以真实谱面验证特殊目标、漏击、重试及音频设备和判定状态在分支切换时的连续性。
void TestBranch(const Rom&, const Options&, Renderer&, Scores&);
/// 用真实输入与窗口循环复查画廊、播放、暂停和演奏快捷键。
void TestControls(const Rom&, const Options&, Renderer&, Library&, Scores&);
/// 走正式的编辑、试穿、取消与提交路径，核对同一时钟下的资源归属与画面。
void TestLive(const Rom&, const Options&, Renderer&, Library&, Scores&, Input&);
/// launch 为真时依次进入练习、MV 和打歌，检查载入中断、结算和返回。
void TestMenuFlow(const Rom&, const Options&, Renderer&, Library&, Scores&,
                  bool launch);
/// 在可见桌面全屏与还原后的窗口按已提交的 AET 图块位置点击 ROM 菜单。
void TestFullscreenMenu(Renderer&, Library&);
}  // namespace player
}  // namespace anydiva

#endif  // ANYDIVA_SRC_PLAYER_CHECKS_H_
