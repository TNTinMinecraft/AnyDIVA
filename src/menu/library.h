#ifndef ANYDIVA_SRC_MENU_LIBRARY_H_
#define ANYDIVA_SRC_MENU_LIBRARY_H_

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <SDL3/SDL_keycode.h>
#include <imgui.h>

#include "actors/assets.h"
#include "app/preferences.h"
#include "gameplay/scores.h"
#include "media/media.h"
#include "media/menu_audio.h"
#include "menu/cast_editor.h"
#include "menu/catalog_covers.h"
#include "menu/gallery.h"
#include "menu/rom_menu.h"
#include "menu/settings_layout.h"
#include "pipeline/render.h"
#include "player/player.h"

namespace anydiva {

/// 一次播放所需的曲目快照，用于异步加载时隔离曲库光标与演出状态。
struct Request {
  Song song;
  Mode mode = Mode::kMovie;
  std::string cast;
  int level{};
  bool playlist{};
  std::optional<bool> toon;
  std::optional<int> branch;
  double start{};
  bool
      auto_branch{};  // 本次请求是否跟随特殊目标判定，MV 和手动选择不预载另一分支。
  std::string
      menu_language{};  // 演出请求的 ROM 语言快照，后台载入不读取可变菜单。
  RhythmDisplay rhythm_display{};
  bool no_fail{};  // 普通演奏可单独开启不失败，不改变模式，也不提交本地纪录。
  int song_offset{};  ///< 单曲校准毫秒，不包含全曲校准或目标构造的固定修正。
};

/// 切换曲库时只传值和稳定编号。所有表、曲目指针、音频与图集仍归各自的挂载所有。
struct AssetReload {
  std::string menu_language;
  int render_percent = SceneQuality::kMaxPercent;
  bool dlc{};          ///< 目标挂载实际使用的值，包含本次启动的命令行覆盖。
  bool dlc_changed{};  ///< 未编辑 DLC 的情况下，不覆盖原本的启动偏好。
  int pv{};
  std::string page;
  bool rom_options{};
  int tab{}, option_row{}, start_row{};
  bool registering{};
  int level{}, category{}, sort{}, filter{}, index{}, kana_group{},
      chart_group{};
  bool descending{};
  std::string search;
  std::set<int> alternate_videos, rhythm_videos;
  std::map<int, PlaylistSelection> registrations;
  int practice_start{};
};

/// 维护当前 ROM 的曲库、菜单与播放请求。UI 线程负责派发输入并推进每帧绘制。
class Library {
  friend class RomMenu;
  friend struct player::MenuProbe;
  const Rom& rom_;
  const Options& opts_;
  SystemSettings system_;
  std::function<bool()> save_options_;
  std::function<void(bool)> open_assignment_;
  bool preview_options_{};
  Scores& scores_;
  CatalogCovers covers_;
  // view_ 和 song_ 均借用 rom_.songs。筛选可以使 song_ 为空，原始曲库不会重排。
  std::vector<const Song*> view_;
  int selector_total_{};  ///< 当前曲库在分类前可访问的总数，由 Refresh 统一更新。
  const Song* song_{};
  Gallery gallery_;
  std::unique_ptr<MenuAudio> menu_audio_;
  bool menu_preview_{}, auto_preview_ = true, preview_pending_{},
                        on_selector_{};
  Clock::time_point preview_after_{};
  int menu_theme_ = -1, selector_theme_ = -1;
  static constexpr const char* kBgmThemes[]{"自动（跟随页面）", "Vox", "verB",
                                            "Future Tone"};
  std::unique_ptr<RomMenu> game_;
  // 从 ImGui 曲库启动时只借用 ROM 载入页，不改变当前菜单或偏好。
  std::unique_ptr<RomMenu> loading_menu_;
  bool exit_yes_{}, toon_{}, cover_grid_{};
  float bgm_volume_ = 1.f, se_volume_ = 1.f, button_volume_ = 1.f,
        stage_volume_ = 1.f;
  int play_mode_{};
  RhythmDisplay rhythm_display_{};
  std::map<int, int> offsets_by_pv_;
  bool no_fail_{};
  std::string preferred_menu_;
  std::string menu_language_{"ja"};
  // 菜单草稿与已挂载的目录隔离。确认后旧目录一直可用，直至新库准备就绪。
  bool cpk_source_{}, dlc_enabled_{true}, dlc_edited_{};
  bool submit_settings_{};
  std::string draft_language_;
  int draft_render_percent_ = SceneQuality::kMaxPercent;
  bool draft_dlc_{};
  std::optional<AssetReload> reload_request_;
  bool applying_assets_{}, cancel_reload_{};
  int branch_{};
  bool auto_branch_{};
  // 普通演奏和鉴赏分别记住本次运行选择的替代场景，不改音轨或用户存档。
  std::set<int> alternate_videos_, rhythm_videos_;
  PlaylistSelection Selection(Mode mode, bool playlist = false) const;
  int PracticeLimit() const;
  bool CanChangeVideo() const;
  void ToggleVideo(bool rhythm = false);
  int category_{}, sort_{}, filter_{}, index_{}, first_{}, level_ = 3;
  int kana_group_{};  ///< ROM 的曲名排序页签。0 表示不限读音，1 至 10 依次为 あ 至 わ 行。
  std::bitset<21>
      chart_groups_;   ///< 每次重排时重建，供键盘跳过空组、AET 绘制禁用状态。
  int chart_group_{};  ///< 0 表示不过滤，其余为半星数或当前难度的成绩分组。
  char search_[192]{};
  bool focus_{}, editing_{}, show_cast_{}, show_settings_{}, confirm_exit_{},
      confirm_clear_{}, dismiss_{}, follow_setting_{};

