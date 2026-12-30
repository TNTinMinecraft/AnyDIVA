#include "platform/atomic_file.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include "platform/platform.h"

namespace anydiva::platform {
namespace fs = std::filesystem;

AtomicFile::AtomicFile(const fs::path& destination, Naming naming)
    : destination_(destination) {
  if (destination_.filename().empty())
    throw std::runtime_error("Missing destination filename");
  static std::atomic<unsigned> serial{};
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  for (int attempt = 0; attempt < 16; ++attempt) {
    temporary_ = destination_;
    if (naming == Naming::kUnique)
      temporary_ += "." + std::to_string(stamp) + "." +
                    std::to_string(serial.fetch_add(1, std::memory_order_relaxed));
    temporary_ += ".tmp";
#ifdef _WIN32
    file_ = _wfopen(temporary_.c_str(), L"wbx");
#else
    file_ = std::fopen(temporary_.c_str(), "wbx");
#endif
    if (file_)
      return;
    if (naming == Naming::kFixed || errno != EEXIST)
      break;
  }
  throw std::runtime_error(
      "Cannot create temporary file, check write access or an existing .tmp file");
}

AtomicFile::~AtomicFile() {
  if (file_)
    std::fclose(file_);
  if (!committed_) {
    std::error_code ignored;
    fs::remove(temporary_, ignored);
  }
}

void AtomicFile::Commit(std::string_view bytes) {
  if (!file_)
    throw std::runtime_error("Temporary file is already closed");
  if (!bytes.empty() &&
      std::fwrite(bytes.data(), 1, bytes.size(), file_) != bytes.size())
    throw std::runtime_error("Cannot write temporary file");
  FlushFile(file_);
  if (std::fclose(std::exchange(file_, nullptr)) != 0)
    throw std::runtime_error("Cannot close temporary file");
  AtomicReplaceFile(temporary_, destination_);
  committed_ = true;
}

WriteLease::WriteLease(const fs::path& destination) {
#ifdef _WIN32
  // CRT 的 x 拒绝已存在的标记，D 使新标记在句柄关闭或进程退出时释放。
  auto path = destination;
  path += ".saving";
  marker_ = _wfopen(path.c_str(), L"wbxD");
  if (!marker_)
    throw std::runtime_error("Cannot acquire preferences save lock");
#else
  // 锁住目录，避免替换后锁仍留在旧 inode 上。桌面和移动端都不阻塞界面。
  directory_ = ::open(destination.parent_path().c_str(),
                      O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (directory_ < 0)
    throw std::runtime_error("Cannot lock preferences directory");
  if (flock(directory_, LOCK_EX | LOCK_NB) != 0) {
    ::close(directory_);
    throw std::runtime_error("Preferences are being saved by another session");
  }
#endif
}

WriteLease::~WriteLease() {
#ifdef _WIN32
  std::fclose(marker_);
#else
  ::close(directory_);
#endif
}
}  // namespace anydiva::platform
