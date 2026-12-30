#ifndef ANYDIVA_SRC_RESOURCES_CPK_READER_H_
#define ANYDIVA_SRC_RESOURCES_CPK_READER_H_

#include <filesystem>
#include <memory>
#include <streambuf>
#include <string>
#include <vector>

namespace anydiva {
/// 直接挂载带 TOC 的本机 CPK。只读页由游标共享，不生成目录缓存或中间文件。
class CpkReader {
 public:
  struct State;
  CpkReader(const CpkReader&) = delete;
  CpkReader& operator=(const CpkReader&) = delete;
  explicit CpkReader(const std::filesystem::path& path);
#ifndef _WIN32
  /// label 仅供诊断，文件内容始终从借入描述符的副本读取。
  CpkReader(const std::filesystem::path& label, int borrowed_fd);
#endif
  ~CpkReader();
  const std::vector<std::string>& Names() const;
  const std::filesystem::path& Path() const;

  /// 每次打开均从头开始。游标持有对应数据，即便索引重载也能读到原成员的 EOF。
  std::unique_ptr<std::streambuf> Open(const std::string& name) const;
  /// 按需校验末块并缓存有效长度，磁盘上占用的范围可能更大。
  std::uintmax_t Size(const std::string& name) const;

 private:
  std::shared_ptr<State> state_;
};
}  // namespace anydiva
#endif  // ANYDIVA_SRC_RESOURCES_CPK_READER_H_
