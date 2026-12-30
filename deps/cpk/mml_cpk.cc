// Native port of the MikuMikuLibrary v2.2.0 CpkArchive entry stream and
// UtfTable chunk input. Copyright (c) 2022 Skyth. MIT, see ../../licenses/cpk/MikuMikuLibrary-LICENSE.md.
// Original module: MikuMikuLibrary/Archives/CriMw/{CpkArchive,UtfTable}.cs
#include "cpk/mml_cpk.h"

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>
#endif

#include <array>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>

#include <mbedtls/cipher.h>

namespace mml {
namespace {
using std::uint64_t;
constexpr std::size_t kBlock = 16;

// 沿用已有的 MikuMikuLibrary 归档配置，各平台由同一库处理算法和填充。
constexpr std::array<std::uint8_t, 32> kProfile = {
    0xCF, 0x53, 0xBF, 0x9C, 0x37, 0x67, 0xAF, 0xB0, 0x35, 0x54, 0x4E,
    0xB9, 0x96, 0xAA, 0x24, 0x39, 0x26, 0x5D, 0x40, 0x89, 0x7E, 0xD0,
    0x1C, 0x3A, 0x6B, 0xA6, 0x5D, 0xD5, 0xFD, 0x6C, 0x19, 0xA3};
constexpr std::array<std::uint8_t, 16> kInitialState = {
    0xC2, 0x55, 0xFD, 0x73, 0xD8, 0x30, 0xFA, 0xEF,
    0xD5, 0x32, 0x08, 0x54, 0xA2, 0x26, 0x44, 0x14};

void CheckStatus(int status) {
  if (status != 0)
    throw std::runtime_error("CPK stream operation failed (" +
                             std::to_string(status) + ")");
}

// 目录外头在磁盘上为小端，UTF 表的所有内部字段由上层按大端解析。
uint64_t Little64(const std::uint8_t* bytes) {
  uint64_t result = 0;
  for (int i = 7; i >= 0; --i)
    result = result * 256 + bytes[i];
  return result;
}
}  // namespace

// 每个包独占上下文和工作区，由 CpkReader 的包锁串行访问。初始化失败时
// 已构造的成员也会释放，公开头文件不依赖具体后端。
struct CpkSource::Cipher {
  mbedtls_cipher_context_t context;
  std::vector<unsigned char> output;

  Cipher() { mbedtls_cipher_init(&context); }
  ~Cipher() { mbedtls_cipher_free(&context); }
  Cipher(const Cipher&) = delete;
  Cipher& operator=(const Cipher&) = delete;
};

#ifndef _WIN32
// SAF 宿主在 JNI 返回后关闭 ParcelFileDescriptor。副本在挂载失败时也要释放。
struct CpkSource::Descriptor {
  int fd;

  explicit Descriptor(int borrowed_fd) {
    do {
      fd = ::fcntl(borrowed_fd, F_DUPFD_CLOEXEC, 0);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0)
      throw std::system_error(errno, std::generic_category(), "Duplicate CPK");
  }
  ~Descriptor() { ::close(fd); }
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
};

CpkSource::CpkSource(int borrowed_fd)
    : descriptor_(std::make_unique<Descriptor>(borrowed_fd)) {
  struct stat info {};
  while (::fstat(descriptor_->fd, &info) < 0) {
    if (errno != EINTR)
      throw std::system_error(errno, std::generic_category(), "Stat CPK");
  }
  if (!S_ISREG(info.st_mode) || info.st_size < 0)
    throw std::runtime_error("CPK requires a seekable file with known size");
  if (info.st_size < 16)
    throw std::runtime_error("Missing or truncated CPK");
  length_ = static_cast<uint64_t>(info.st_size);
  // 部分文档提供程序可打开文件却不允许随机读取。包头由后续 Table 验证。
  char last;
  ReadAt(length_ - 1, &last, 1);
  Initialize();
}
#endif

CpkSource::CpkSource(const std::filesystem::path& path)
    : input_(path, std::ios::binary | std::ios::ate) {
  if (!input_ || input_.tellg() < 16)
    throw std::runtime_error("Missing or truncated CPK");
  length_ = static_cast<uint64_t>(input_.tellg());
  Initialize();
}

void CpkSource::Initialize() {
  const auto* info = mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_256_CBC);
  if (!info)
    throw std::runtime_error("Missing CPK cipher support");
  cipher_ = std::make_unique<Cipher>();
  CheckStatus(mbedtls_cipher_setup(&cipher_->context, info));
  // 上游首次设置时会延迟初始化进程共用的指令探测结果和查找表。
  // 仅串行化挂载初始化，已打开的包仍可并行读取。
  static std::mutex init;
  std::lock_guard lock(init);
  CheckStatus(mbedtls_cipher_setkey(&cipher_->context, kProfile.data(),
                                    kProfile.size() * 8, MBEDTLS_DECRYPT));
}

