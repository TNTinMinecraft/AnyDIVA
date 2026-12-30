#ifndef ANYDIVA_SRC_PLATFORM_ATOMIC_FILE_H_
#define ANYDIVA_SRC_PLATFORM_ATOMIC_FILE_H_

#include <cstdio>
#include <filesystem>
#include <string_view>

namespace anydiva::platform {

/// 在目标同目录独占创建临时文件。未提交时仅清理本实例创建的文件。
class AtomicFile {
 public:
  // 成绩使用固定 .tmp，从重新读取磁盘到提交期间排除其他写入者。
  enum class Naming { kUnique, kFixed };
  explicit AtomicFile(const std::filesystem::path& destination,
                      Naming naming = Naming::kUnique);
  ~AtomicFile();
  AtomicFile(const AtomicFile&) = delete;
  AtomicFile& operator=(const AtomicFile&) = delete;

  /// 同步并关闭后才替换目标。失败时抛出异常，旧文件保持可用。
  void Commit(std::string_view bytes);

 private:
  std::filesystem::path destination_, temporary_;
  std::FILE* file_{};
  bool committed_{};
};

/// 在检查旧偏好版本前获得非阻塞进程间锁，直至新文件提交或操作取消。
class WriteLease {
 public:
  explicit WriteLease(const std::filesystem::path& destination);
  ~WriteLease();
  WriteLease(const WriteLease&) = delete;
  WriteLease& operator=(const WriteLease&) = delete;

 private:
#ifdef _WIN32
  std::FILE* marker_{};
#else
  int directory_{-1};
#endif
};

}  // namespace anydiva::platform
#endif  // ANYDIVA_SRC_PLATFORM_ATOMIC_FILE_H_
