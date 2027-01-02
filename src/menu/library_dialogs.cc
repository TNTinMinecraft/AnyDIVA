#include <algorithm>
#include <utility>

#include <SDL3/SDL_version.h>

#include "menu/library.h"
#include "menu/library_catalog.h"

namespace anydiva {
// 结束编辑后截图无需再等待隐藏页面，也不应统计之前的图片。
bool Library::CastPortraitsReady(size_t* decoded) const {
  if (show_cast_)
    return cast_editor_.PortraitsReady(decoded);
  if (decoded)
    *decoded = 0;
  return true;
}

// 使用实际演出曲目创建草稿，目录或造型读取失败时保持原阵容与菜单状态。
bool Library::OpenLiveCast(const Song& performing, const std::string& current,
                           bool clothes) {
  if (performing.MusicOnly()) {
    error = "该曲没有可替换的 3D 角色";
    return false;
  }
  try {
    cast_editor_.Open(performing, current, clothes);
    dismiss_ = false;
    show_cast_ = true;
    error.clear();
    return true;
  } catch (const std::exception& e) {
    error = e.what();
    return false;
  }
}

// 只有成功打开选曲页的编辑器后才停止副歌试听。
void Library::OpenCast(bool clothes) {
  if (!song_)
    return;
  if (OpenLiveCast(*song_, ScopedCast(*song_), clothes))
    StopPreview();
}

// 把临时预览或待应用的候选交还播放器，场景加载结束前不更新保存项。
std::optional<std::string> Library::EditLiveCast(LiveCastTools* tools) {
  std::optional<std::string> candidate;
  Dialogs(nullptr, &candidate, tools);
  return candidate;
}

// 从舞台预览直接确认或放弃时不再绘制弹窗，必须在这里撤销可见页请求。
void Library::EndLivePreview() {
  show_cast_ = dismiss_ = false;
  cast_editor_.CancelPortraits();
}

void Library::AskClearQueue() {
  if (queue_.empty())
    return;
  exit_yes_ = dismiss_ = false;
  confirm_clear_ = true;
}

void Library::PromptKey(SDL_Keycode key) {
  if (dismiss_)
    return;
  if (key == SDLK_Y)
    AnswerPrompt(true);
  else if (key == SDLK_ESCAPE || key == SDLK_N)
    AnswerPrompt(false);
  // 原始退出确认的“是 / 否”纵向排列。保留左右和 Tab，兼容键盘和手柄原有按键。
  else if (confirm_exit_ && game_ && (key == SDLK_UP || key == SDLK_DOWN))
    exit_yes_ = !exit_yes_;
  else if (key == SDLK_LEFT || key == SDLK_RIGHT || key == SDLK_TAB)
    exit_yes_ = !exit_yes_;
  else if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE)
    AnswerPrompt(exit_yes_);
}

void Library::AnswerPrompt(bool accept) {
  MenuOperation(accept ? "se_ft_sys_enter_01" : "se_ft_sys_cansel_01");
  if (accept && confirm_exit_)
    quit = true;
  if (accept && confirm_clear_) {
    queue_.clear();
    registrations_.clear();
    queue_position_ = 0;
    if (category_ == catalog::kPlaylist) {
      category_ = catalog::kAll;
      Refresh();
    }
  }
  dismiss_ = true;
}

// 退出确认有独立的弹窗生命周期，先撤回后台读图并关闭原有界面。
void Library::Close() {
  if (reload_request_ || applying_assets_)
    cancel_reload_ = true;
  draft_language_.clear();
  submit_settings_ = false;
  if (game_ && game_->ConfirmDraftExit())
    return;
  if (game_)
    game_->CancelOptionPreview();
  // SDL_EVENT_QUIT 也可能在确认播放与下一次 Take() 之间到达，此时不能在退出弹窗背后启动演出。
  if (result_)
    ResumeMenu();
  cast_editor_.CancelPortraits();
  StopPreview(false);
  if (menu_audio_)
    menu_audio_->Stop();
  menu_theme_ = -1;
  on_selector_ = false;
  if (gallery_.Active()) {
    gallery_.Close();
    ResumeMenu();
  }
  show_settings_ = show_cast_ = show_about_ = confirm_clear_ = dismiss_ =
      exit_yes_ = false;
  confirm_exit_ = true;
}

