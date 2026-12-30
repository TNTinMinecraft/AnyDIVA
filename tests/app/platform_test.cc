#include "platform/platform.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "platform/atomic_file.h"
#include "platform/number.h"
#include "platform/runtime.h"

namespace {
namespace fs = std::filesystem;
namespace platform = anydiva::platform;
using Clock = std::chrono::steady_clock;

struct TemporaryDirectory {
  fs::path path = fs::temp_directory_path() /
                  ("anydiva-platform-" +
                   std::to_string(Clock::now().time_since_epoch().count()));

  TemporaryDirectory() {
    if (!fs::create_directory(path))
      throw std::runtime_error("Could not create a private test directory");
  }
  ~TemporaryDirectory() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
};

template <class Error, class F>
void Rejects(F attempt, const char* message) {
  try {
    attempt();
  } catch (const Error&) {
    return;
  }
  throw std::runtime_error(message);
}

std::string Bytes(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in)
    throw std::runtime_error("Missing test file");
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void CheckDataDirectory(const fs::path& home, const fs::path& root) {
  const auto data = root / u8"用户 目录";
  if (platform::DataDirectory(home, root / "unused" / ".." / data.filename()) !=
          data ||
      !fs::is_empty(root))
    throw std::runtime_error("Host path changed or caused a premature write");
  Rejects<std::invalid_argument>(
      [&] { platform::DataDirectory(home, "relative"); },
      "Relative host path accepted");
#if defined(__ANDROID__)
  Rejects<std::invalid_argument>([&] { platform::DataDirectory(home); },
                                 "Android accepted missing private storage");
#elif defined(__APPLE__)
  const auto user = platform::EnvironmentPath("HOME");
  if (!user.is_absolute()) {
    Rejects<std::runtime_error>([&] { platform::DataDirectory(home); },
                                "macOS accepted missing home directory");
  } else if (platform::DataDirectory(home) !=
             user / "Library" / "Application Support" / "AnyDIVA") {
    throw std::runtime_error("Unexpected macOS application data path");
  }
#else
  if (platform::DataDirectory(home) != home)
    throw std::runtime_error("Portable data directory changed");
#endif
}

void CheckAtomicSave(const fs::path& root) {
  using platform::AtomicFile;
  using platform::WriteLease;
  const auto destination = root / u8"用户 偏好.json";
  const std::string payload = R"({"menuLanguage":"ja"})";
  AtomicFile(destination).Commit(payload);
  {
    AtomicFile abandoned(destination);
  }
  if (Bytes(destination) != payload)
    throw std::runtime_error("Abandoned write changed the destination");

  // 已有固定临时文件属于其他写入者。独占创建失败时也不能清空或删除它。
  auto marker = destination;
  marker += ".tmp";
  AtomicFile(marker).Commit("other writer");
  Rejects<std::runtime_error>(
      [&] { AtomicFile conflict(destination, AtomicFile::Naming::kFixed); },
      "Fixed temporary file was not exclusive");
  if (Bytes(marker) != "other writer" || Bytes(destination) != payload)
    throw std::runtime_error("Conflicting write damaged existing files");
  fs::remove(marker);

  const std::string binary("a\0b\r\n", 5);
  {
    WriteLease owner(destination);
    Rejects<std::runtime_error>([&] { WriteLease conflict(destination); },
                                "Second write lease succeeded");
    AtomicFile(destination, AtomicFile::Naming::kFixed).Commit(binary);
    Rejects<std::runtime_error>([&] { WriteLease conflict(destination); },
                                "Replacement released the write lease");
  }
  {
    WriteLease retry(destination);
    if (Bytes(destination) != binary)
      throw std::runtime_error("Atomic replacement changed binary contents");
  }
  fs::remove(destination);
  if (!fs::is_empty(root))
    throw std::runtime_error("Temporary file or lease marker leaked");

  // 让替换阶段失败，确认清理只涉及写入者自己的临时文件。
  fs::create_directory(destination);
  Rejects<std::runtime_error>([&] { AtomicFile(destination).Commit(payload); },
                              "A directory was replaced by a file");
  if (!fs::is_directory(destination) || !fs::remove(destination) ||
      !fs::is_empty(root))
    throw std::runtime_error("Cleanup after failed replacement was incomplete");
}

void CheckRuntime() {
  const auto resident = platform::ResidentBytes();
  if (resident && *resident == 0)
    throw std::runtime_error("Invalid resident byte count");
  platform::WaitTimer timer;
  timer.SleepUntil(Clock::now());
  // 同一个单次计时器连续使用，不应因上次已触发而提前唤醒。
  for (int i = 0; i < 3; ++i) {
    const auto due = Clock::now() + std::chrono::milliseconds(1);
    timer.SleepUntil(due);
#ifdef __APPLE__
    if (Clock::now() < due)
      throw std::runtime_error("Platform timer woke before its deadline");
#endif
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const auto args = anydiva::platform::CommandLineUtf8(argc, argv);
    if (args.empty() || args.size() != static_cast<std::size_t>(argc))
      throw std::runtime_error("UTF-8 command line was not preserved");
    const auto home = anydiva::platform::ExecutableDirectory(argc, argv);
    if (home.empty() || !std::filesystem::is_directory(home))
      throw std::runtime_error("Executable directory was not resolved");
#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    if (anydiva::platform::ExecutableDirectory(0, nullptr) != home ||
        !std::filesystem::exists(home / "platform_test"))
      throw std::runtime_error("Executable directory depends on argv[0]");
#endif
    // libc++ 缺浮点重载时也要保留 from_chars 的解析终点及失败前的值。
    const std::string text = "1.25e1,";
    double value = 0;
    auto parsed = anydiva::platform::FromChars(
        text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + 6 ||
        value != 12.5)
      throw std::runtime_error("Partial number parse changed");
    for (const std::string_view range : {"1e1000", "1e-1000"}) {
      const auto end = range.data() + range.size();
      const auto invalid = platform::FromChars(range.data(), end, value);
      if (invalid.ec != std::errc::result_out_of_range || invalid.ptr != end ||
          value != 12.5)
        throw std::runtime_error("Out-of-range parse changed the destination");
    }
    TemporaryDirectory folder;
    CheckDataDirectory(home, folder.path);
    CheckAtomicSave(folder.path);
    CheckRuntime();
    std::cout << "Platform paths, atomic saves and runtime checks passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