  int selected_setting_{}, setting_steps_[menu_settings::kSettingCount]{};
  bool sort_pending_{}, descending_{}, reveal_ = true;
  bool show_metrics_{}, show_about_{};
  bool tracking_table_{}, dragging_table_{};
  float table_velocity_{};
  Wardrobe outfits_;
  std::unordered_map<int, std::string> choices_;
  // 单曲记录保留旧版逐曲键，全曲 A–C 按可编辑演出位置复用，不复制到每首歌。
  int custom_scope_{};
  std::array<std::string, 3> cast_presets_{};
  std::array<HitSelection, 3> hit_presets_{};
  std::map<int, HitSelection> hits_by_pv_;
  int custom_vp_{};
  std::set<int> owned_modules_, owned_items_;
  std::map<int, int> module_prices_, item_prices_;
  bool prices_loaded_{};
  void LoadCustomPrices();
  int CustomPrice(int id, bool module) const;
  bool PurchaseCustom(int id, bool module, int price);
  std::string ScopedCast(const Song& song) const;
  const HitSelection& ScopedHits(int pv) const;
  void SelectHit(int pv, int category, int id);
  std::unordered_map<int, fs::path> tracks_;
  std::set<int> resolved_track_pvs_;
  // 编辑器借用 outfits，声明顺序保证退出时先清理纹理和后台线程。
  CastEditor cast_editor_;
  std::deque<int> queue_;
  std::map<int, PlaylistSelection> registrations_;
  std::map<int, int> started_charts_;
  std::set<int> favorites_;  ///< 收藏只控制星标和筛选，不改变 MV 连播顺序。
  size_t queue_position_{};
  double duration_{};  ///< 当前曲目的秒数，尚未读取或取时长失败时为零。
  int practice_start_{};  ///< 当前曲目的练习起点，单位为秒。
  std::optional<Request> result_;

