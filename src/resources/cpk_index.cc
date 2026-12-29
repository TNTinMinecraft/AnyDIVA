#include "resources/cpk_index.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace anydiva {
namespace {

using Bytes = std::span<const std::uint8_t>;
using std::string;
using std::string_view;
using std::uint64_t;

constexpr std::size_t kBlockHeader = 16;
constexpr std::size_t kTableHeader = 32;
constexpr std::size_t kMaxTableBytes = 64 * 1024 * 1024;
constexpr std::size_t kMaxCells = 2'000'000;
constexpr std::uint8_t kU16 = 2, kU32 = 4, kU64 = 6, kText = 10, kBlob = 11;
constexpr std::array<unsigned, 13> kWidths{1, 1, 2, 2, 4, 4, 8,
                                           8, 4, 8, 4, 8, 16};

void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(string("CPK index: ") + message);
}

// 包内位置可能超过 4 GiB。先做减法再判断长度，不能先加出溢出的末地址。
bool Fits(uint64_t offset, uint64_t length, uint64_t limit) {
  return offset <= limit && length <= limit - offset;
}

// 外层块头不在本解析器的输入中。@UTF 的数值全部按大端逐字节读取。
uint64_t Big(Bytes bytes, std::size_t at, unsigned width) {
  Require(width <= 8 && Fits(at, width, bytes.size()), "truncated integer");
  uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i)
    value = (value << 8) | bytes[at + i];
  return value;
}

// 本机目录全部是 ASCII。非 ASCII 的旧式目录要先按 932 转码，避免把双字节字符
// 中的 0x5C 当成反斜杠。UTF-8 路径同样先验证编码，再进行路径检查。
string DecodeText(string_view text, bool utf8) {
  if (std::all_of(text.begin(), text.end(),
                  [](unsigned char c) { return c < 128; }))
    return string(text);
#ifdef _WIN32
  const auto code = utf8 ? CP_UTF8 : 932u;
  std::wstring wide(text.size(), L'\0');
  const auto count =
      MultiByteToWideChar(code, MB_ERR_INVALID_CHARS, text.data(),
                          int(text.size()), wide.data(), int(wide.size()));
  Require(count > 0, "invalid text encoding");
  if (utf8)
    return string(text);
  string result(3 * static_cast<std::size_t>(count), '\0');
  const auto size =
      WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), count,
                          result.data(), int(result.size()), nullptr, nullptr);
  Require(size > 0, "invalid Shift-JIS string");
  result.resize(static_cast<std::size_t>(size));
  return result;
#else
  Require(utf8, "non-ASCII Shift-JIS names require Windows");
  for (std::size_t i = 0; i < text.size();) {
    const auto first = static_cast<unsigned char>(text[i++]);
    if (first < 128)
      continue;
    Require(first >= 0xc2 && first <= 0xf4, "invalid UTF-8 lead");
    const unsigned extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    Require(extra <= text.size() - i, "short UTF-8 sequence");
    const auto second = static_cast<unsigned char>(text[i]);
    Require(!((first == 0xe0 && second < 0xa0) ||
              (first == 0xed && second >= 0xa0) ||
              (first == 0xf0 && second < 0x90) ||
              (first == 0xf4 && second >= 0x90)),
            "invalid UTF-8 scalar");
    for (unsigned n = 0; n < extra; ++n)
      Require((text[i++] & 0xc0) == 0x80, "invalid UTF-8 continuation");
  }
  return string(text);
#endif
}

// 只借用本次调用的字节。列描述符解析一次，常量和逐行值各自记录首字节的偏移。
// 空列用位置 0 表示，不占行宽，也不在堆上展开整张单元格矩阵。
class UtfTable {
 public:
  struct Column {
    unsigned type{};
    std::size_t position{};
    bool per_row{};
  };

  explicit UtfTable(Bytes input) {
    Require(input.size() >= kTableHeader &&
                std::memcmp(input.data(), "@UTF", 4) == 0,
            "expected a plain @UTF table");
    // 行、字符串池、二进制池和表尾都以 @UTF + 8 为基址。外层填充不属于任何池。
    constexpr std::size_t base = 8;
    const auto size = Big(input, 4, 4);
    Require(size >= kTableHeader - base && size <= kMaxTableBytes - base &&
                size <= input.size() - base,
            "bad @UTF length");
    bytes_ = input.first(base + size);
    Require(bytes_[8] == 0 && bytes_[9] <= 1, "unsupported @UTF encoding");
    utf8_ = bytes_[9] == 1;
    const auto rows = base + Big(bytes_, 10, 2);
    const auto strings = base + Big(bytes_, 12, 4);
    const auto blobs = base + Big(bytes_, 16, 4);
    Require(kTableHeader <= rows && rows <= strings && strings <= blobs &&
                blobs <= bytes_.size(),
            "bad @UTF pool order");
    strings_ = bytes_.subspan(strings, blobs - strings);
    blobs_ = bytes_.subspan(blobs);
    const auto columns = Big(bytes_, 24, 2);
    stride_ = Big(bytes_, 26, 2);
    count_ = Big(bytes_, 28, 4);
    Require(columns && columns * count_ <= kMaxCells &&
                count_ * uint64_t(stride_) <= strings - rows,
            "bad @UTF row bounds");
    String(Big(bytes_, 20, 4));
    ReadColumns(columns, rows);
  }

