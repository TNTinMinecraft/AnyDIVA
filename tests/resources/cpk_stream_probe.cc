#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <latch>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "resources/cpk_reader.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// bcrypt.h 依赖 Windows SDK 已定义的句柄类型。
#include <bcrypt.h>

namespace {
namespace fs = std::filesystem;
using anydiva::CpkReader;
using std::string;
using std::string_view;
using std::uint64_t;

void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 对每条成员流创建独立摘要上下文。Windows CNG 负责算法和工作区分配。
class Sha256 {
 public:
  Sha256() {
    Require(BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM,
                                        nullptr, 0) >= 0,
            "BCryptOpenAlgorithmProvider failed");
    if (BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) {
      BCryptCloseAlgorithmProvider(algorithm_, 0);
      throw std::runtime_error("BCryptCreateHash failed");
    }
  }

  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;

  ~Sha256() {
    BCryptDestroyHash(hash_);
    BCryptCloseAlgorithmProvider(algorithm_, 0);
  }

  void Append(char* data, std::size_t bytes) {
    Require(BCryptHashData(hash_, reinterpret_cast<PUCHAR>(data),
                           static_cast<ULONG>(bytes), 0) >= 0,
            "BCryptHashData failed");
  }

  string Finish() {
    std::array<unsigned char, 32> digest{};
    Require(BCryptFinishHash(hash_, digest.data(), digest.size(), 0) >= 0,
            "BCryptFinishHash failed");
    constexpr char kHex[] = "0123456789abcdef";
    string text;
    for (unsigned b : digest) {
      text += kHex[b >> 4];
      text += kHex[b & 15];
    }
    return text;
  }

 private:
  BCRYPT_ALG_HANDLE algorithm_{};
  BCRYPT_HASH_HANDLE hash_{};
};

struct Reference {
  uint64_t row;
  string name;
  uint64_t size;
  string hash;
};

using Packages = std::map<string, std::vector<Reference>>;

// entries.csv 是单行记录；引号内的逗号不能截断物理文件名。
std::vector<string> Fields(string_view line) {
  if (line.ends_with('\r'))
    line.remove_suffix(1);
  std::vector<string> fields(1);
  bool quoted = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '"') {
      if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
        fields.back() += '"';
        ++i;
      } else {
        quoted = !quoted;
      }
    } else if (line[i] == ',' && !quoted) {
      fields.emplace_back();
    } else {
      fields.back() += line[i];
    }
  }
  Require(!quoted, "unterminated CSV field");
  return fields;
}

uint64_t Number(string_view text) {
  uint64_t value = 0;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, value);
  Require(result.ec == std::errc{} && result.ptr == end, "invalid CSV integer");
  return value;
}

// 只归一化分隔符。物理名称保留大小写，不经过逻辑 ROM 优先级选择。
string Physical(string name) {
  std::replace(name.begin(), name.end(), '\\', '/');
  return name;
}

// 表中的物理长度可能包含对齐字节，预期 EOF 只使用 stream_bytes。
Packages Load(const fs::path& manifest) {
  std::ifstream in(manifest, std::ios::binary);
  string line;
  Require(bool(std::getline(in, line)), "cannot read entries.csv");
  if (line.starts_with("\xef\xbb\xbf"))
    line.erase(0, 3);
  const auto labels = Fields(line);
  auto column = [&](string_view name) {
    auto found = std::find(labels.begin(), labels.end(), name);
    Require(found != labels.end(), "missing entries.csv column");
    return found - labels.begin();
  };
  const auto package = column("package");
  const auto row = column("toc_row");
  const auto physical = column("physical");
  const auto bytes = column("stream_bytes");
  const auto sha = column("sha256");
  Packages packages;
  while (std::getline(in, line)) {
    auto record = Fields(line);
    Require(record.size() == labels.size(), "incomplete CSV record");
    const auto& file = record[package];
    Require(file.ends_with(".cpk") && file.find_first_of("/\\:") == file.npos &&
                file.find('\0') == file.npos,
            "invalid package name");
    Require(record[sha].size() == 64 && record[sha].find_first_not_of(
                                            "0123456789abcdef") == string::npos,
            "invalid SHA-256 field");
    packages[file].push_back({Number(record[row]), Physical(record[physical]),
                              Number(record[bytes]), record[sha]});
  }
  Require(in.eof() && !packages.empty(), "empty or unreadable CSV");
  return packages;
}

// 顺读时留存几个极小窗口，以独立的 seek 结果核对。窗口不写入报告。
struct Window {
  uint64_t start;
  std::array<char, 137> sample{};

