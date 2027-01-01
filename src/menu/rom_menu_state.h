#ifndef ANYDIVA_SRC_MENU_ROM_MENU_STATE_H_
#define ANYDIVA_SRC_MENU_ROM_MENU_STATE_H_

#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "actors/costume.h"
#include "media/hit_selection.h"
#include "menu/custom_preview.h"
#include "menu/menu_locale.h"
#include "menu/option_menu.h"
#include "menu/option_text.h"
#include "menu/rom_menu.h"
#include "menu/rom_menu_art.h"
#include "menu/shirt_editor.h"
#include "menu/timing_adjust.h"
#include "pipeline/pipeline.h"
#include "player/player.h"

namespace anydiva {

// 页面共用一个状态对象，只有 UI 线程可读写。所有访问 Library 私有状态的路径
// 都由 RomMenu 的嵌套类型持有，AET 采样和缓存无需了解曲库。
class RomMenu::State {
 public:
  State(Library& library, bool select, std::string_view code);

 private:
  friend class RomMenu;
  friend struct player::MenuProbe;
  using AnimationBook = rom_menu_internal::AnimationBook;
  using LayoutAnchor = rom_menu_internal::LayoutAnchor;
  using MenuOverlay = rom_menu_internal::MenuOverlay;

  // 与 RomMenu::Page 的稳定字符串一一对应。
  enum class Page {
    kTitle,
    kMain,
    kSongs,
    kStart,
    kPlaylist,
    kGalleryTop,
    kContent,
    kOptions,
    kTheater,
    kCustom
  };

  // 菜单时钟、按语言装载资源和每帧的输入、更新、提交编排。
  double Now() const;
  bool UseStaticLayout() const;
  void ApplyLanguage();
  AnimationBook& GetBook(const std::string& stem);
  void ShowHint(std::string text);
  void Compose(const PipelineSettings& quality, int msaa);

  // 设备借用仅在桌面会话中有效。无窗口回归共用相同的选项状态机与图层。
  Renderer* renderer_ = nullptr;
  OptionMenu options_;
  OptionText option_text_;
  bool refresh_options_{};
  void OpenOptions();
  void OptionKey(SDL_Keycode key);
  void OptionEffect(OptionMenu::Action action);
  bool ApplyOptions(const OptionValues& values);
  bool OptionPointer(float x, float y, float wheel, bool left);
  void OpenExtendedOptions();
  void ExtendedKey(SDL_Keycode key);
  bool ExtendedPointer(float x, float y, float wheel, bool left);
  std::string ExtendedValue(int row) const;
  void DrawOptions(MenuOverlay& ui, float elapsed);
  void DrawExtendedOptions(AnimationBook& book, MenuOverlay& ui, float elapsed);
  void DrawOptionDialog(AnimationBook& book, MenuOverlay& ui);
  std::array<LayoutAnchor, 6> option_boxes_{};
  std::array<LayoutAnchor, 6> option_values_{};
  std::array<LayoutAnchor, 2> option_answers_{};
  bool option_assets_ = true;
  // The original options archive also hosts the extended settings page. Keep
  // this state in RomMenu so opening it never falls back to an ImGui modal.
  bool extended_options_{};
  int extended_row_{};
  Page extended_origin_ = Page::kOptions;
  PipelineSettings extended_quality_{};
  int extended_msaa_{};
  struct ExtendedSnapshot {
    PipelineSettings quality;
    int msaa{};
    bool toon{};
    int play_mode{};
    int branch{};
    bool auto_branch{};
    bool lyrics{};
    bool hit_sounds{};
    int offset{};
    int theme{};
    bool auto_preview{};
    float bgm_volume{}, se_volume{}, button_volume{}, stage_volume{};
    std::string language;
    bool dlc{};
  };
  std::optional<ExtendedSnapshot> extended_snapshot_;

