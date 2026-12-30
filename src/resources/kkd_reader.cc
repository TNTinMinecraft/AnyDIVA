#include "resources/kkd_reader.h"

#include <libdeflate.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>

#include <farc.hpp>

#ifdef ANYDIVA_KKD_AES_NI
// 上游在运行时查询此标志。仅单独编译的 x86 实现引用它。
bool cpu_caps_aes_ni = __builtin_cpu_supports("aes");
#endif

namespace {
// 以下小写接口由锁定的 KKdLib 读取代码调用，限制在这个翻译单元内。
uint32_t load_reverse_endianness_uint32_t(const void* p) {
  const auto* b = static_cast<const uint8_t*>(p);
  return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 |
         b[3];
}

class stream {
 public:
  explicit stream(std::istream& input, size_t directory_bytes = 0)
      : input_(input), directory_bytes_(directory_bytes) {}

  bool check_null() const { return !input_; }

  // KKdLib 的扩展目录已跳过 8 字节标志，分配时需与第一次检查的长度吻合。
  void check_directory(size_t bytes, farc_signature magic, bool ft) const {
    const bool extended = magic == FARC_FARC;
    const auto prefix = extended ? 8u : 0u;
    if (directory_bytes_ < prefix || bytes != directory_bytes_ - prefix ||
        (extended && bytes < 12) || (ft && (bytes < 32 || bytes % 16)))
      throw std::runtime_error("Invalid FARC directory size");
  }

  void set_position(size_t offset, int origin) {
    if (origin != SEEK_SET ||
        !input_.seekg(static_cast<std::streamoff>(offset)))
      throw std::runtime_error("Invalid FARC offset");
  }

  void read(void* dest, size_t bytes) {
    if (!input_.read(static_cast<char*>(dest),
                     static_cast<std::streamsize>(bytes)))
      throw std::runtime_error("Truncated FARC data");
  }

  uint32_t read_uint32_t() {
    uint32_t value;
    read(&value, sizeof(value));
    return value;
  }

  uint32_t read_uint32_t_reverse_endianness(bool big_endian) {
    auto value = read_uint32_t();
    return big_endian ? load_reverse_endianness_uint32_t(&value) : value;
  }

 private:
  std::istream& input_;
  size_t directory_bytes_;
};

// 上游目录扫描以 NUL 为结束标记。扫描前先证明名称、尾部记录和数量均在目录内。
void CheckDirectory(const uint8_t* pos, const uint8_t* start, size_t bytes,
                    size_t stride, size_t count = 0) {
  const auto* end = start + bytes;
  if (pos > end || !stride || stride > bytes || count > 65536)
    throw std::runtime_error("Invalid FARC directory dimensions");
  size_t seen = 0;
  while (pos < end && (!count || seen < count)) {
    const auto* zero = std::find(pos, end, 0);
    if (zero == pos || zero == end || zero - pos > 4096 ||
        static_cast<size_t>(end - zero) <= stride || ++seen > 65536)
      throw std::runtime_error("Invalid FARC directory entry");
    pos = zero + 1 + stride;
  }
  if (count && seen != count)
    throw std::runtime_error("Incomplete FARC directory");
}

size_t align_val(size_t value, size_t alignment) {
  if (!alignment || alignment > 4096 || (alignment & (alignment - 1)))
    throw std::runtime_error("Invalid FARC alignment");
  return (value + alignment - 1) & ~(alignment - 1);
}

// farc_file 由上游析构，成员缓冲必须用 malloc 分配。
void* force_malloc(size_t bytes) {
  if (auto* result = std::malloc(bytes))
    return result;
  throw std::bad_alloc();
}

void free_def(void*& p) {
  std::free(p);
  p = nullptr;
}

namespace deflate {
enum mode { MODE_GZIP };

// 只允许解出目录声明的字节数，禁止在失败时递归扩大输出缓冲。
void decompress(const void* src, size_t stored, void*& dest, size_t size,
                mode) {
  std::unique_ptr<libdeflate_decompressor,
                  decltype(&libdeflate_free_decompressor)>
      decoder(libdeflate_alloc_decompressor(), &libdeflate_free_decompressor);
  if (!decoder)
    throw std::bad_alloc();
  dest = force_malloc(size);
  if (libdeflate_gzip_decompress(decoder.get(), src, stored, dest, size,
                                 nullptr) != LIBDEFLATE_SUCCESS)
    throw std::runtime_error("Invalid FARC gzip member");
}
}  // namespace deflate

bool SameName(std::string_view a, std::string_view b) {
  auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; };
  return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                    [&](char x, char y) { return fold(x) == fold(y); });
}
}  // namespace

// 由 cmake/KkdLib.cmake 从固定版本生成，仅包含构造、目录和单成员读取。
#include <farc_reader.inc>

namespace anydiva {
void ReadKkdDirectory(farc& archive, std::istream& input,
                      std::size_t directory_bytes) {
  stream source(input, directory_bytes);
  if (farc_read_header(&archive, source))
    throw std::runtime_error("Invalid FARC directory");
  for (const auto& file : archive.files)
    if (file.offset < directory_bytes + 8)
      throw std::runtime_error("FARC member overlaps directory");
}

std::vector<std::uint8_t> ReadKkdMember(farc& archive, std::istream& input,
                                        std::string_view name,
                                        std::uintmax_t length,
                                        std::size_t limit) {
  for (auto& file : archive.files) {
    if (!SameName(file.name, name))
      continue;
    if (!file.size || file.size > limit || file.size_compressed > limit ||
        (file.compressed && !file.size_compressed))
      throw std::runtime_error("Invalid FARC member size");
    size_t stored = file.compressed ? file.size_compressed : file.size;
    if (file.encrypted) {
      stored =
          align_val(align_val(file.size_compressed, 16), archive.alignment);
      const auto prefix = archive.ft ? 16u : 0u;
      if (stored <= prefix || (!file.compressed && file.size > stored - prefix))
        throw std::runtime_error("Invalid FARC storage size");
    }
    if (file.offset > length || stored > length - file.offset)
      throw std::runtime_error("Truncated FARC member");
    stream source(input);
    farc_unpack_file(&archive, source, &file, false, nullptr, 0);
    if (!file.data)
      break;
    const auto* bytes = static_cast<const uint8_t*>(file.data);
    return {bytes, bytes + file.size};
  }
  throw std::runtime_error("Missing FARC member");
}
}  // namespace anydiva