CpkSource::~CpkSource() = default;

// 本组件不会猜测损坏的长度或从短读数据拼装部分结果。
void CpkSource::ReadAt(uint64_t offset, void* bytes, std::size_t count) {
  if (offset > length_ || count > length_ - offset)
    throw std::runtime_error("CPK read outside package");
#ifndef _WIN32
  if (descriptor_) {
    // length_ 来自该描述符的 off_t，以上范围检查保证每次转换都能表示。
    auto* output = static_cast<char*>(bytes);
    while (count) {
      const auto n =
          ::pread(descriptor_->fd, output, count, static_cast<off_t>(offset));
      if (n < 0) {
        if (errno == EINTR)
          continue;
        throw std::system_error(errno, std::generic_category(), "Read CPK");
      }
      if (!n)
        throw std::runtime_error("Short CPK read");
      offset += n;
      output += n;
      count -= n;
    }
    return;
  }
#endif
  input_.clear();
  if (!input_.seekg(static_cast<std::streamoff>(offset))
           .read(static_cast<char*>(bytes),
                 static_cast<std::streamsize>(count)))
    throw std::runtime_error("Short CPK read");
}

std::vector<std::uint8_t> CpkSource::Table(uint64_t offset,
                                           std::string_view tag,
                                           uint64_t expected) {
  std::array<std::uint8_t, 16> header;
  ReadAt(offset, header.data(), header.size());
  if (tag.size() != 4 || std::memcmp(header.data(), tag.data(), 4) != 0)
    throw std::runtime_error("Invalid CPK chunk signature");
  const auto length = Little64(header.data() + 8);
  const auto limit = offset ? 64u * 1024 * 1024 : 2048u - header.size();
  if (length < 32 || length > limit ||
      length > length_ - offset - header.size() ||
      (expected && header.size() + length != expected))
    throw std::runtime_error("Invalid CPK chunk length");
  std::vector<std::uint8_t> data(static_cast<std::size_t>(length));
  ReadAt(offset + header.size(), data.data(), data.size());
  // UtfTable.Read 兼容普通表和 CRI 的带掩码表。解析前总是再次核对签名。
  if (std::memcmp(data.data(), "@UTF", 4) != 0) {
    std::uint32_t mask = 25951;
    for (auto& value : data) {
      value ^= static_cast<std::uint8_t>(mask);
      mask *= 16661;
    }
  }
  if (std::memcmp(data.data(), "@UTF", 4) != 0)
    throw std::runtime_error("Invalid CPK UTF signature");
  return data;
}

std::size_t CpkSource::Read(uint64_t start, uint64_t stored, uint64_t relative,
                            std::span<char> page) {
  const auto count = page.size();
  if (!count || count > 0xffffffffu ||
      count > std::numeric_limits<std::size_t>::max() - kBlock ||
      start > length_ ||
      stored > length_ - start || relative > stored ||
      count > stored - relative || relative % kBlock || count % kBlock ||
      stored % kBlock)
    throw std::runtime_error("Invalid CPK member range");
  // 页保留独立的链式状态，任意读序和重新定位都与完整的 Entry.Open 流一致。
  auto state = kInitialState;
  if (relative)
    ReadAt(start + relative - kBlock, state.data(), state.size());
  ReadAt(start + relative, page.data(), count);
  const bool last = count == stored - relative;
  auto& ctx = cipher_->context;
  CheckStatus(mbedtls_cipher_set_padding_mode(
      &ctx, last ? MBEDTLS_PADDING_PKCS7 : MBEDTLS_PADDING_NONE));
  // 单次调用从本页的状态开始。库要求独立输出空间并额外预留一个块。
  auto& output = cipher_->output;
  output.resize(count + kBlock);
  std::size_t length = 0;
  CheckStatus(mbedtls_cipher_crypt(
      &ctx, state.data(), state.size(),
      reinterpret_cast<const unsigned char*>(page.data()), count, output.data(),
      &length));
  if (length > count || (!last && length != count) ||
      (last && (length == count || count - length > kBlock)))
    throw std::runtime_error("Unexpected CPK stream length");
  std::memcpy(page.data(), output.data(), length);
  return length;
}
}  // namespace mml