  // 导航与命令。鼠标命中和键盘都从这里改变歌曲、焦点、播放模式和歌单。
  void GoToPage(Page target);
  void SelectMainItem(int target);
  int FavoriteTab() const;
  void SyncChartTab();
  int ChartKey(int tab) const;
  bool IsTabEmpty(int tab) const;
  void SetFilter(int tab);
  void StepFilter(int step);
  void StartRegistration();
  void RegisterSong();
  void MoveQueueItem(int direction);
  void SelectSong(int n, int direction = 0);
  void Accept();
  void Press();
  enum class Setting {
    kMode,
    kNoFail,
    kModifier,
    kVocal,
    kSuccess,
    kVideo,
    kPracticeStart,
    kDifficulty
  };
  using VocalList = std::vector<std::pair<std::filesystem::path, std::string>>;
  const VocalList& VocalTracks();
  std::string SelectVocal(int direction);
  Mode StartMode() const;
  Setting SettingAt(int row) const;
  bool SettingEnabled(Setting item);
  void MoveSettingFocus(int step);
  void ChangeSetting(int id, int step);
  void HandleKey(SDL_Keycode key);
  enum class CastHit { kNone, kActor, kWardrobe };
  CastHit HitCastCard(const Song& song, float x, float y);
  bool HandlePointer(float x, float y, float wheel, bool left, bool right);

  // 自定义页保留独立的浏览位置。只有明确确认更换才改写曲库里的每曲偏好。
  enum class CustomSection { kModule, kHair, kItem, kShirt, kSound, kSettings };
  enum class CustomStep {
    kHome,
    kList,
    kConfirm,
    kPreview,
    kSound,
    kControls,
    kShirtEditor
  };
  enum class CustomFilter { kAll, kHave, kMissing };

  // 操作设定共八行，可见七行。判定调整先写草稿，只有确认后才写回曲库。
  struct ControlState {
    int focus{}, first{}, offset{};
    bool adjusting{};
    bool arcade{};
    bool song{};
    int song_offset{};
    double changed{};
    bool measuring{};
    double last_update{};
    menu_settings::TimingAdjust timing;
  } controls_;

  void OpenCustomControls();
  void CustomControlsKey(SDL_Keycode key);
  void AdjustTimingKey(SDL_Keycode key);
  void AdvanceTiming(double now, bool confirm);
  void DrawTiming(MenuOverlay& ui, double time);
  void DrawCustomControls(AnimationBook& book, MenuOverlay& ui, double time);

  // 原始 Arcade 设定页包含四种按键音。候选只在 Enter 后改写选择，Esc 放弃试听。
  struct SoundState {
    std::array<std::vector<HitOption>, 4> choices;
    int category{}, index{}, direction{};
    bool browsing{};
    double changed{}, opened{};
  } sound_;

  void OpenHitSettings();
  void HitKey(SDL_Keycode key);
  void StopHitPreview();
  void PreviewHit();
  void MoveHit(int index, int direction);
  void DrawHitSettings(AnimationBook& book, MenuOverlay& ui, double time);
  void DrawHitCandidates(AnimationBook& book, MenuOverlay& ui, double time);
  std::string_view HitLabel(int category, const HitOption& sound) const;

  struct CustomItem {
    std::string name;
    std::string
        outfit;  // 模型和 T 恤直接用衣橱键，发饰通过 id 在当前模型上应用。
    int id = -1;
    int module = -1;
    bool equipped{};
    int price = -1;  // 可购买的正数报价。负值不出售，0 为已持有或免费。
    bool random_hair{};
  };

  // 原始演出位用于读写换装，歌者和参演者分开编号，同一人的多套衣装共用一个号码。
  struct CustomRole {
    enum class Costume { kSingle, kMain, kSub };
    int number{};
    bool guest{};
    Costume costume = Costume::kSingle;
  };

  struct CustomState {
    Page origin = Page::kMain;
    CustomStep step = CustomStep::kHome;
    CustomSection section = CustomSection::kModule;
    CustomFilter filter = CustomFilter::kAll;
    int part{}, group{}, cursor{}, direction{}, answer{};
    int turn{}, zoom{};  ///< 试穿相机。每档 15 度和 25% 放大，仅在预览时使用。
    double opened{}, moved{}, applied = -1;
    std::vector<std::string> edits, looks, recommended;
    std::vector<int> slots;
    std::vector<CustomRole> roles;
    std::vector<CustomItem> items;
    std::array<std::string, 6> labels;
    std::string candidate, preview;
    std::set<std::string> missing_images;
    bool refresh_editor{}, has_shirts{};
  } custom_;

