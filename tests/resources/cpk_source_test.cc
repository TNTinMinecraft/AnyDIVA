#include "cpk/mml_cpk.h"

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "resources/cpk_reader.h"

namespace {
namespace fs = std::filesystem;

// 独立生成的合成成员，依次为 37 字节、整块 16 字节和空串。
// 固定输入让构建机无需游戏文件、生成脚本或额外加密库。
constexpr std::string_view kText = "0123456789abcdefABCDEFGHIJKLMNOPtail!";
constexpr std::array<unsigned char, 96> kMembers = {
    0x1c, 0x4f, 0xec, 0xfa, 0x67, 0xfa, 0x4c, 0x2a,
    0x42, 0x90, 0xf3, 0x3f, 0x14, 0x35, 0x85, 0x80,
    0x67, 0x21, 0xff, 0x29, 0x69, 0x64, 0x05, 0xcc,
    0x59, 0x84, 0xd9, 0x06, 0xfd, 0x75, 0x30, 0xc9,
    0xaa, 0xb6, 0xa0, 0x49, 0x26, 0x86, 0x94, 0x97,
    0xfd, 0x22, 0x06, 0x55, 0x6e, 0x37, 0xc3, 0x6e,
    0x1c, 0x4f, 0xec, 0xfa, 0x67, 0xfa, 0x4c, 0x2a,
    0x42, 0x90, 0xf3, 0x3f, 0x14, 0x35, 0x85, 0x80,
    0x7e, 0x48, 0x54, 0xe1, 0x28, 0x49, 0x0e, 0x61,
    0x5a, 0x61, 0xf9, 0xc3, 0x9a, 0x3c, 0xd7, 0xa9,
    0x12, 0xf1, 0xa3, 0x89, 0x5f, 0x52, 0x6f, 0x37,
    0x58, 0xf2, 0x3c, 0xc6, 0xac, 0xfb, 0x04, 0xb1,
};

void Require(bool ok, const char* reason) {
  if (!ok)
    throw std::runtime_error(reason);
}

template <class Fn>
void Reject(Fn fn, const char* reason) {
  try {
    fn();
  } catch (const std::runtime_error&) {
    return;
  }
  throw std::runtime_error(reason);
}

struct Fixture {
  fs::path root = fs::temp_directory_path() /
      ("anydiva-cpk-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::path file = root / u8"测试包.cpk";

  Fixture() { Require(fs::create_directory(root), "create fixture directory"); }

  ~Fixture() {
    std::error_code ec;
    fs::remove(file, ec);
    fs::remove(root, ec);
  }

  void Save(std::size_t size) const {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(kMembers.data()), size);
    out.close();
    Require(out.good(), "write fixture");
  }
};

void CheckPages(mml::CpkSource& source) {
  Require(source.Length() == kMembers.size(), "file size");
  std::array<char, 16> page;
  auto read = [&](std::uint64_t start, std::uint64_t stored,
                  std::uint64_t offset) {
    const auto count = source.Read(start, stored, offset, page);
    return std::string_view(page.data(), count);
  };

  // 先探测末块，再跨成员来回读取。每次都应从当前请求的位置重新开始。
  Require(read(0, 48, 32) == kText.substr(32), "partial final block");
  Require(read(48, 32, 16).empty(), "padding-only final block");
  Require(read(0, 48, 16) == kText.substr(16, 16), "middle block");
  Require(read(80, 16, 0).empty(), "empty member");
  Require(read(48, 32, 0) == kText.substr(0, 16), "aligned member");
  Require(read(0, 48, 0) == kText.substr(0, 16), "first block");

  constexpr auto max = std::numeric_limits<std::uint64_t>::max();
  Reject([&] { read(max, 16, 0); }, "invalid start accepted");
  Reject([&] { read(0, max - 15, 0); }, "oversized member accepted");
  Reject([&] { read(0, 48, 48); }, "past end accepted");
  Reject([&] { read(0, 48, 1); }, "misaligned offset accepted");
  Reject([&] { read(0, 47, 0); }, "misaligned length accepted");
  Reject([&] { source.Read(0, 48, 0, {}); }, "empty page accepted");
  std::array<char, 15> short_page;
  Reject([&] { source.Read(0, 48, 0, short_page); }, "short page accepted");
  // 第一个成员少了末块，第二块的实际内容不能当作有效结尾。
  Reject([&] { read(0, 32, 16); }, "truncated member accepted");
  std::array<char, 48> all;
  const auto n = source.Read(0, 48, 0, all);
  Require(std::string_view(all.data(), n) == kText, "full read after error");
}

#ifndef _WIN32
void CheckDescriptor(const Fixture& input) {
  Reject([] { mml::CpkSource source(-1); }, "invalid fd accepted");
  int ends[2];
  Require(::pipe(ends) == 0, "create pipe");
  ::close(ends[1]);
  Reject([&] { mml::CpkSource source(ends[0]); }, "pipe accepted");
  Require(::close(ends[0]) == 0, "pipe unexpectedly closed");

  const int file = ::open(input.file.c_str(), O_RDONLY);
  Require(file >= 0 && ::lseek(file, 7, SEEK_SET) == 7, "open borrowed fd");
  mml::CpkSource source(file);
  CheckPages(source);
  Require(::lseek(file, 0, SEEK_CUR) == 7, "changed host file position");

  // 本夹具只有成员，没有包头。读取索引失败后新建的描述符必须归还。
  const int free_slot = ::dup(file);
  Require(free_slot >= 0 && ::close(free_slot) == 0, "probe fd slot");
  Reject([&] { anydiva::CpkReader invalid("bad.cpk", file); },
         "invalid index accepted");
  const int next = ::dup(file);
  Require(next == free_slot, "descriptor leaked on failure");
  ::close(next);
  Require(::close(file) == 0, "borrowed fd unexpectedly closed");
  CheckPages(source);

  // 模拟挂载后文件被截断。短读不能返回部分结果，恢复后定位仍正确。
  input.Save(17);
  std::array<char, 48> page;
  Reject([&] { source.Read(0, 48, 0, page); }, "unexpected EOF accepted");
  input.Save(kMembers.size());
  CheckPages(source);
}

void CheckLargeOffset(const fs::path& path) {
  if (sizeof(off_t) < 8)
    return;
  constexpr std::uint64_t start = (std::uint64_t{1} << 32) + 4096;
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.seekp(start).write(reinterpret_cast<const char*>(kMembers.data()), 48);
  out.close();
  Require(out.good(), "write sparse fixture");
  const int fd = ::open(path.c_str(), O_RDONLY);
  Require(fd >= 0, "open sparse fixture");
  mml::CpkSource source(fd);
  ::close(fd);
  Require(source.Length() == start + 48, "64-bit length");
  std::array<char, 48> bytes;
  const auto count = source.Read(start, 48, 0, bytes);
  Require(std::string_view(bytes.data(), count) == kText, "64-bit offset");
}
#endif
}  // namespace

int main() {
  try {
    Fixture input;
    input.Save(15);
    Reject([&] { mml::CpkSource source(input.file); }, "short file accepted");
    input.Save(kMembers.size());
    {
      mml::CpkSource source(input.file);
      CheckPages(source);
    }
#ifndef _WIN32
    CheckDescriptor(input);
    CheckLargeOffset(input.file);
#endif
    std::cout << "CPK source OK\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