  void Capture(uint64_t offset, const char* data, std::size_t count) {
    const auto begin = std::max(start, offset);
    const auto end = std::min(start + sample.size(), offset + count);
    if (begin < end)
      std::copy_n(data + (begin - offset), end - begin,
                  sample.data() + (begin - start));
  }
};

struct Result {
  uint64_t bytes = 0;
  string hash;
  int seeks = 0;
  bool seek_checked = false;
  bool seek_ok = false;

  bool Matches(const Reference& reference) const {
    return bytes == reference.size && hash == reference.hash && seek_ok;
  }
};

// 越过两侧边界必须失败，且清除错误后游标不能漂移。空成员也验证 EOF。
bool CheckBounds(std::istream& stream, uint64_t length) {
  const auto end = std::streampos(length);
  if (stream.tellg() != end || stream.seekg(-1, std::ios::beg))
    return false;
  stream.clear();
  if (stream.tellg() != end || stream.seekg(1, std::ios::end))
    return false;
  stream.clear();
  if (stream.tellg() != end || stream.peek() != std::char_traits<char>::eof())
    return false;
  stream.clear();
  if (length) {
    stream.seekg(-1, std::ios::cur);
    if (stream.tellg() != std::streampos(length - 1))
      return false;
    stream.seekg(1, std::ios::cur);
  }
  return stream.tellg() == end;
}

// 顺读只使用 128 KiB。保留游标已读的首字节单独计入摘要，续读前不得重新定位。
Result Read(std::streambuf* buffer, const Reference& reference,
            std::optional<char> first = {}) {
  Require(buffer != nullptr, "no member stream");
  std::istream stream(buffer);
  std::minstd_rand rng(static_cast<unsigned>(reference.row + 1));
  const auto length = reference.size;
  std::vector<Window> windows;
  if (length > 0) {
    windows.push_back({length > 53 ? length - 53 : 0});
    windows.push_back({rng() % length});
    if (length > 262144)
      windows.push_back({262144 - 31});
    windows.push_back({0});
  }
  Result result;
  Sha256 sha;
  if (first) {
    Require(stream.tellg() == std::streampos(1), "retained position changed");
    sha.Append(&*first, 1);
    for (auto& window : windows)
      window.Capture(0, &*first, 1);
    result.bytes = 1;
  }
  std::array<char, 128 * 1024> page;
  while (stream.read(page.data(), page.size()) || stream.gcount() > 0) {
    const auto n = static_cast<std::size_t>(stream.gcount());
    sha.Append(page.data(), n);
    for (auto& window : windows)
      window.Capture(result.bytes, page.data(), n);
    result.bytes += n;
  }
  Require(stream.eof() && !stream.bad(), "unexpected stream error");
  result.hash = sha.Finish();
  if (result.bytes != length)
    return result;
  stream.clear();
  result.seek_checked = true;
  if (!CheckBounds(stream, length))
    return result;
  for (const auto& window : windows) {
    if (result.seeks == 0)
      stream.seekg(-static_cast<std::streamoff>(length - window.start),
                   std::ios::end);
    else
      stream.seekg(static_cast<std::streamoff>(window.start), std::ios::beg);
    const auto n =
        std::min<uint64_t>(length - window.start, window.sample.size());
    decltype(window.sample) actual{};
    stream.read(actual.data(), static_cast<std::streamsize>(n));
    if (!stream || actual != window.sample ||
        stream.tellg() != std::streampos(window.start + n)) {
      return result;
    }
    ++result.seeks;
  }
  result.seek_ok = true;
  return result;
}

// 保留中等大小的活动游标跨越 reader 生命周期，避免为测试额外驻留大视频。
const Reference& CursorSample(const std::vector<Reference>& refs,
                              const Reference* exclude = nullptr) {
  const auto score = [exclude](const Reference& entry) -> uint64_t {
    if (&entry == exclude)
      return UINT64_MAX;
    constexpr uint64_t kTarget = 512 * 1024;
    const auto n = entry.size;
    return n > kTarget ? n - kTarget : kTarget - n;
  };
  return *std::min_element(refs.begin(), refs.end(),
                           [&](const Reference& a, const Reference& b) {
                             return score(a) < score(b);
                           });
}

struct Totals {
  uint64_t rows = 0, matched = 0, bytes = 0, seeks = 0;
  uint64_t extra = 0, duplicate = 0, concurrent = 0, retained = 0;
};

// 工作线程先访问另一成员的尾页，再回到开头核对全文。只在读取前同步，
// 避免任一流抛出异常时另一线程永远等不到下一次会合。
Result ReadPeer(const CpkReader& reader, const string& name,
                const Reference& peer, std::latch& start) {
  start.arrive_and_wait();
  auto cursor = reader.Open(name);
  Require(bool(cursor), "cannot open concurrent cursor");
  if (peer.size) {
    std::istream stream(cursor.get());
    stream.seekg(-1, std::ios::end);
    Require(stream.get() != std::char_traits<char>::eof(), "missing tail");
    Require(bool(stream.seekg(0, std::ios::beg)), "cannot rewind peer");
  }
  return Read(cursor.get(), peer);
}