  // 每个演出位置持有自己的模型和异步请求。绘制顺序变化不交换服装所有权。
  std::array<CustomPreview, 6> custom_previews_;
  // 一轮事件可能离页后立即重开。清理标记跟随模型，不能被新页面覆盖。
  bool clear_custom_previews_{};
  bool custom_models_ready_{};
  std::array<ImTextureID, 6> RenderCustomModels(double time, int turn);
  ShirtEditor shirt_editor_;
  bool clear_shirt_editor_{};
  void OpenShirtEditor();
  void CloseShirtEditor();
  void DrawShirtSlots(AnimationBook& book, MenuOverlay& ui, float elapsed,
                      float age);
  bool CanPurchase() const;
  int ConfirmationRows() const;
  void PurchaseCurrent();
  void SwitchCustomScope();
  void DrawCustomVp(AnimationBook& book, std::string_view layer, int value,
                    float elapsed);
  void OpenCustom();
  void ReadCustomLook(CustomState& state);
  void ReadCustomRoles(CustomState& state) const;
  void ResumeCustomEditor();
  void CustomKey(SDL_Keycode key);
  void CustomGo(CustomStep step);
  void CustomFocus(int row);
  static int CharacterGroup(std::string_view key);
  void CustomCursor(int index, int direction);
  int CustomGroups() const;
  CostumeSlot CustomSlot() const;
  void RefreshCustomList(bool follow_current);
  void AppendShirtSlots(std::string_view key, std::string_view selected);
  void RefreshCustomLabels();
  void PrepareCustomChoice(bool reset);
  void ApplyCustomChoice();
  void DrawCustom(MenuOverlay& ui, float elapsed, double time);
  int DrawCustomActor(AnimationBook& book, MenuOverlay& ui, double time);
  void DrawCustomRole(AnimationBook& book, MenuOverlay& ui,
                      const CustomRole& role, LayoutAnchor origin, float age);
  void DrawCustomList(AnimationBook& book, MenuOverlay& ui, float elapsed,
                      float age);
  void DrawCustomRows(AnimationBook& book, MenuOverlay& ui, float elapsed);
  void DrawCustomInfo(AnimationBook& book, MenuOverlay& ui, float elapsed);
  void DrawCustomConfirm(AnimationBook& book, MenuOverlay& ui, float elapsed);
  void DrawCustomFooter(AnimationBook& book, MenuOverlay& ui, float elapsed);
  const SceneImage* CustomImage(const std::string& stem, std::string_view tile);
  const SceneImage* ModuleImage(const std::string& look);

  // 标题、主菜单及与选曲页共用的帮助栏和背景。
  void DrawKeyHelp(AnimationBook& book, MenuOverlay& ui, float elapsed,
                   float closing = -1);
  void DrawBackground();
  void DrawAuxiliaryPanel(const PipelineSettings& quality, int msaa);
  void DrawMainArtwork(AnimationBook& book, float elapsed, float focus_age,
                       bool moving);
  void DrawMusicCredit(AnimationBook& main, float elapsed);
  void DrawFront(MenuOverlay& ui, float page_frame, float age, float confirmed);
  bool DrawExitPrompt(const MenuOverlay& ui, double time);