// 统一管理 ImGui 弹窗的开关。预览只隐藏窗口，返回时继续原草稿。
void Library::Dialogs(Renderer* renderer, std::optional<std::string>* live_cast,
                      LiveCastTools* tools) {
  const bool editing_cast = show_cast_;
  const char* title = confirm_exit_    ? "退出 AnyDIVA"
                      : confirm_clear_ ? "清空播放列表"
                      : show_cast_     ? "演出阵容"
                      : show_settings_ ? "设置与键位"
                      : show_about_    ? "关于 AnyDIVA"
                                       : nullptr;
  if (!title)
    return;
  if (!ImGui::IsPopupOpen(title))
    ImGui::OpenPopup(title);
  auto display_size = ImGui::GetIO().DisplaySize;
  const float scale = std::max(1.f, opts_.touch_scale);
  float width = show_cast_       ? 1140.f
                : confirm_exit_  ? 330.f
                : show_about_    ? 390.f
                : show_settings_ ? 575.f
                                 : 535.f;
  float height = show_cast_ ? std::min(680.f * scale, display_size.y - 24) : 0;
  if (show_cast_ || show_settings_)
    ImGui::SetNextWindowPos({display_size.x / 2, display_size.y / 2},
                            ImGuiCond_Always, {.5f, .5f});
  ImGui::SetNextWindowSize(
      {std::min(width * scale, display_size.x - 24), height}, ImGuiCond_Always);
  ImGui::SetNextWindowSizeConstraints(
      {0, 0}, {display_size.x - 16, display_size.y - 16});
  bool open = true;
  auto flags = show_cast_
                   ? ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize
                   : ImGuiWindowFlags_AlwaysAutoResize;
  if (ImGui::BeginPopupModal(title, &open, flags)) {
    if (confirm_exit_ || confirm_clear_) {
      if (confirm_clear_) {
        ImGui::Text("从播放列表移除当前曲库中的 %d 首歌曲？",
                    int(queue_.size()));
        ImGui::TextDisabled("未挂载的曲目和已保存的阵容不受影响。");
      } else
        ImGui::TextUnformatted("确认退出 AnyDIVA？");
      ImGui::Separator();
      const ImVec2 button{125 * scale, 0};
      if (ImGui::Button(exit_yes_ ? "取消 (N)" : "[ 取消 ]  (N)", button))
        AnswerPrompt(false);
      ImGui::SameLine();
      const char* action = confirm_clear_
                               ? (exit_yes_ ? "[ 清空 ]  (Y)" : "清空 (Y)")
                               : (exit_yes_ ? "[ 退出 ]  (Y)" : "退出 (Y)");
      if (ImGui::Button(action, button))
        AnswerPrompt(true);
      if (!opts_.touch_scale)
        ImGui::TextDisabled("← → 选择   Enter 确认   Esc 取消");
    } else if (show_settings_ && renderer) {
      SettingsUi(*renderer);
    } else if (show_cast_) {
      if (auto change = cast_editor_.Draw(open, dismiss_, tools)) {
        if (live_cast)
          *live_cast = std::move(change->selection);
        else if (!change->temporary)
          CommitLiveCast(change->pv, change->selection);
        if (change->temporary)
          ImGui::CloseCurrentPopup();
        else
          show_cast_ = false;
      }
    } else if (show_about_) {
      ImGui::TextUnformatted("AnyDIVA");
      ImGui::Text("Dear ImGui %s", ImGui::GetVersion());
      ImGui::Text("SDL %d.%d.%d  /  bgfx", SDL_MAJOR_VERSION, SDL_MINOR_VERSION,
                  SDL_MICRO_VERSION);
      ImGui::Separator();
      auto path = rom_.root.u8string();
      ImGui::TextWrapped("%s", reinterpret_cast<const char*>(path.c_str()));
      if (ImGui::Button("关闭", {100 * scale, 0}))
        show_about_ = false;
    }
    if (dismiss_ || (!confirm_exit_ && !confirm_clear_ && !show_settings_ &&
                     !show_cast_ && !show_about_)) {
      ImGui::CloseCurrentPopup();
      open = false;
    }
    ImGui::EndPopup();
  }
  if (!open || dismiss_)
    confirm_exit_ = confirm_clear_ = show_settings_ = show_cast_ = show_about_ =
        dismiss_ = false;
  if (editing_cast && !show_cast_)
    cast_editor_.CancelPortraits();
  if (!show_settings_) {
    // 弹窗被其他流程关闭时，丢弃尚未消费的方向键，让新窗口按所在页面定位。
    draft_language_.clear();
    submit_settings_ = false;
    follow_setting_ = false;
    std::fill_n(setting_steps_, menu_settings::kSettingCount, 0);
  }
}
}  // namespace anydiva
