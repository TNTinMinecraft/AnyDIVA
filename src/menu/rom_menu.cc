#include "menu/rom_menu.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <imgui.h>

#include "menu/library.h"
#include "menu/menu_language.h"
#include "menu/rom_menu_state.h"
#include "pipeline/pipeline.h"

namespace anydiva {
namespace {

// 使用单调秒计时，系统时区和时间调整不改变菜单动画进度。
double MenuSeconds() {
  using Clock = std::chrono::steady_clock;
  static const auto kStart = Clock::now();
  return std::chrono::duration<double>(Clock::now() - kStart).count();
}
}  // namespace

RomMenu::State::State(Library& library, bool select, std::string_view code)
    : library_(library),
      locale_(library.rom_, code),
      page_(select ? Page::kSongs : Page::kTitle),
      play_mode_(library.play_mode_) {
  // 选曲、开始设置和系统选项共用 str_array.bin，与菜单语言一同装载。
  option_text_.Load(library_.rom_.root, locale_.Language());
}

// 屏幕回归可显式提供亚帧时刻，静态导航测试仍跳到已稳定的布局。
double RomMenu::State::Now() const {
  return library_.menu_animation_frame_ < 0
             ? MenuSeconds()
             : library_.menu_animation_frame_ / 60.;
}

bool RomMenu::State::UseStaticLayout() const {
  return library_.opts_.check && library_.menu_animation_frame_ < 0;
}

// 在 MenuCanvas::BeginFrame() 解除上一帧的所有借用后清空旧图集。GPU 以递增 revision 为键，
// 保持编号和渲染目标连续，旧纹理由 Renderer::Aet 的两帧淘汰逻辑回收。
void RomMenu::State::ApplyLanguage() {
  if (pending_language_.empty())
    return;
  MenuLocale next(library_.rom_, std::exchange(pending_language_, {}));
  if (next.Root() == locale_.Root() && next.Language() == locale_.Language())
    return;
  canvas_.ClearImages();
  credit_books_.fill(nullptr);
  books_.clear();
  song_art_.clear();
  thumbnails_.clear();
  vocal_tracks_.clear();
  locale_ = std::move(next);
  option_text_.Load(library_.rom_.root, locale_.Language());
  // 语言表借用的字符串不会跨帧保存。重建装备标签时保留选中编号和未确认的试穿。
  if (page_ == Page::kCustom) {
    RefreshCustomLabels();
    if (!custom_.items.empty()) {
      const int cursor = custom_.cursor;
      RefreshCustomList(false);
      if (cursor < int(custom_.items.size()))
        custom_.cursor = cursor;
    }
  }
}

// 已打开的页面无需再次访问文件系统，切换语言时在下一帧统一失效。
rom_menu_internal::AnimationBook& RomMenu::State::GetBook(
    const std::string& stem) {
  if (auto i = books_.find(stem); i != books_.end())
    return i->second;
  return locale_.OpenPair(stem, [&](const Rom& source) -> AnimationBook& {
    return books_.try_emplace(stem, canvas_, stem, source).first->second;
  });
}

// 提示使用与页面相同的单调时钟，自动采样不需要等待墙钟。
void RomMenu::State::ShowHint(std::string text) {
  notice_ = std::move(text);
  notice_until_ = Now() + 2.5;
}

// 输入、AET 和文字布局在同一 ImGui 帧完成。提交到 bgfx 前保留图块和借用命令。
void RomMenu::State::Compose(const PipelineSettings& quality, int msaa) {
  canvas_.BeginFrame();
  // 鼠标动作可能发生在预览命令发出以后。上一帧提交完毕再释放其借用纹理。
  if (std::exchange(clear_custom_previews_, false)) {
    for (auto& model : custom_previews_)
      model.Clear();
    custom_models_ready_ = false;
  }
  for (auto& model : custom_previews_)
    model.CollectCancelled();
  if (std::exchange(clear_shirt_editor_, false))
    shirt_editor_.Clear();
  if (page_ == Page::kCustom)
    ResumeCustomEditor();
  ApplyLanguage();
  MenuOverlay ui;
  if (renderer_ && (page_ == Page::kSongs || page_ == Page::kStart ||
                    page_ == Page::kCustom))
    ui.font = canvas_.Font(library_.rom_, locale_.Language());
  // 菜单标记以 60 Hz 帧为单位，亮态动作结束时只确认一次。
  bool dialog = library_.show_cast_ || library_.show_settings_ ||
                library_.show_about_ || library_.confirm_exit_ ||
                library_.confirm_clear_;
  if (dialog)
    confirmation_started_ = -1;
  bool pending = confirmation_started_ >= 0;
  if (!dialog && !ImGui::GetIO().WantCaptureMouse) {
    bool left = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    bool handled =
        HandlePointer(ui.mouse_x, ui.mouse_y, ImGui::GetIO().MouseWheel, left,
                      ImGui::IsMouseClicked(ImGuiMouseButton_Right));
    ui.clicked = !pending && !handled && left;
  }
  AdvanceSelector(Now(), dialog);
  double time = Now();
  if (confirmation_started_ >= 0 &&
      (time - confirmation_started_) * 60 + 1e-6 >= ConfirmationFrames()) {
    confirmation_started_ = -1;
    Accept();
    time = Now();
  }
  float page_frame =
      UseStaticLayout() ? 150.f : float((time - page_opened_) * 60);
  float age = UseStaticLayout() ? 150.f : float((time - selection_moved_) * 60);
  float confirmed = confirmation_started_ < 0
                        ? -1.f
                        : float((time - confirmation_started_) * 60);
  if (page_ == Page::kTitle || page_ == Page::kMain)
    DrawFront(ui, page_frame, age, confirmed);
  else if (page_ == Page::kSongs || page_ == Page::kStart)
    DrawSongSelector(ui, page_frame, age, confirmed, time);
  else if (page_ == Page::kCustom)
    DrawCustom(ui, page_frame, time);
  else if (page_ == Page::kOptions)
    DrawOptions(ui, page_frame);
  else
    DrawAuxiliaryPanel(quality, msaa);
  native_exit_ = DrawExitPrompt(ui, time);
  if (!notice_.empty() && time < notice_until_)
    ui.Label(notice_, 960, 1000, 30, 1650, IM_COL32(18, 30, 61, 255));
  if (!library_.error.empty()) {
    auto size = ImGui::GetIO().DisplaySize;
    auto* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled({size.x * .16f, size.y * .42f},
                        {size.x * .84f, size.y * .62f},
                        IM_COL32(12, 15, 24, 235), 12);
    draw->AddText({size.x * .19f, size.y * .47f}, IM_COL32(255, 190, 160, 255),
                  library_.error.c_str());
    draw->AddText({size.x * .19f, size.y * .56f}, IM_COL32(220, 225, 235, 255),
                  "按 Esc 返回或修正资源后重试");
  }
}

RomMenu::RomMenu(Library& library, bool select) : RomMenu(library, select, {}) {
}

RomMenu::RomMenu(Library& library, bool select, std::string_view code)
    : state_(std::make_unique<State>(library, select, code)) {
}

// F7 和 Ctrl+F 会销毁 ROM 菜单。在逐项析构前先通知所有后台请求停止。
RomMenu::~RomMenu() {
  for (auto& model : state_->custom_previews_)
    model.Clear();
  if (state_->page_ == State::Page::kCustom &&
      state_->custom_.step == State::CustomStep::kSound)
    state_->StopHitPreview();
}

void RomMenu::SetLanguage(std::string_view code) {
  // 只保存规范语言代码。上一帧仍可能借用旧图集，换包延后到下一帧。
  auto selected = MenuLanguageCode(code);
  state_->pending_language_ = selected.empty() ? "ja" : selected;
}

std::string_view RomMenu::Language() const {
  return state_->locale_.Language();
}

void RomMenu::Key(SDL_Keycode key) {
  state_->HandleKey(key);
}

void RomMenu::OpenOptions() {
  state_->OpenExtendedOptions();
}

bool RomMenu::Pointer(float x, float y, float wheel, bool left, bool right) {
  return state_->HandlePointer(x, y, wheel, left, right);
}

RomMenuFrame RomMenu::Compose(const PipelineSettings& quality, int msaa) {
  state_->extended_quality_ = quality;
  state_->extended_msaa_ = msaa;
  state_->Compose(quality, msaa);
  return {state_->canvas_.Commands(),
          std::exchange(state_->switch_menu_, false)};
}

bool RomMenu::Draw(Renderer& renderer) {
  state_->renderer_ = &renderer;
  const auto frame =
      Compose(renderer.Graphics().Settings(), renderer.CurrentMsaa());
  // 只有提交结束后 Library 才能切换菜单，销毁当前状态与其借出的图块。
  state_->canvas_.Submit(renderer, state_->library_.opts_.cpu_aet);
  return frame.switch_menu;
}

bool RomMenu::DrawsExitPrompt() const {
  return state_->native_exit_;
}

std::string_view RomMenu::Page() const {
  static constexpr std::string_view kPageNames[]{
      "title",   "main",    "songs",   "start",   "playlist",
      "gallery", "content", "options", "theater", "custom"};
  return kPageNames[static_cast<std::size_t>(state_->page_)];
}

bool RomMenu::CustomPreviewReady() const {
  if (ShirtEditorActive())
    return state_->shirt_editor_.PreviewReady();
  return state_->page_ != State::Page::kCustom ||
         state_->custom_.step == State::CustomStep::kSound ||
         state_->custom_.step == State::CustomStep::kControls ||
         state_->custom_models_ready_;
}

bool RomMenu::ShirtEditorActive() const {
  return state_->page_ == State::Page::kCustom &&
         state_->custom_.step == State::CustomStep::kShirtEditor;
}

bool RomMenu::ConfirmDraftExit() {
  return ShirtEditorActive() && state_->shirt_editor_.RequestExit();
}

void RomMenu::Selection(bool start) {
  if (start)
    state_->GoToPage(State::Page::kSongs);
}

void RomMenu::CapturePage(AssetReload& request) const {
  request.rom_options = state_->page_ == State::Page::kOptions;
  request.tab = state_->filter_tab_;
  request.registering = state_->registering_;
  request.option_row = state_->options_.Row();
  request.start_row = state_->setting_focus_;
}

void RomMenu::RestorePage(const AssetReload& request, bool selected) {
  if (request.rom_options) {
    // 新菜单首帧前尚未借用渲染器。先恢复位置，下一帧再查询实际设备与画质。
    state_->main_item_ = 5;
    state_->GoToPage(State::Page::kOptions);
    state_->options_.Focus(request.option_row, state_->Now());
    state_->refresh_options_ = true;
    return;
  }
  state_->GoToPage(State::Page::kSongs);
  const auto& library = state_->library_;
  if (library.category_ || library.filter_ || library.kana_group_ ||
      library.chart_group_)
    state_->filter_tab_ = request.tab;
  state_->SyncChartTab();
  state_->registering_ = request.registering;
  if (request.page == "start" && selected) {
    state_->GoToPage(State::Page::kStart);
    if (!request.start_row ||
        state_->SettingEnabled(state_->SettingAt(request.start_row)))
      state_->setting_focus_ = request.start_row;
  }
}

}  // namespace anydiva
