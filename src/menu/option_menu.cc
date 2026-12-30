#include "menu/option_menu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

namespace anydiva {
namespace {
constexpr double kConfirmSeconds = 15;
// 原版 6C75B0、6C7A10、6C7E60 的按钮顺序。按可见行索引布局，不按素材编号补齐空位。
constexpr int kLayerIds[][5] = {
    {17, 1, 2, 3, 4}, {5, 6, 7}, {10, 11, 12, 14, 16}};
constexpr int kRowCounts[] = {6, 5, 3, 5};
// 本机渲染器的预设映射。保留高档默认值，避免仅进入图形页就改变旧版画面。
constexpr SceneQuality kPresets[] = {{50, 1, 1}, {75, 2, 2}, {100, 3, 3}};
constexpr int kPresetAa[] = {1, 1, 0};

// 负向越界也要循环。不可用设备的空列表留在系统默认位置。
int Cycle(int index, int step, int count) {
  return count ? (index + step + count) % count : 0;
}

template <typename T>
int Index(const std::vector<T>& list, const T& value) {
  auto pos = std::find(list.begin(), list.end(), value);
  return pos == list.end() ? 0 : int(pos - list.begin());
}
}  // namespace

void OptionMenu::Open(OptionValues values, OptionDevices devices, double now) {
  saved_ = draft_ = std::move(values);
  devices_ = std::move(devices);
  dialog_ = Dialog::kNone;
  SelectPage(Page::kTop, 0, now);
}

int OptionMenu::Rows() const {
  return kRowCounts[int(page_)];
}

int OptionMenu::Layer(int row) const {
  return page_ == Page::kTop || row < 0 || row >= Rows()
             ? 0
             : kLayerIds[int(page_) - 1][row];
}

void OptionMenu::SelectPage(Page page, int row, double now) {
  page_ = page;
  row_ = row;
  moved_ = entered_ = now;
}

void OptionMenu::Focus(int row, double now) {
  if (dialog_ != Dialog::kNone || row < 0 || row >= Rows() || row_ == row)
    return;
  row_ = row;
  moved_ = now;
}

void OptionMenu::Ask(Dialog dialog, double now) {
  dialog_ = dialog;
  prompt_time_ = now;
  yes_ = false;
}

int OptionMenu::Remaining(double now) const {
  return int(std::ceil(
      std::clamp(kConfirmSeconds - (now - prompt_time_), 0., kConfirmSeconds)));
}

OptionMenu::Action OptionMenu::Tick(double now) {
  if (dialog_ == Dialog::kKeep && Remaining(now) == 0)
    return Answer(false, now);
  return Action::kNone;
}

int OptionMenu::Preset() const {
  for (int i = 0; i < 3; ++i)
    if (draft_.system.quality == kPresets[i] && draft_.aa == kPresetAa[i])
      return i;
  return 3;
}

// 只修改当前页。声音默认值来自 6C9126，其他页沿用当前后端可支持的安全配置。
void OptionMenu::ResetPage() {
  if (page_ == Page::kSound) {
    draft_.system.audio_device.clear();
    draft_.theme = 1;
    draft_.volume.fill(.7f);
    draft_.stage_volume = .7f;
  } else if (page_ == Page::kDisplay) {
    draft_.system.window = {0, 0, 1280, 720};
  } else if (page_ == Page::kGraphics) {
    draft_.system.quality = {};
    draft_.aa = 0;
  }
}

// 只在接到实际调节时离开“跟随页面”或旧版的关闭抗锯齿选项。
void OptionMenu::Adjust(int step) {
  auto& system = draft_.system;
  auto& window = system.window;
  auto& quality = system.quality;
  switch (page_) {
    case Page::kTop:
      if (row_ == 3)
        draft_.toon = !draft_.toon;
      if (row_ == 4)
        system.auto_save = !system.auto_save;
      break;
    case Page::kSound:
      if (!row_) {
        if (!devices_.audio.empty())
          system.audio_device =
              devices_.audio[Cycle(Index(devices_.audio, system.audio_device),
                                   step, int(devices_.audio.size()))];
      } else if (row_ == 1) {
        draft_.theme = draft_.theme < 0 ? (step > 0 ? 0 : 2)
                                        : Cycle(draft_.theme, step, 3);
      } else {
        float& value = draft_.volume[row_ - 2];
        value = Cycle(int(std::lround(value * 10)), step, 11) / 10.f;
        if (row_ == 2)
          draft_.stage_volume = value;
      }
      break;
    case Page::kDisplay: {
      int count = int(devices_.displays.size());
      if (!count)
        break;
      if (row_ == 1) {
        window.mode = Cycle(window.mode, step, 3);
        break;
      }
      window.display =
          Cycle(std::max(0, window.display), row_ ? 0 : step, count);
      const auto& sizes = devices_.displays[window.display].sizes;
      if (!sizes.empty()) {
        const int at = Index(sizes, std::pair{window.width, window.height});
        auto [width, height] =
            sizes[Cycle(at, row_ ? step : 0, int(sizes.size()))];
        window.width = width;
        window.height = height;
      }
      break;
    }
    case Page::kGraphics:
      if (!row_) {
        int preset = Preset();
        preset = preset == 3 ? (step > 0 ? 0 : 2) : Cycle(preset, step, 3);
        quality = kPresets[preset];
        draft_.aa = kPresetAa[preset];
      } else if (row_ == 1)
        quality.percent =
            SceneQuality::kMinPercent +
            Cycle(quality.percent - SceneQuality::kMinPercent, step,
                  SceneQuality::kMaxPercent - SceneQuality::kMinPercent + 1);
      else if (row_ == 2)
        draft_.aa = draft_.aa == 2 ? (step > 0 ? 0 : 1) : 1 - draft_.aa;
      else if (row_ == 3)
        quality.shadow = Cycle(quality.shadow, step, 5);
      else
        quality.reflection = Cycle(quality.reflection, step, 5);
      break;
  }
}

// 有修改时按 Esc 只打开询问。确认放弃、拒绝预览、超时三者均不能提交草稿。
OptionMenu::Action OptionMenu::Answer(bool accept, double now) {
  const auto prompt = dialog_;
  Ask(Dialog::kNone, now);
  if (prompt == Dialog::kSave && accept)
    return Action::kSave;
  if (prompt == Dialog::kDiscard && accept) {
    draft_ = saved_;
    SelectPage(Page::kTop, int(page_) - 1, now);
  }
  if (prompt == Dialog::kReset && accept) {
    ResetPage();
    Ask(Dialog::kKeep, now);
    return Action::kPreview;
  }
  if (prompt == Dialog::kKeep) {
    if (accept)
      saved_ = draft_;
    else
      draft_ = saved_;
    return accept ? Action::kKeep : Action::kRevert;
  }
  return Action::kNone;
}

void OptionMenu::PreviewFailed(double now) {
  draft_ = saved_;
  Ask(Dialog::kFailed, now);
}

void OptionMenu::RestoreFailed(OptionValues actual, double now) {
  saved_ = std::move(actual);
  PreviewFailed(now);
}

void OptionMenu::SaveResult(bool ok, double now) {
  Ask(ok ? Dialog::kSaved : Dialog::kFailed, now);
}

// 先检查期限再处理按键，卡顿后排队的确认键也不能延长保留窗口。
OptionMenu::Action OptionMenu::Key(SDL_Keycode key, double now) {
  if (auto expired = Tick(now); expired != Action::kNone)
    return expired;
  const bool confirm =
      key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE;
  const bool back = key == SDLK_ESCAPE;
  const bool vertical = key == SDLK_UP || key == SDLK_DOWN;
  const bool horizontal = key == SDLK_LEFT || key == SDLK_RIGHT;
  if (dialog_ != Dialog::kNone) {
    bool info = dialog_ == Dialog::kHelp || dialog_ == Dialog::kSaved ||
                dialog_ == Dialog::kFailed;
    if (confirm || back || (info && key == SDLK_F2))
      return Answer(confirm && yes_, now);
    if (!info) {
      if (vertical || horizontal || key == SDLK_TAB)
        yes_ = !yes_;
      if (key == SDLK_y || key == SDLK_n)
        return Answer(key == SDLK_y, now);
    }
    return Action::kNone;
  }
  if (key == SDLK_F2)
    Ask(Dialog::kHelp, now);
  else if (vertical)
    Focus(Cycle(row_, key == SDLK_UP ? -1 : 1, Rows()), now);
  else if (page_ == Page::kTop) {
    if (back)
      return Action::kBack;
    // 顶层的手柄 Y 映射为 T。Start 和 A 仍触发当前行的原版确认动作。
    if (key == SDLK_o || key == SDLK_t)
      return Action::kExtended;
    if (confirm && row_ < 3)
      SelectPage(Page(row_ + 1), 0, now);
    else if (confirm && row_ == 5)
      Ask(Dialog::kSave, now);
    else if ((horizontal || confirm) && (row_ == 3 || row_ == 4)) {
      Adjust(1);
      saved_ = draft_;
      return Action::kUpdate;
    }
  } else if (horizontal)
    Adjust(key == SDLK_RIGHT ? 1 : -1);
  else if (key == SDLK_r)
    Ask(Dialog::kReset, now);
  else if (back || confirm) {
    if (draft_ == saved_)
      SelectPage(Page::kTop, int(page_) - 1, now);
    else if (back)
      Ask(Dialog::kDiscard, now);
    else {
      Ask(Dialog::kKeep, now);
      return Action::kPreview;
    }
  }
  return Action::kNone;
}

// 原始图层只含选项名，动态值按同一份草稿绘制，丢失的设备不再按旧索引访问。
std::string OptionMenu::Value(int row) const {
  const auto& s = draft_.system;
  const auto& w = s.window;
  const auto& q = s.quality;
  if (row < 0 || row >= Rows())
    return {};
  switch (page_) {
    case Page::kTop:
      if (row == 3)
        return draft_.toon ? "MEGA39's" : "Future Tone";
      if (row == 4)
        return s.auto_save ? "ON" : "OFF";
      return {};
    case Page::kSound: {
      constexpr const char* themes[] = {"自动", "DIVA Arcade",
                                        "DIVA Arcade Ver.B", "Future Tone"};
      if (!row)
        return s.audio_device.empty() ? "默认设备" : s.audio_device;
      if (row == 1)
        return themes[draft_.theme + 1];
      return std::to_string(int(std::lround(10 * draft_.volume[row - 2])));
    }
    case Page::kDisplay: {
      constexpr const char* modes[] = {"窗口", "无边框", "全屏"};
      if (!row)
        return w.display >= 0 && w.display < int(devices_.displays.size())
                   ? devices_.displays[w.display].name
                   : "默认显示器";
      if (row == 1)
        return modes[w.mode];
      return std::to_string(w.width) + " × " + std::to_string(w.height);
    }
    case Page::kGraphics: {
      constexpr const char* levels[] = {"低", "中", "高", "自定义"};
      constexpr const char* aa[] = {"MLAA", "FXAA", "OFF"};
      constexpr const char* detail[] = {"最低", "低", "中", "高", "最高"};
      if (!row)
        return levels[Preset()];
      if (row == 1)
        return std::to_string(q.percent) + "%";
      if (row == 2)
        return aa[draft_.aa];
      return detail[row == 3 ? q.shadow : q.reflection];
    }
  }
  return {};
}
}  // namespace anydiva
