#include "resources/cpk_index.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "platform/sha256.h"
#include "resources/cp932.h"

namespace {
using anydiva::CpkHeader;
using anydiva::ParseCpkHeader;
using anydiva::ParseCpkToc;
using Bytes = std::vector<std::uint8_t>;
using std::size_t;
using std::uint64_t;

constexpr uint64_t kToc = 2048;
constexpr uint64_t kContent = 8192;
constexpr uint64_t kLast = (uint64_t{1} << 32) + 8192;
constexpr uint64_t kEnd = kLast + 32;
constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
int checks = 0;

void Check(bool condition, const char* reason) {
  if (!condition)
    throw std::runtime_error(reason);
  ++checks;
}

template <class Fn>
void Reject(Fn fn, const char* reason) {
  try {
    fn();
  } catch (const std::runtime_error&) {
    ++checks;
    return;
  }
  throw std::runtime_error(reason);
}

// 全部输入都是手工构造的明文 @UTF 表，数字按大端写入，不依赖磁盘或原始包。
void Set(Bytes& bytes, size_t pos, unsigned width, uint64_t value) {
  for (unsigned i = 0; i < width; ++i)
    bytes.at(pos + width - 1 - i) = std::uint8_t(value >> (i * 8));
}

void Append(Bytes& bytes, unsigned width, uint64_t value) {
  auto pos = bytes.size();
  bytes.resize(pos + width);
  Set(bytes, pos, width, value);
}

struct Table {
  Bytes descriptors, rows;
  Bytes strings{0};
  unsigned columns{};
  size_t title = AddText("Sample");

  size_t AddText(std::string_view text) {
    const auto pos = strings.size();
    strings.insert(strings.end(), text.begin(), text.end());
    strings.push_back(0);
    return pos;
  }

  // 列名可在字符串池中重复使用，实际列键必须唯一。
  void Field(std::uint8_t flags, std::string_view key, unsigned width = 0,
             uint64_t value = 0) {
    ++columns;
    descriptors.push_back(flags);
    Append(descriptors, 4, AddText(key));
    Append(descriptors, width, value);
  }

