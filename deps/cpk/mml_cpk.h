// MikuMikuLibrary 2.2.0, Copyright (c) 2022 Skyth. MIT, see ../../licenses/cpk/MikuMikuLibrary-LICENSE.md.
#ifndef ANYDIVA_DEPS_CPK_MML_CPK_H_
#define ANYDIVA_DEPS_CPK_MML_CPK_H_

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace mml {
/// 只读归档流。上层按包串行访问，所有偏移相对于包起点，读操作不会写入源文件。
class CpkSource {
 public:
  explicit CpkSource(const std::filesystem::path& path);
#ifndef _WIN32
  /// 复制宿主借出的完整文件描述符。按绝对偏移读取，不改变宿主的文件位置。
  explicit CpkSource(int borrowed_fd);
#endif
  ~CpkSource();
  CpkSource(const CpkSource&) = delete;
  CpkSource& operator=(const CpkSource&) = delete;

  std::uint64_t Length() const { return length_; }

  /// 返回外层块内的 UTF 字节。expected 为非零时须与含 16 字节头的整块长度相等。
  std::vector<std::uint8_t> Table(std::uint64_t offset, std::string_view tag,
                                  std::uint64_t expected = 0);

  /// 从成员中读取一段整页。相对偏移和页长必须对齐，最后一页仅返回有效字节。
  std::size_t Read(std::uint64_t start, std::uint64_t stored,
                   std::uint64_t relative, std::span<char> page);

 private:
  void Initialize();
  void ReadAt(std::uint64_t offset, void* bytes, std::size_t count);

  std::ifstream input_;
#ifndef _WIN32
  struct Descriptor;
  std::unique_ptr<Descriptor> descriptor_;
#endif
  std::uint64_t length_{};
  struct Cipher;
  std::unique_ptr<Cipher> cipher_;
};
}  // namespace mml
#endif  // ANYDIVA_DEPS_CPK_MML_CPK_H_