  /// 清除搜索与曲目、角色筛选。页面切换可同时重置排序，由调用方定位歌曲后统一 refresh。
  void ClearFilters(bool reset_order = false);
  /// 从当前挂载可见的曲目恢复阵容、音轨与歌单。旧版单曲字段只对应上次游玩的 PV。
  void RestoreSongs(const Preferences& saved);
  /// 只覆盖本次实际解析或显式重置的音轨，保留暂时缺失的 DLC 选择。
  void StoreTracks(Preferences& saved);
  /// 合并可见歌单与未挂载条目，重复保存不应改变顺序。
  void StorePlaylist(Preferences& saved) const;
  /// 重建筛选结果。原曲已被移除时，以 fallback 作为新的光标位置。
  void Refresh(int fallback = 0);
  /// 选中筛选结果中的位置，曲目变化时重置时长和副歌试听计时。
  void Select(int pos);
  /// 沿指定方向循环跳过缺失的谱面，最多检查全部六档一次。
  void ChangeLevel(int step);
  /// 手动试听绕过防抖，再次触发时同时取消尚在解码的片段。
  void TogglePreview();
  /// 切歌或换音轨后延迟发起试听，只允许最后一次选择生效。
  void SchedulePreview();
  /// 使用 ROM 中的秒数范围提交后台任务，完成和失败在 UpdateMenuAudio 中处理。
  void StartPreview();
  /// 同时撤销待提交和已提交的试听。即将让出设备时无需重启主题。
  void StopPreview(bool restore_theme = true);
  /// 宣传剧场或演出接管声音前撤回后台任务并让出菜单设备，保留主题缓存。
  void SuspendMenu();
  /// 仅在请求完整且通过前置检查后让出设备，等待播放器通过 Take() 接管。
  void StageRequest(Request request);
  /// 每个菜单帧只接收已完成的主题与试听，不在换页过程中等待解码。
  void UpdateMenuAudio();
  /// 以原始 FARC 属性名申请短音，静音和回归检查跳过。
  void MenuOperation(std::string_view name);
  /// -1 按页面选曲，0 至 2 为原始主题。切换后由下一帧申请新音乐。
  void SetTheme(int theme);
  /// 打包已确认的挂载选择和当前页面，主会话在结束本帧后消费。
  void RequestAssetReload();
  /// 加载中屏蔽旧菜单的交互和启动入口，只保留取消。
  void DrawAssetReload();
  /// 在歌单末尾加入或移除当前曲目，调整筛选页光标并复位播放进度。
  void ToggleQueue();
  /// 取消最后一项收藏时离开空筛选，保留同一首歌的光标。
  void ToggleFavorite();
  /// 仅在存在已挂载条目时弹出确认，默认选中取消。
  void AskClearQueue();
  /// 左右键切换确认项，已提交确认或取消后屏蔽同帧余下操作。
  void PromptKey(SDL_Keycode key);
  /// 处理清空歌单或退出确认，弹窗在当帧绘制结束后统一关闭。
  void AnswerPrompt(bool accept);
  /// first_song 为歌单插入顺序中的位置，与曲库排序无关。
  void BeginPlaylist(size_t first_song = 0);
  /// 为选曲光标对应的 PV 打开编辑器，clothes 为真时直达服装页。
  void OpenCast(bool clothes = false);
  /// 为选曲缩略图和即将载入的演出解析当前 ROM 可用的阵容，保留原存档。
  std::string PlaybackCast(const Song& item);
  /// 返回曲库或音轨表借用的路径。替代音轨缺失时临时使用原曲，调用者须在切换前自行复制。
  const fs::path& PlaybackTrack(const Song& item) const;
  /// 先让出菜单音频设备，再启动剧场或打开画廊。
  void OpenGallery(Gallery::Page page);
  /// 取走画廊的单次动作。教程借用练习模式，其余操作定位到原曲与原谱面。
  void GallerySelection();
  /// 互换 ROM 和 ImGui 页面。临时搜索与资源回退时保留已保存的菜单偏好。
  void SwitchMenu(bool persist = true);
  /// 菜单应用时更新曲目偏好，演出中则把候选交还给播放器加载。
  void Dialogs(Renderer* renderer = nullptr,
               std::optional<std::string>* live_cast = nullptr,
               LiveCastTools* tools = nullptr);
  /// 只移动设置光标或记录步数，由下一次 SettingsUi 同步渲染器和声音设备。
  void SettingsKey(SDL_Keycode key);
  /// 当帧合并手柄、键盘与滑块改动，将声音和画质同步给运行时。
  void SettingsUi(Renderer& renderer);
  bool ApplyRenderPercent(Renderer* renderer);
  /// 仅在所有弹窗和 ROM 页面均未占用输入时派发曲库快捷键。
  void ImguiKey(SDL_Keycode key);
  /// 绘制备用曲库及其弹窗。ROM 菜单资源失败时可在同一帧转入。
  void DrawImGui(Renderer* renderer);
  /// ImGui 菜单栏与快捷键共用播放、歌单、换装和退出路径。
  void Menu(const char* renderer);
  /// 曲库工具栏的角色索引与编辑器中的代号顺序一致。
  void Toolbar();
  /// 缓存可见行和当前曲目的封面。实时模式只上传已解码条目，滚动期间回收远端纹理。
  void VisibleCovers(int rows);
  /// 绘制分页封面卡片，并把选中项限制在当前视图中。
  void Grid(float width, float height);
  /// 只在表格内容区起步的触摸会滚动，拖动放手时不选曲。
  void ScrollTable(float scale);
  /// 仅访问可见行，保持方向键滚动和表头排序一致。
  void Table(float width, float height);
  /// 显示当前曲目可用的难度、替代音轨、成绩与播放入口。
  void Details();
  /// 验证必需资源并构造播放快照。错误保留在当前页，恢复资源后可再次确认。
  void Launch(Mode mode, bool playlist = false);

