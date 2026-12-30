#include "platform/directory_picker.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

namespace anydiva::platform {
namespace fs = std::filesystem;

namespace {
// 目录选择器创建完成后才可设置起始位置。路径由同步调用方持有。
int CALLBACK BrowseCallback(HWND window, UINT message, LPARAM, LPARAM data) {
  if (message == BFFM_INITIALIZED && data)
    SendMessageW(window, BFFM_SETSELECTIONW, TRUE, data);
  return 0;
}
}  // namespace

std::optional<fs::path> PickRomDirectory(const fs::path& initial) {
  const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  BROWSEINFOW browse{};
  browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  browse.lpszTitle = L"请选择含 diva_main.cpk 的游戏目录或已解包的 ROM 目录";
  browse.lpfn = BrowseCallback;
  browse.lParam = reinterpret_cast<LPARAM>(initial.c_str());
  PIDLIST_ABSOLUTE list = SHBrowseForFolderW(&browse);
  wchar_t buffer[MAX_PATH]{};
  const bool ok = list && SHGetPathFromIDListW(list, buffer) != FALSE;
  if (list)
    CoTaskMemFree(list);
  if (SUCCEEDED(apartment))
    CoUninitialize();
  if (!ok)
    return {};
  return fs::path(buffer);
}

}  // namespace anydiva::platform
