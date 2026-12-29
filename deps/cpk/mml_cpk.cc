// Native port of the MikuMikuLibrary v2.2.0 CpkArchive entry stream and
// UtfTable chunk input. Copyright (c) 2022 Skyth. MIT, see ../../licenses/cpk/MikuMikuLibrary-LICENSE.md.
// Original module: MikuMikuLibrary/Archives/CriMw/{CpkArchive,UtfTable}.cs
#include "cpk/mml_cpk.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>

// bcrypt.h 使用 Windows SDK 的句柄类型。
#include <bcrypt.h>
#endif

namespace mml {
namespace {
using std::uint64_t;
constexpr std::size_t kBlock = 16;

#ifdef _WIN32
// 兼容已使用的 MikuMikuLibrary 格式配置。算法和填充交给系统 CNG。
constexpr std::array<std::uint8_t, 32> kProfile = {
    0xCF, 0x53, 0xBF, 0x9C, 0x37, 0x67, 0xAF, 0xB0, 0x35, 0x54, 0x4E,
    0xB9, 0x96, 0xAA, 0x24, 0x39, 0x26, 0x5D, 0x40, 0x89, 0x7E, 0xD0,
    0x1C, 0x3A, 0x6B, 0xA6, 0x5D, 0xD5, 0xFD, 0x6C, 0x19, 0xA3};
constexpr std::array<std::uint8_t, 16> kInitialState = {
    0xC2, 0x55, 0xFD, 0x73, 0xD8, 0x30, 0xFA, 0xEF,
    0xD5, 0x32, 0x08, 0x54, 0xA2, 0x26, 0x44, 0x14};

void CheckStatus(NTSTATUS status) {
  if (!BCRYPT_SUCCESS(status))
    throw std::runtime_error("CPK stream operation failed (" +
                             std::to_string(status) + ")");
}
#endif

// 目录外头在磁盘上为小端，UTF 表的所有内部字段由上层按大端解析。
uint64_t Little64(const std::uint8_t* bytes) {
  uint64_t result = 0;
  for (int i = 7; i >= 0; --i)
    result = result * 256 + bytes[i];
  return result;
}
}  // namespace

CpkSource::CpkSource(const std::filesystem::path& path)
    : input_(path, std::ios::binary | std::ios::ate) {
  if (!input_ || input_.tellg() < 16)
    throw std::runtime_error("Missing or truncated CPK");
  length_ = static_cast<uint64_t>(input_.tellg());
#ifdef _WIN32
  CheckStatus(BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_AES_ALGORITHM,
                                          nullptr, 0));
  try {
    wchar_t mode[] = BCRYPT_CHAIN_MODE_CBC;
    CheckStatus(BCryptSetProperty(algorithm_, BCRYPT_CHAINING_MODE,
                                  reinterpret_cast<PUCHAR>(mode), sizeof(mode),
                                  0));
    auto profile = kProfile;
    CheckStatus(BCryptGenerateSymmetricKey(algorithm_, &key_, nullptr, 0,
                                           profile.data(),
                                           ULONG(profile.size()), 0));
  } catch (...) {
    BCryptCloseAlgorithmProvider(algorithm_, 0);
    throw;
  }
#else
  throw std::runtime_error("The CPK backend requires Windows CNG");
#endif
}

CpkSource::~CpkSource() {
#ifdef _WIN32
  if (key_)
    BCryptDestroyKey(key_);
  if (algorithm_)
    BCryptCloseAlgorithmProvider(algorithm_, 0);
#endif
}

// 本组件不会猜测损坏的长度或从短读数据拼装部分结果。
void CpkSource::ReadAt(uint64_t offset, void* bytes, std::size_t count) {
  if (offset > length_ || count > length_ - offset)
    throw std::runtime_error("CPK read outside package");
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
#ifdef _WIN32
  const auto count = page.size();
  if (!count || count > 0xffffffffu || start > length_ ||
      stored > length_ - start || relative > stored ||
      count > stored - relative || relative % kBlock || count % kBlock ||
      stored % kBlock)
    throw std::runtime_error("Invalid CPK member range");
  // 页保留独立的链式状态，任意读序和重新定位都与完整的 Entry.Open 流一致。
  auto state = kInitialState;
  if (relative)
    ReadAt(start + relative - kBlock, state.data(), state.size());
  ReadAt(start + relative, page.data(), count);
  auto* bytes = reinterpret_cast<PUCHAR>(page.data());
  ULONG length = 0;
  const bool last = count == stored - relative;
  CheckStatus(BCryptDecrypt(key_, bytes, ULONG(count), nullptr, state.data(),
                            ULONG(state.size()), bytes, ULONG(count), &length,
                            last ? BCRYPT_BLOCK_PADDING : 0));
  if (length > count || (!last && length != count) ||
      (last && (length == count || count - length > kBlock)))
    throw std::runtime_error("Unexpected CPK stream length");
  return length;
#else
  throw std::runtime_error("The CPK backend requires Windows CNG");
#endif
}
}  // namespace mml