 public:
  int offset;
  bool quit{};
  std::string error;
  /// ROM、启动选项和成绩表由播放器持有，须覆盖整个曲库生命周期。
  Library(const Rom& rom, const Options& options, Scores& scores);
  /// 需在渲染设备销毁前于 UI 线程释放菜单资源和后台任务。
  ~Library();

  /// 主线程写盘时还要取得播放器按键映射和渲染设备属性，所以由会话持有保存入口。
  void SetSaveHandler(std::function<bool()> handler) {
    save_options_ = std::move(handler);
  }

  /// 输入映射由桌面会话拥有，ROM 菜单只发起对同一改键窗口的请求。
  void SetAssignmentHandler(std::function<void(bool)> handler) {
    open_assignment_ = std::move(handler);
  }

  bool ControllerVibration() const { return rhythm_display_.vibration; }
  bool TouchVibration() const { return rhythm_display_.touch_vibration; }

  /// 街机控制器只切换输入解释，不改变键盘绑定。
  bool ArcadeController() const { return rhythm_display_.arcade_controller; }

  /// 街机控制器与普通控制器保留各自的毫秒补偿。
  int PlaybackOffset() const {
    return ArcadeController() ? rhythm_display_.arcade_offset : offset;
  }

  /// 由成功结算的本地演奏发放 VP，负数、零和超过显示上限的部分不计入。
  void AddCustomVp(int amount);

  /// 当前会话余额，供结算比较实际到账的 VP。
  int CustomVp() const { return custom_vp_; }

  bool AutoSave() const { return system_.auto_save && !preview_options_; }

  int RenderPercent() const { return system_.quality.percent; }

  bool PreviewingOptions() const { return preview_options_; }

  /// 仅返回一次。旧菜单继续拥有原资源并显示进度，不提前提交偏好。
  std::optional<AssetReload> TakeAssetReload();

  /// 挂载准备期间玩家按 Esc、手柄 B 或点击取消会置位。
  bool AssetReloadCancelled() const { return cancel_reload_; }

  /// 旧库上的取消或失败。空消息表示主动取消，重新打开时从实际挂载取值。
  void RejectAssetReload(std::string message = {});
  /// 在新库提交前恢复原曲、页签和筛选。已不在当前挂载的选择按可用曲目回退。
  void RestoreAssetReload(const AssetReload& request);

  /// 将按键优先交给活动弹窗，避免同一次确认继续触发下层菜单。
  void Key(SDL_Keycode key, bool ctrl);
  /// 停止试听和读图请求，再打开默认取消的退出确认。
  void Close();
  /// 提交本帧菜单并处理弹窗的确认、取消与缩略图上传。
  void Draw(Renderer& renderer);

  /// 原始菜单可用时为真，切换到备用 ImGui 曲库后为假。
  bool RomMode() const { return bool(game_); }

  /// 两种曲库均使用 ROM 载入页。缺图时由播放器保留不透明背景。
  bool DrawLoading(Renderer& renderer, int pv, int background, double elapsed);

