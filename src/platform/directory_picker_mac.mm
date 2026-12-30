#include "platform/directory_picker.h"

#import <AppKit/AppKit.h>

#include <stdexcept>

namespace anydiva::platform {
namespace fs = std::filesystem;

std::optional<fs::path> PickRomDirectory(const fs::path& initial) {
  @autoreleasepool {
    if (![NSThread isMainThread])
      throw std::runtime_error(
          "--choose-rom requires the main thread. Use --rom or --cpk.");

    // --choose-rom 在 SDL 初始化前执行，命令行启动时 AppKit 可能尚未就绪。
    if (!NSApp) {
      [NSApplication sharedApplication];
      [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
      [NSApp finishLaunching];
    }
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.message = @"请选择含 diva_main.cpk 的游戏目录或已解包的 ROM 目录";
    panel.canChooseDirectories = YES;
    panel.canChooseFiles = NO;
    panel.allowsMultipleSelection = NO;
    if (!initial.empty()) {
      panel.directoryURL =
          [NSURL fileURLWithFileSystemRepresentation:initial.c_str()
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

}  // namespace anydiva::platform