// 在首次读取时固定一页，经过全包扫描及索引析构后再从原位置续读。
void CheckPackage(const fs::path& game, const string& package,
                  const std::vector<Reference>& refs, std::ostream& out,
                  Totals& totals) {
  const auto& sample = CursorSample(refs);
  const auto& peer = CursorSample(refs, &sample);
  std::unique_ptr<std::streambuf> retained;
  std::optional<char> first;
  const auto matched_before = totals.matched;
  {
    CpkReader reader(game / package);
    std::map<string, string> members;
    for (const auto& name : reader.Names())
      if (!members.emplace(Physical(name), name).second)
        ++totals.duplicate;
    if (const auto it = members.find(sample.name); it != members.end()) {
      retained = reader.Open(it->second);
      Require(bool(retained), "cannot open retained cursor");
      if (sample.size) {
        const auto byte = retained->sbumpc();
        Require(byte != std::char_traits<char>::eof(), "missing first byte");
        first = std::char_traits<char>::to_char_type(byte);
      }
    }
    const auto found = members.find(peer.name);
    const string peer_name = found != members.end() ? found->second : "";
    std::set<uint64_t> indices;
    for (const auto& ref : refs) {
      Require(indices.insert(ref.row).second, "duplicate reference TOC row");
      auto entry = members.extract(ref.name);
      const bool named = !entry.empty();
      bool size_ok = false, complete = false;
      uint64_t size = 0;
      Result result;
      if (named) {
        try {
          const auto& name = entry.mapped();
          std::latch start(2);
          std::future<Result> parallel;
          if (&ref == &sample && !peer_name.empty()) {
            parallel = std::async(std::launch::async, [&] {
              return ReadPeer(reader, peer_name, peer, start);
            });
            start.arrive_and_wait();
          }
          auto cursor = reader.Open(name);
          // 交替测试先取长度的冷路径和顺读到末页后缓存有效长度的路径。
          if (ref.row % 2 == 0)
            size = reader.Size(name);
          result = Read(cursor.get(), ref);
          if (ref.row % 2 != 0)
            size = reader.Size(name);
          size_ok = size == ref.size;
          if (parallel.valid() && parallel.get().Matches(peer))
            ++totals.concurrent;
          complete = true;
        } catch (const std::exception&) {
          std::cerr << package << " TOC " << ref.row << " read failed\n";
        }
      }
      const bool ok = complete && size_ok && result.Matches(ref);
      out << package << ',' << ref.row << ',' << named << ',' << ref.size << ','
          << size << ',' << result.bytes << ',' << ref.hash << ','
          << result.hash << ',' << result.seeks << ',' << result.seek_checked
          << ',' << result.seek_ok << ',' << ok << '\n';
      ++totals.rows;
      totals.bytes += result.bytes;
      totals.seeks += result.seeks;
      if (ok)
        ++totals.matched;
      if (totals.rows % 512 == 0)
        Require(bool(out.flush()), "report write failed");
    }
    totals.extra += members.size();
  }
  if (retained && Read(retained.get(), sample, first).Matches(sample))
    ++totals.retained;
  Require(bool(out.flush()), "report write failed");
  std::cout << package << " matched=" << totals.matched - matched_before << '/'
            << refs.size() << " total_bytes=" << totals.bytes << std::endl;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Require(argc == 4, "cpk_stream_probe gameRoot entries.csv new_report.csv");
    const auto packages = Load(argv[2]);
    Require(!fs::exists(argv[3]), "report file already exists");
    std::ofstream out(argv[3]);
    Require(bool(out), "cannot create report");
    out << "package,toc_row,name_match,expected_bytes,reported_size,read_bytes,"
           "expected_sha256,read_sha256,seeks,seek_checked,seek_ok,match\n";
    Totals totals;
    for (const auto& [package, refs] : packages)
      CheckPackage(argv[1], package, refs, out, totals);
    std::cout << "members=" << totals.rows << " matches=" << totals.matched
              << " bytes=" << totals.bytes << " seeks=" << totals.seeks
              << " extra=" << totals.extra << " duplicates=" << totals.duplicate
              << " concurrent=" << totals.concurrent
              << " retained=" << totals.retained
              << " packages=" << packages.size() << '\n';
    return totals.rows == totals.matched && !totals.extra &&
                   !totals.duplicate && totals.concurrent == packages.size() &&
                   totals.retained == packages.size()
               ? 0
               : 1;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