  std::size_t Count() const { return count_; }

  std::size_t Size() const { return bytes_.size(); }

  // 按名称和原始类型选列。不要把邻近的大小、编号或带符号字段解释成文件偏移。
  Column Get(string_view key, unsigned type) const {
    auto it = named_.find(key);
    if (it == named_.end() || it->second.type != type)
      throw std::runtime_error("CPK index: missing or invalid " + string(key));
    return it->second;
  }

  uint64_t Value(Column column, std::size_t row = 0) const {
    Require(row < count_, "bad @UTF row index");
    if (!column.position)
      return 0;
    const auto offset = column.position + (column.per_row ? row * stride_ : 0);
    return Big(bytes_, offset, kWidths[column.type]);
  }

  string Text(Column column, std::size_t row) const {
    return DecodeText(String(Value(column, row)), utf8_);
  }

 private:
  // 0 和全 1 在普通文本字段中分别为缺省空串和空引用，文件名稍后仍须非空。
  string_view String(uint64_t offset) const {
    if (!offset || offset == 0xffffffffu)
      return {};
    Require(offset < strings_.size(), "string outside @UTF pool");
    const auto* first = reinterpret_cast<const char*>(strings_.data() + offset);
    const auto* end = static_cast<const char*>(std::memchr(
        first, 0, std::min<std::size_t>(strings_.size() - offset, 32768)));
    Require(end != nullptr, "unterminated or oversized @UTF string");
    return {first, static_cast<std::size_t>(end - first)};
  }

  // 未使用的字符串或二进制列也必须落在本表的相应池内。零长度二进制值不解引用。
  void ValidateReference(unsigned type, std::size_t pos) const {
    const auto offset = Big(bytes_, pos, 4);
    if (type == kText) {
      String(offset);
    } else {
      const auto length = Big(bytes_, pos + 4, 4);
      Require(!length || Fits(offset, length, blobs_.size()),
              "blob outside @UTF pool");
    }
  }

  // 0x10 有名称、0x20 有常量、0x40 有逐行数据。常量优先，行尾允许保留填充。
  void ReadColumns(std::size_t columns, std::size_t rows) {
    std::size_t pos = kTableHeader, used = 0;
    for (std::size_t i = 0; i < columns; ++i) {
      Require(pos < rows, "truncated @UTF descriptor");
      const auto flags = bytes_[pos++];
      Column col{unsigned(flags & 15)};
      Require(!(flags & 0x80) && col.type < kWidths.size(),
              "unsupported @UTF column");
      const auto width = kWidths[col.type];
      string_view key;
      if (flags & 0x10) {
        Require(Fits(pos, 4, rows), "truncated @UTF column name");
        key = String(Big(bytes_, pos, 4));
        Require(!key.empty(), "empty @UTF column name");
        pos += 4;
      }
      if (flags & 0x20) {
        Require(Fits(pos, width, rows), "constant crosses @UTF descriptor");
        col.position = pos;
        pos += width;
      } else if (flags & 0x40) {
        Require(Fits(used, width, stride_), "column crosses @UTF row");
        col.per_row = true;
        col.position = rows + used;
        used += width;
      }
      if (col.position && (col.type == kText || col.type == kBlob)) {
        const auto n = col.per_row ? count_ : 1;
        for (std::size_t row = 0; row < n; ++row)
          ValidateReference(col.type, col.position + row * stride_);
      }
      if (!key.empty())
        Require(named_.emplace(key, col).second, "duplicate @UTF column");
    }
  }

  Bytes bytes_, strings_, blobs_;
  std::size_t count_{}, stride_{};
  bool utf8_{};
  std::map<string_view, Column, std::less<>> named_;
};

// 允许 TOC 在内容区之前或之后。两个区间都要落在包内，且不得压住头块或彼此重叠。
void CheckHeader(const CpkHeader& h, std::size_t first_block) {
  Require(h.alignment && h.toc_offset % h.alignment == 0 &&
              h.content_offset % h.alignment == 0,
          "invalid CPK alignment");
  Require(h.file_count <= kMaxCells / 5, "too many CPK entries");
  Require(h.toc_offset >= first_block &&
              h.toc_size >= kBlockHeader + kTableHeader &&
              h.toc_size <= kBlockHeader + kMaxTableBytes &&
              Fits(h.toc_offset, h.toc_size, h.package_size),
          "bad TOC extent");
  Require(h.content_offset >= first_block &&
              Fits(h.content_offset, h.content_size, h.package_size),
          "bad content extent");
  Require(h.toc_offset + h.toc_size <= h.content_offset ||
              h.content_offset + h.content_size <= h.toc_offset,
          "TOC overlaps content");
}

