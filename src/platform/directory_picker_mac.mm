#include "platform/directory_picker.h"

#import <AppKit/AppKit.h>

#include <stdexcept>
#include <system_error>

#include "platform/platform.h"

namespace anydiva::platform {
namespace fs = std::filesystem;

namespace {
// 目录选择和挂载错误提示都可能早于 SDL 初始化。
void PreparePanel() {
  if (![NSThread isMainThread])
    throw std::runtime_error(
        "--choose-rom requires the main thread. Use --rom or --cpk.");
  if (!NSApp) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp finishLaunching];
  }
  if (@available(macOS 14.0, *))
    [NSApp activate];
  else
    [NSApp activateIgnoringOtherApps:YES];
}

// Finder 默认隐藏 ~/Library。只为面板提供起始位置，用户确认前不挂载或保存。
fs::path SuggestedGameDirectory() {
  const auto home = EnvironmentPath("HOME");
  if (!home.is_absolute())
    return {};
  const auto support = home / "Library" / "Application Support";
  for (auto steam : {"CrossOver/Bottles/Steam/drive_c/Program Files (x86)/Steam",
                     "Steam"}) {
    const auto game = support / steam / "steamapps" / "common" /
                      "Hatsune Miku Project DIVA Mega Mix Plus";
    std::error_code ec;
    if (fs::is_regular_file(game / "diva_main.cpk", ec))
      return game;
  }
  return {};
}
}  // namespace

std::optional<fs::path> PickRomDirectory(const fs::path& initial) {
  @autoreleasepool {
    PreparePanel();
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.message = @"请选择含 diva_main.cpk 的游戏目录或已解包的 ROM 目录";
    panel.canChooseDirectories = YES;
    panel.canChooseFiles = NO;
    panel.allowsMultipleSelection = NO;
    std::error_code ec;
    const auto start = !initial.empty() && fs::is_directory(initial, ec)
                           ? initial
                           : SuggestedGameDirectory();
    if (!start.empty()) {
      panel.directoryURL =
          [NSURL fileURLWithFileSystemRepresentation:start.c_str()
                                         isDirectory:YES
                                       relativeToURL:nil];
    }
    const NSModalResponse result = [panel runModal];
    if (result == NSModalResponseCancel)
      return {};
    NSURL* url = panel.URLs.firstObject;
    const char* path = url.isFileURL ? url.fileSystemRepresentation : nullptr;
    if (result != NSModalResponseOK || !path || !*path)
      throw std::runtime_error(
          "Cannot read the selected directory. Use --rom or --cpk.");
    return fs::path(path);
  }
}

bool RetryRomDirectory(const char* error) {
  @autoreleasepool {
    PreparePanel();
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"无法打开游戏资源";
    NSString* reason = [NSString stringWithUTF8String:error];
    alert.informativeText = [NSString
        stringWithFormat:@"%@\n\n请选择含 diva_main.cpk 的游戏目录或解包 ROM。"
                          @"也可用 --choose-rom 重新选择。", reason ?: @""];
    [alert addButtonWithTitle:@"重新选择"];
    [alert addButtonWithTitle:@"取消"];
    return [alert runModal] == NSAlertFirstButtonReturn;
  }
}

}  // namespace anydiva::platform