  /// 返回导航与回归截图使用的逻辑页面标识。
  std::string_view MenuPage() const;

  /// 离线回归在首次输入前从 0 开始推进累计 60 Hz 帧。正常播放始终使用实时菜单时钟。
  void SetMenuFrame(double frame);

  /// 临时预览期间保留草稿，直到播放器明确接受或放弃。
  bool Casting() const { return show_cast_; }

  /// 截图前需持续绘制，直到可见缩略图全部上传或确定缺图。
  /// decoded 只统计本页成功解码的造型，编辑器关闭后为零。
  bool CastPortraitsReady(size_t* decoded = nullptr) const;

  /// 仅 ROM 自定义页会等待预览模型，ImGui 的角色卡由 CastPortraitsReady 单独检查。
  bool CustomPreviewReady() const {
    return !game_ || game_->CustomPreviewReady();
  }

  /// 仅画布或其试穿、退出弹窗持有输入时返回真。
  bool ShirtEditorActive() const { return game_ && game_->ShirtEditorActive(); }

  /// 同时覆盖 ROM 画廊入口和已打开的画廊子页。
  bool GalleryOpen() const {
    return gallery_.Active() || (game_ && game_->Page() == "gallery");
  }

  /// 宣传片播放期间由画廊负责媒体输入。
  bool GalleryPlaying() const { return gallery_.Playing(); }

  /// 区分宣传片的暂停状态和普通画廊列表。
  bool GalleryPaused() const { return gallery_.Paused(); }

  /// 窗口失焦时暂停正在播放的宣传片。
  void PauseGallery() { gallery_.Pause(); }

  /// 音频设备断开时同时通知菜单和画廊，分别核对各自的设备编号。
  void AudioRemoved(std::uint32_t id) {
    if (menu_audio_)
      menu_audio_->DeviceRemoved(id);
    gallery_.DeviceRemoved(id);
  }

  /// 只在菜单拥有音频输出时重新连接，避免干扰演出或宣传片。
  void AudioAdded() {
    if (menu_audio_ && !gallery_.Active() && !result_)
      menu_audio_->DeviceAdded();
  }

  /// 使用正在播放的 PV 和当前造型建立草稿。失败时保留原阵容并设置 error。
  bool OpenLiveCast(const Song& performing, const std::string& current,
                    bool clothes = false);
  /// 返回本帧产生的候选串。空串表示恢复默认，空 optional 表示无候选。
  /// 返回候选时若 Casting() 仍为真，播放器只执行临时预览。
  std::optional<std::string> EditLiveCast(LiveCastTools* tools = nullptr);
  /// 确认或放弃舞台预览时结束编辑。若要返回草稿继续修改，不调用此入口。
  void EndLivePreview();
  /// 模型与镜头均已切换成功后，才把指定 PV 的阵容写入内存偏好。
  void CommitLiveCast(int pv, const std::string& cast);
  /// 取走一次播放请求，交给播放器启动异步加载。取走前的取消由曲库处理，之后交由播放器处理。
  std::optional<Request> Take();
  /// 同步当前选择到共享偏好对象。调用方决定是否允许写盘并负责原子保存。
  void StorePreferences();
  /// 取消加载或返回选曲时清除残留请求，恢复菜单的音频状态。
  void ResumeMenu();
  /// 歌单中每首歌的分支独立，传空值可保留选曲页的固定分支。
  void ApplyPlayback(bool style_toon, std::optional<int> selected_branch,
                     int input_offset);
  /// 读取指定 PV 的单曲校准毫秒。未单独调整过的曲目返回 0。
  int SongOffset(int pv) const;
  /// 同步演奏中的单曲校准与全局同押辅助，不依据当前选曲光标推断 PV。
  void ApplyRhythm(int pv, int song_offset, bool assist);
  /// 生成下一首歌单播放请求，播放到末尾时保留歌单并返回菜单。
  void Next();

 private:
  // 每个曲库独占时间源，切到 ImGui 再返回仍可沿用同一条测试时间线。
  double menu_animation_frame_ = -1;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_LIBRARY_H_