  // 选曲和开始设置同时存在。设置窗口关闭时继续播放底层曲目过场。
  const char* HeaderPanel() const;
  void UpdateSelection(AnimationBook& book, const Song& song, double time,
                       bool window_visible);
  void DrawCover(AnimationBook& book, const Song& song, float age,
                 bool background, bool outgoing);
  void DrawNumber(AnimationBook& book, LayoutAnchor p, int value, int digits,
                  float pitch, bool index = false);
  bool DrawSongRow(AnimationBook& book, MenuOverlay& ui, LayoutAnchor p,
                   const Song& song, bool focus, float focus_age,
                   const LayoutAnchor& window);
  void DrawHeader(AnimationBook& book, MenuOverlay& ui, float page_frame,
                  float closing);
  void DrawSongInfo(AnimationBook& book, MenuOverlay& ui, const Song& song,
                    float tabs, bool moving);
  void DrawStartSettings(AnimationBook& book, MenuOverlay& ui, float page_frame,
                         float confirmed, float slide, bool closing,
                         double time);
  int DrawDifficultyTabs(AnimationBook& book, const MenuOverlay& ui,
                         const Song& song, float frame);
  std::pair<std::string, float> ListLayout(AnimationBook& book, float elapsed,
                                           float age, float closing) const;
  void DrawScrollInfo(AnimationBook& book, int n, float elapsed, float closing);
  void DrawSongSelector(MenuOverlay& ui, float page_frame, float age,
                        float confirmed, double time);
  void AdvanceSelector(double time, bool dialog);

  // 拥有关系决定顺序。Library 提供时间和设置，画布比借用它的图集活得久。
  Library& library_;
  MenuLocale locale_;
  std::string_view pending_language_;
  rom_menu_internal::MenuCanvas canvas_;
  std::map<std::string, AnimationBook> books_;
  // 语言切换时先清掉缓存的主题图集指针，再释放旧图集。
  std::array<AnimationBook*, 3> credit_books_{};

  Page page_;
  int main_item_{};
  int previous_main_item_{};
  int artwork_index_{};
  int outgoing_artwork_{};
  int filter_tab_{};
  int scroll_direction_{};
  int gallery_section_{};
  int film_index_{};
  int queue_index_{};
  float artwork_start_frame_{};
  int& play_mode_;
  bool switch_menu_{};
  bool follow_queue_{};
  float wheel_remainder_{};

  // 单调时钟秒，负值表示尚未启动。各图层在绘制时换算到 60 Hz 帧。
  double page_opened_ = UseStaticLayout() ? 0 : Now();
  double selection_moved_ = page_opened_;
  double background_opened_ = page_opened_;
  double confirmation_started_ = -1;
  double selector_opened_ = page_opened_;
  double selector_closing_ = -1;
  double window_closing_ = -1;
  double row_changed_ = page_opened_;
  double cover_due_ = page_opened_;
  double cover_changed_ = page_opened_;
  // 连续浏览只延长停留时间，滚动条不会随每一首歌从透明重新入场。
  double scroll_entered_ = -1;
  double scroll_moved_ = -1;
  int shown_level_ = -1;
  double level_changed_ = page_opened_;
  float window_alpha_{};
  int setting_focus_{};  // 0 为开始按钮，1 到 3 为设置行。
  // 窗口关闭再打开时重新检查文件，避免逐帧扫描可选音轨及反复解码脚本。
  VocalList vocal_tracks_;
  const Chart* success_chart_{};  // 借用曲库内不可变的谱面。
  bool has_success_{};
  bool has_video_{};
  bool registering_{};  // 歌单登记不改变播放模式，返回歌单而非主菜单。
  PlaylistSelection registration_;
  double focus_changed_ = page_opened_;

  double exit_opened_ = -1;
  double exit_closing_ = -1;
  bool native_exit_{};
  const Song* focused_song_{};   // 逻辑选项立刻生效，封面可稍后交接。
  const Song* shown_song_{};     // 当前大封面和背景。
  const Song* previous_song_{};  // 退场中的上一套图。
  std::string notice_;
  double notice_until_{};

  std::map<int, sprites::Atlas> song_art_;
  sprites::Atlas thumbnails_;
  int portrait_pv_ = -1;
  std::string portrait_cast_;
  std::vector<int> portraits_;

  // 关闭退出询问后按预设 3 从循环起点恢复亮态，不能重新播放入场。
  double main_loop_resumed_ = -1;
  float ConfirmationFrames();
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_MENU_ROM_MENU_STATE_H_