  Bytes Finish(unsigned count, unsigned stride) const {
    Bytes bytes(32);
    Set(bytes, 0, 4, 0x40555446);
    bytes[9] = 1;
    Set(bytes, 10, 2, 24 + descriptors.size());
    Set(bytes, 12, 4, 24 + descriptors.size() + rows.size());
    Set(bytes, 20, 4, title);
    Set(bytes, 24, 2, columns);
    Set(bytes, 26, 2, stride);
    Set(bytes, 28, 4, count);
    for (auto data : {&descriptors, &rows, &strings})
      bytes.insert(bytes.end(), data->begin(), data->end());
    Set(bytes, 16, 4, bytes.size() - 8);
    Set(bytes, 4, 4, bytes.size() - 8);
    return bytes;
  }
};

// 头记录全是常量，行宽是零。文件数量和偏移分别为 32 位和 64 位。
Bytes Header(uint64_t blob = 0) {
  Table t;
  t.Field(0x36, "ContentOffset", 8, kContent);
  t.Field(0x36, "ContentSize", 8, kEnd - kContent);
  t.Field(0x36, "TocOffset", 8, kToc);
  t.Field(0x36, "TocSize", 8, 512);
  t.Field(0x34, "Files", 4, 2);
  t.Field(0x32, "Align", 2, 2048);
  if (blob)
    t.Field(0x3b, "Ignored", 8, blob);
  auto bytes = t.Finish(1, 0);
  if (blob) {
    Append(bytes, 4, 0x55443322);
    Set(bytes, 4, 4, bytes.size() - 8);
  }
  return bytes;
}

// 物理顺序反转，行末故意多两个填充字节。空 UserString 和常量目录不占行宽。
Bytes Toc(std::string_view dir = "rom\\script",
          std::string_view file = "a.dsc",
          std::string_view first = "B.dsc") {
  Table t;
  t.Field(0x3a, "DirName", 4, t.AddText(dir));
  t.Field(0x5a, "FileName");
  t.Field(0x54, "FileSize");
  t.Field(0x54, "ExtractSize");
  t.Field(0x56, "FileOffset");
  t.Field(0x54, "ID");
  t.Field(0x1a, "UserString");
  auto row = [&](std::string_view name, unsigned size, unsigned extract,
                 uint64_t offset, unsigned id) {
    Append(t.rows, 4, t.AddText(name));
    Append(t.rows, 4, size);
    Append(t.rows, 4, extract);
    Append(t.rows, 8, offset - kToc);
    Append(t.rows, 4, id);
    Append(t.rows, 2, 0xffff);
  };
  row(first, 32, 0, kLast, 1);
  row(file, 7, 13, kContent, 0);
  return t.Finish(2, 26);
}

void ValidTables() {
  auto raw = Header();
  raw.resize(2048, 0xff);
  const auto h = ParseCpkHeader(raw, kEnd);
  Check(h.toc_offset == kToc && h.toc_size == 512 && h.file_count == 2 &&
            h.content_offset == kContent && h.content_size == kEnd - kContent &&
            h.package_size == kEnd && h.alignment == 2048,
        "header or padding");
  auto data = Toc();
  data.resize(512 - 16, 0xff);
  auto entries = ParseCpkToc(data, h);
  Check(entries.size() == 2 && entries[0].name == "rom/script/B.dsc" &&
            entries[0].offset == kLast && entries[0].extract_size == 32 &&
            entries[0].size == 32,
        "large offset or zero extract fallback");
  // 两种区块位置都应以较早起点为基址，不能始终把相对值加到目录上。
  auto after = h;
  after.content_offset = kToc;
  after.content_size = kEnd - kToc;
  after.toc_offset = kLast + 2048;
  after.package_size = after.toc_offset + after.toc_size;
  Check(ParseCpkToc(data, after).at(0).offset == kLast,
        "directory after content");
  Check(entries[1].offset == kContent && entries[1].size == 7 &&
            entries[1].extract_size == 13 &&
            entries[1].name == "rom/script/a.dsc",
        "row stride, order or logical size");
  auto ascii = Toc("", "root.dsc");
  ascii[9] = 0;
  Check(ParseCpkToc(ascii, h)[1].name == "root.dsc",
        "root or legacy ASCII name");
  Check(ParseCpkToc(Toc("rom", "歌.dsc"), h)[1].name == "rom/歌.dsc",
        "UTF-8 file name");
  for (auto name : {"\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe3\x81", "\x80"})
    Reject([&] { ParseCpkToc(Toc("rom", name), h); }, "invalid UTF-8");
}

void LegacyNames() {
  const auto header = ParseCpkHeader(Header(), kEnd);
  auto name = [&](std::string_view dir, std::string_view file,
                  std::string_view first = "B.dsc") {
    auto toc = Toc(dir, file, first);
    toc[9] = 0;
    return ParseCpkToc(toc, header)[1].name;
  };
  Check(name("rom\\\x83\x5c\\sub", "\x83\x5c.dsc") == "rom/ソ/sub/ソ.dsc",
        "CP932 trail byte interpreted as path separator");
  Check(name("rom", "\x81\x60\x87\x40\xfa\x40\xa1\xdf.dsc") ==
            "rom/～①ⅰ｡ﾟ.dsc",
        "CP932 punctuation, extensions or halfwidth kana");
  Check(name("", "\xf0\x40\xf9\xfc") == "\ue000\ue757",
        "CP932 private use range");
  for (auto bad : {"\x81", "\x81\x7f", "\x81\xad", "\xfc\x4c", "\xa0",
                   "\xfd", "\xfe", "\xff", "\x83\x5c\\x", "\x83\x5c/x"})
    Reject([&] { name("rom", bad); }, "invalid CP932 file name");
  Reject([&] { name("\x83\x5c\\..", "a.dsc"); }, "unsafe CP932 directory");
  Reject([&] { name("rom", "\xee\xef.dsc", "\xfa\x40.dsc"); },
         "CP932 aliases collided after conversion");
}

// 独立基准使用 Python cp932 严格解码，按旧读取器规则排除 A0、FD..FF。
// 先列 256 个单字节，再按首字节和尾字节升序枚举 60 × 256 个组合。
// 每项存一个长度字节和 UTF-8 结果，拒绝的输入只存零。
void LegacyMapping() {
  std::string results;
  int accepted = 0;
  auto sample = [&](std::string_view input) {
    try {
      const auto value = anydiva::unicode::Cp932ToUtf8(input);
      results += static_cast<char>(value.size());
      results += value;
      ++accepted;
    } catch (const std::runtime_error&) {
      results += '\0';
    }
  };
  for (int byte = 0; byte <= 255; ++byte) {
    const char single = static_cast<char>(byte);
    sample({&single, 1});
  }
  for (int lead = 0x81; lead <= 0xfc; ++lead) {
    if (lead >= 0xa0 && lead < 0xe0)
      continue;
    for (int trail = 0; trail <= 255; ++trail) {
      const char pair[] = {static_cast<char>(lead), static_cast<char>(trail)};
      sample({pair, 2});
    }
  }
  Check(accepted == 9796 && anydiva::Sha256::Digest(results) ==
            "672d7303f2a4e8ff5c141ed3b8f40838e112809c51382f97a3f9c6486a633ca4",
        "CP932 mapping or error handling changed");
}

// 所有截断位置都应安全失败。表头声称的行和池位置仅能引用声明长度内的字节。
void TableBounds() {
  const auto header = Header();
  const auto h = ParseCpkHeader(header, kEnd);
  const auto toc = Toc();
  for (size_t n = 0; n < header.size(); ++n)
    Reject([&] { ParseCpkHeader(std::span(header).first(n), kEnd); },
           "short header");
  for (size_t n = 0; n < toc.size(); ++n)
    Reject([&] { ParseCpkToc(std::span(toc).first(n), h); }, "short TOC");
  auto invalid = [&](size_t offset, unsigned width, uint64_t value) {
    auto bad = toc;
    Set(bad, offset, width, value);
    Reject([&] { ParseCpkToc(bad, h); }, "accepted malformed TOC table");
  };
  invalid(0, 4, 0);
  invalid(4, 4, kMax);
  invalid(8, 1, 1);
  invalid(9, 1, 2);
  invalid(10, 2, 25);
  invalid(12, 4, 24);
  invalid(16, 4, kMax);
  invalid(20, 4, 90000);
  invalid(24, 2, 0);
  invalid(26, 2, 23);
  invalid(28, 4, kMax);
  invalid(32, 1, 0xba);
  invalid(32, 1, 0x3f);
  invalid(33, 4, 0);
  invalid(37, 4, 9999);
  invalid(42, 4, toc.at(36));
  invalid(46, 1, 0x55);
  invalid(toc.size() - 1, 1, 'x');

  auto padded = toc;
  padded.back() = 'x';
  padded.push_back(0);
  Reject([&] { ParseCpkToc(padded, h); }, "NUL in outer padding");
  Check(ParseCpkHeader(Header(4), kEnd).file_count == 2, "valid constant blob");
  Reject([&] { ParseCpkHeader(Header(5), kEnd); }, "blob past table end");
  Reject([&] { ParseCpkHeader(Header((uint64_t{1} << 32) + 4), kEnd); },
         "blob range out of bounds");
}

void FileBounds() {
  const auto h = ParseCpkHeader(Header(), kEnd);
  Reject([&] { ParseCpkHeader(Header(), kEnd - 1); }, "content past EOF");
  auto bad_header = [&](CpkHeader changed) {
    Reject([&] { ParseCpkToc(Toc(), changed); }, "invalid header constraints");
  };
  auto bad = h;
  bad.toc_size = 32;
  bad_header(bad);
  bad = h;
  bad.toc_offset = kContent;
  bad_header(bad);
  bad = h;
  bad.content_size = kMax;
  bad_header(bad);
  bad = h;
  bad.file_count = 1;
  bad_header(bad);
  bad = h;
  bad.alignment = 0;
  bad_header(bad);
  auto first = Toc();
  const auto row = 8u + first.at(10) * 256u + first.at(11);
  auto extent = [&](uint64_t offset, unsigned size) {
    auto damaged = first;
    Set(damaged, row + 4, 4, size);
    Set(damaged, row + 12, 8, offset);
    Reject([&] { ParseCpkToc(damaged, h); }, "invalid member extent");
  };
  extent(kLast - kToc, 33);
  extent(kMax, 1);
  extent(0, 1);
  extent(kContent - kToc, 1);
  extent(kContent - kToc + 4097, 1);
  for (auto dir : {"/abs", "x/../y", "c:", ".", "x//y"})
    Reject([&] { ParseCpkToc(Toc(dir), h); }, "unsafe directory");
  for (auto name : {"", "b.DSC", "a/b", "a\\b", "b.dsc:part", "\xc0\x80"})
    Reject([&] { ParseCpkToc(Toc("rom", name), h); },
           "unsafe or duplicate file");
}

}  // namespace

int main() {
  try {
    ValidTables();
    LegacyNames();
    LegacyMapping();
    TableBounds();
    FileBounds();
    std::cout << "Plain @UTF CPK index: " << checks << " checks passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