// 目录和文件名分列。只接受相对路径，禁止绝对路径、空段、父目录和数据流。
string MemberName(string dir, string file) {
  std::replace(dir.begin(), dir.end(), '\\', '/');
  Require(!file.empty() && file.find_first_of("/\\") == string::npos,
          "invalid CPK file name");
  if (!dir.empty())
    dir += '/';
  dir += file;
  string_view rest(dir);
  for (;;) {
    const auto split = rest.find('/');
    const auto part = rest.substr(0, split);
    Require(!part.empty() && part.back() != '.' && part.back() != ' ' &&
                part.find_first_of("<>:\"|?*") == part.npos &&
                std::none_of(part.begin(), part.end(),
                             [](unsigned char c) { return c < 32; }),
            "unsafe CPK path");
    if (split == rest.npos)
      return dir;
    rest.remove_prefix(split + 1);
  }
}

}  // namespace

CpkHeader ParseCpkHeader(Bytes utf, uint64_t package_size) {
  const UtfTable table(utf);
  Require(table.Count() == 1 && table.Size() <= 2048 - kBlockHeader,
          "invalid CPK header table");
  const auto number = [&](string_view name, unsigned type) {
    return table.Value(table.Get(name, type));
  };
  CpkHeader h;
  h.toc_offset = number("TocOffset", kU64);
  h.toc_size = number("TocSize", kU64);
  h.content_offset = number("ContentOffset", kU64);
  h.content_size = number("ContentSize", kU64);
  h.package_size = package_size;
  h.file_count = static_cast<std::uint32_t>(number("Files", kU32));
  h.alignment = static_cast<std::uint32_t>(number("Align", kU16));
  CheckHeader(h, kBlockHeader + table.Size());
  return h;
}

std::vector<CpkEntry> ParseCpkToc(Bytes utf, const CpkHeader& h) {
  CheckHeader(h, kBlockHeader + kTableHeader);
  const UtfTable table(utf);
  Require(table.Size() <= h.toc_size - kBlockHeader &&
              table.Count() == h.file_count,
          "TOC length or entry count mismatch");
  const auto dir = table.Get("DirName", kText);
  const auto file = table.Get("FileName", kText);
  const auto stored = table.Get("FileSize", kU32);
  const auto unpacked = table.Get("ExtractSize", kU32);
  const auto relative = table.Get("FileOffset", kU64);
  const auto origin = std::min(h.toc_offset, h.content_offset);
  const auto end = h.content_offset + h.content_size;
  std::vector<CpkEntry> entries;
  std::vector<std::pair<uint64_t, uint64_t>> extents;
  std::set<string> names;
  entries.reserve(table.Count());
  extents.reserve(table.Count());
  std::size_t name_bytes = 0;
  for (std::size_t row = 0; row < table.Count(); ++row) {
    CpkEntry entry;
    entry.name = MemberName(table.Text(dir, row), table.Text(file, row));
    name_bytes += entry.name.size();
    Require(name_bytes <= kMaxTableBytes, "CPK name budget exceeded");
    auto key = entry.name;
    for (char& c : key)
      if (c >= 'a' && c <= 'z')
        c -= 'a' - 'A';
    Require(names.insert(std::move(key)).second, "duplicate CPK path");

    // FileOffset 使用较早的区块为基址，与本机 7A7A0A 加 0x800 的结果一致。
    // 在加法之前约束相对偏移，文件大小仍按磁盘列校验。
    const auto offset = table.Value(relative, row);
    Require(offset <= end - origin, "CPK file offset overflow");
    entry.offset = origin + offset;
    entry.size = table.Value(stored, row);
    entry.extract_size = table.Value(unpacked, row);
    if (!entry.extract_size)
      entry.extract_size = entry.size;
    Require(entry.offset >= h.content_offset &&
                entry.offset % h.alignment == 0 &&
                Fits(entry.offset, entry.size, end),
            "bad CPK file extent");
    if (entry.size)
      extents.emplace_back(entry.offset, entry.offset + entry.size);
    entries.push_back(std::move(entry));
  }

  // TOC 按名称而非物理起点排序。只重排范围副本以检测重叠，保留原始行号。
  std::sort(extents.begin(), extents.end());
  for (std::size_t i = 1; i < extents.size(); ++i)
    Require(extents[i - 1].second <= extents[i].first, "overlapping CPK files");
  return entries;
}

}  // namespace anydiva
