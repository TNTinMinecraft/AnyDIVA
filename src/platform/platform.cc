#include "platform/platform.h"

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

namespace anydiva::platform {
namespace fs = std::filesystem;

#ifdef _WIN32
namespace {
std::wstring ExecutablePath() {
  std::wstring buffer(512, L'\0');
  for (;;) {
    const auto size = GetModuleFileNameW(nullptr, buffer.data(),
                                         static_cast<DWORD>(buffer.size()));
    if (!size)
      throw std::runtime_error("Cannot locate AnyDIVA.exe");
    if (size + 1 < buffer.size()) {
      buffer.resize(size);
      return buffer;
    }
    if (buffer.size() >= 32768)
      throw std::runtime_error("AnyDIVA executable path is too long");
    buffer.resize(buffer.size() * 2);
  }
}
}  // namespace
#endif

void ConfigureConsoleUtf8() {
#ifdef _WIN32
  // A GUI launch can have no attached console. In that case stdout remains
  // unavailable, while a normal console still receives UTF-8 output.
  SetConsoleOutputCP(CP_UTF8);
#endif
}

std::vector<std::string> CommandLineUtf8(int argc, char** argv) {
#ifdef _WIN32
  int count = 0;
  std::unique_ptr<LPWSTR, decltype(&LocalFree)> wide(
      CommandLineToArgvW(GetCommandLineW(), &count), &LocalFree);
  if (!wide)
    throw std::runtime_error("Invalid command line");
  std::vector<std::string> result;
  result.reserve(count);
  for (int i = 0; i < count; ++i) {
    const auto value = fs::path(wide.get()[i]).u8string();
    result.emplace_back(reinterpret_cast<const char*>(value.data()),
                        value.size());
  }
  return result;
#else
  if (argc < 0 || (argc && !argv))
    throw std::runtime_error("Invalid command line");
  std::vector<std::string> result;
  result.reserve(static_cast<std::size_t>(argc));
  for (int i = 0; i < argc; ++i) {
    if (!argv[i])
      throw std::runtime_error("Invalid command line");
    result.emplace_back(argv[i]);
  }
  return result;
#endif
}

fs::path ExecutableDirectory(int argc, char** argv) {
#ifdef _WIN32
  (void)argc;
  (void)argv;
  return fs::path(ExecutablePath()).parent_path();
#elif defined(__APPLE__)
  // 从 Finder 启动或通过 PATH 调用时，argv[0] 可能不是可执行文件的绝对路径。
  std::uint32_t size = 512;
  std::vector<char> path(size);
  if (_NSGetExecutablePath(path.data(), &size) != 0) {
    path.resize(size);
    if (_NSGetExecutablePath(path.data(), &size) != 0)
      throw std::runtime_error("Cannot locate AnyDIVA executable");
  }
  return fs::weakly_canonical(path.data()).parent_path();
#else
#if defined(__linux__) && !defined(__ANDROID__)
  // 从 PATH 启动时 argv[0] 可以只有文件名，不能据此把工作目录当成安装目录。
  std::error_code link_error;
  const auto executable = fs::read_symlink("/proc/self/exe", link_error);
  if (!link_error && executable.is_absolute())
    return executable.parent_path();
#endif
  if (argc > 0 && argv && argv[0] && *argv[0]) {
    std::error_code error;
    auto absolute = fs::absolute(fs::path(argv[0]), error);
    if (!error) {
      auto resolved = fs::weakly_canonical(absolute, error);
      if (!error)
        return resolved.parent_path();
      return absolute.lexically_normal().parent_path();
    }
  }
  std::error_code error;
  auto current = fs::current_path(error);
  return error ? fs::path{} : current;
#endif
}

fs::path EnvironmentPath(std::string_view name) {
#ifdef _WIN32
  const auto* value = _wgetenv(std::wstring(name.begin(), name.end()).c_str());
#else
  const auto* value = std::getenv(std::string(name).c_str());
#endif
  return value && *value ? fs::path(value) : fs::path{};
}

fs::path DataDirectory(const fs::path& installation, const fs::path& supplied) {
  if (!supplied.empty()) {
    if (!supplied.is_absolute())
      throw std::invalid_argument("Expected an absolute application data directory");
    return supplied.lexically_normal();
  }
#if defined(__ANDROID__)
  throw std::invalid_argument("Android requires a private files directory");
#elif defined(__APPLE__)
  const auto home = EnvironmentPath("HOME");
  if (!home.is_absolute())
    throw std::runtime_error("No macOS user home, specify --data-dir PATH");
  return home / "Library" / "Application Support" / "AnyDIVA";
#else
  // Windows 和 Linux 保留可移动安装的原有位置。
  return installation;
#endif
}

void FlushFile(std::FILE* file) {
  if (!file)
    throw std::runtime_error("Cannot flush a closed file");
  if (std::fflush(file) != 0)
    throw std::runtime_error("Cannot flush buffered data");
#ifdef _WIN32
  if (_commit(_fileno(file)) != 0)
    throw std::runtime_error("Cannot flush file");
#else
  if (fsync(fileno(file)) != 0)
    throw std::runtime_error("Cannot flush file");
#endif
}

void AtomicReplaceFile(const fs::path& temporary, const fs::path& destination) {
  fs::rename(temporary, destination);
}

}  // namespace anydiva::platform
