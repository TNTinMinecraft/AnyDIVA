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
// 5F4C60。播放器内部的 MLAA 为 0，FXAA 为 1。
struct GraphicsPreset {
  SceneQuality quality;
  int aa;
};
constexpr GraphicsPreset kPresets[] = {
    {{50, 0, 0}, 1}, {{80, 2, 2}, 1}, {{100, 4, 4}, 0}};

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

void OptionDevices::AddDisplay(std::string name, Size desktop,
                               const WindowChoice& current, Size minimum) {
  // C1B2D0 表序。6C1E87、6C1E94 分别检查宽高，窗口尺寸无需显卡提供独占模式。
  static constexpr Size candidates[] = {
      {800, 600},   {1024, 768},  {1152, 864},  {1176, 664},  {1200, 960},
      {1280, 720},  {1280, 768},  {1280, 800},  {1280, 960},  {1280, 1024},
      {1360, 768},  {1366, 768},  {1440, 900},  {1600, 900},  {1600, 1024},
      {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200}, {1920, 1440},
      {2048, 1152}, {2560, 1440}, {3840, 2160}};
  auto fits = [&](Size s) {
    return s.first > 0 && s.second > 0 && s.first >= minimum.first &&
           s.second >= minimum.second &&
           s.first <= desktop.first && s.second <= desktop.second;
  };
  auto& display = displays.emplace_back(Display{std::move(name), desktop, {}});
  auto& sizes = display.sizes;
  for (auto s : candidates)
    if (fits(s))
      sizes.push_back(s);
  // 用户自行拖出的尺寸只在放得下的屏幕保留。原生全屏尺寸不混入窗口列表。
  Size custom{current.width, current.height};
  if (!current.mode && fits(custom)) {
    auto it = std::lower_bound(sizes.begin(), sizes.end(), custom);
    if (it == sizes.end() || *it != custom)
      sizes.insert(it, custom);
  }
  if (sizes.empty() && fits(desktop))
    sizes.push_back(desktop);
}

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
  if (draft_.custom)
    return 3;
  for (int i = 0; i < 3; ++i)
    if (draft_.system.quality == kPresets[i].quality &&
        draft_.aa == kPresets[i].aa)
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
  } else if (page_ == Page::kDisplay && !devices_.displays.empty()) {
    // 6C90FD 默认主显示器、全屏、自动尺寸。SDL 主显示器固定在首项。
    const auto& primary = devices_.displays.front();
    if (!primary.sizes.empty())
      draft_.system.window = {0, 2, primary.desktop.first, primary.desktop.second};
  } else if (page_ == Page::kGraphics) {
    draft_.system.quality = kPresets[2].quality;
    draft_.aa = kPresets[2].aa;
    draft_.custom = false;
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
      const int count = int(devices_.displays.size());
      if (!count)
        break;
      int screen = std::max(0, window.display) % count;
      // 某块屏幕查询失败时保留 SDL 编号，并允许从两侧跳过该项。
      if (!row_) {
        for (int i = 0; i < count; ++i) {
          screen = Cycle(screen, step, count);
          if (!devices_.displays[screen].sizes.empty())
            break;
        }
      }
      const auto& display = devices_.displays[screen];
      const auto& sizes = display.sizes;
      if (sizes.empty())
        break;
      // 6C7009 非窗口模式使用自动尺寸。6C702F、6C7043 切回窗口或在
      // 全屏下调分辨率时，从当前显示器可用的最后一项开始，两个方向一致。
      int mode = window.mode;
      if (row_ == 1)
        mode = Cycle(mode, step, 3);
      if (row_ == 2)
        mode = 0;
      auto size = mode ? display.desktop : sizes.back();
      if (!mode && !window.mode) {
        const auto it = std::find(sizes.begin(), sizes.end(),
                                  std::pair{window.width, window.height});
        if (it != sizes.end())
          size = sizes[Cycle(int(it - sizes.begin()), row_ == 2 ? step : 0,
                             int(sizes.size()))];
      }
      window = {screen, mode, size.first, size.second};
      break;
    }
    case Page::kGraphics:
      if (!row_) {
        const int preset = Cycle(Preset(), step, 4);
        draft_.custom = preset == 3;
        if (!draft_.custom) {
          quality = kPresets[preset].quality;
          draft_.aa = kPresets[preset].aa;
        }
        break;
      }
      draft_.custom = false;
      if (row_ == 1)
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
      auto value = std::to_string(w.width) + " × " + std::to_string(w.height);
      return w.mode ? "(" + value + ")" : value;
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
