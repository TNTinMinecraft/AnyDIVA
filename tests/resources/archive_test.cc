#include "resources/archive.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <zlib.h>

#include "resources/asset_io.h"

namespace fs = std::filesystem;
using namespace anydiva;

namespace {
using Bytes = std::vector<uint8_t>;

// 让 CTest 在 Release 模式下也按实际读取结果执行断言。
void Require(bool value, const char* error) {
  if (!value)
    throw std::runtime_error(error);
}

// 每个夹具独占一个带非 ASCII 字符的临时文件。写完关闭后再交给读取器。
struct TempFile {
  fs::path root;
  fs::path file;

  TempFile() {
    const auto stamp = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    root = fs::temp_directory_path() / ("anydiva-archive-" + stamp);
    Require(fs::create_directory(root), "Archive fixture directory");
    fs::create_directory(root / "rom");
    file = root / "rom" / u8"舞台🎵.farc";
  }

  ~TempFile() {
    std::error_code ec;
    fs::remove(file, ec);
    fs::remove(root / "rom", ec);
    fs::remove(root, ec);
  }

  void Save(const Bytes& bank) const {
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bank.data()), bank.size());
    out.close();
    Require(out.good(), "Test file write");
  }

  bool Rejects(std::string_view name) const {
    try {
      ArchiveRead(file, name);
    } catch (const std::runtime_error&) {
      return true;
    }
    return false;
  }
};

// FArC 的压缩成员带 gzip 头、CRC 和原长，不能使用普通 zlib 数据流。
Bytes Gzip(Bytes input) {
  Bytes encoded(compressBound(input.size()) + 32);
  z_stream stream{};
  Require(deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                       MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK,
          "Gzip initialization");
  stream.next_in = input.data();
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = encoded.data();
  stream.avail_out = static_cast<uInt>(encoded.size());
  const auto status = deflate(&stream, Z_FINISH);
  const auto written = stream.total_out;
  const auto closed = deflateEnd(&stream);
  Require(status == Z_STREAM_END && closed == Z_OK, "Gzip encoding");
  encoded.resize(written);
  return encoded;
}

// 两种短目录都按原始顺序列出成员。FArC 的原长为零时该成员仍为直存。
void ShortDirectory(bool compressed) {
  TempFile tmp;
  const std::vector<std::string> names{"z.Bin", "A.TEX"};
  const Bytes first{4, 0, 255, 6};
  Bytes second(256, 0x5a);
  second.back() = 0;
  const Bytes stored = compressed ? Gzip(second) : second;
  const std::string_view magic = compressed ? "FArC" : "FArc";
  Bytes bank(magic.begin(), magic.end());
  auto put = [&](uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8)
      bank.push_back(uint8_t(value >> shift));
  };
  const unsigned stride = compressed ? 12 : 8;
  const auto start = 12 + names[0].size() + names[1].size() + 2 + 2 * stride;
  put(start - 8);
  put(1);
  auto entry = [&](const std::string& name, unsigned offset, unsigned size,
                   unsigned original) {
    bank.insert(bank.end(), name.begin(), name.end());
    bank.push_back(0);
    put(offset);
    put(size);
    if (compressed)
      put(original);
  };
  entry(names[0], start, first.size(), 0);
  entry(names[1], start + first.size(), stored.size(), second.size());
  Require(bank.size() == start, "Short directory layout");
  bank.insert(bank.end(), first.begin(), first.end());
  bank.insert(bank.end(), stored.begin(), stored.end());
  tmp.Save(bank);
  Require(ArchiveNames(tmp.file) == names, "Short directory order or case");
  Require(ArchiveRead(tmp.file, "Z.bIN") == first, "First stored member");
  Require(ArchiveRead(tmp.file, "a.tex") == second, "Second member contents");
  Require(tmp.Rejects("unknown"), "Missing short-directory member accepted");
  // 挂载路径并不存在于磁盘，第二次按名称查找时也必须复用挂载的只读流。
  const auto mount = MountAssets(tmp.root, {.mods = false});
  const auto path = mount->Root() / tmp.file.filename();
  Require(IsMountedAsset(path) && !fs::exists(path) &&
              ArchiveNames(path) == names &&
              ArchiveRead(path, names[1]) == second &&
              ArchiveRead(path, names[0]) == first,
          "Mounted archive reopened as a physical path");

  if (compressed) {
    // 仅破坏第二项的 gzip 校验值。枚举和读取第一项不应尝试解压它。
    bank[bank.size() - 8] ^= 1;
    tmp.Save(bank);
    Require(ArchiveNames(tmp.file) == names &&
                ArchiveRead(tmp.file, names[0]) == first,
            "Corrupt sibling prevented an independent read");
    Require(tmp.Rejects(names[1]), "Invalid gzip CRC accepted");
    bank[bank.size() - 8] ^= 1;
    // 有效 gzip 解出 256 字节，但目录宣称 257 字节。
    bank[start - 1] = 1;
    tmp.Save(bank);
    Require(tmp.Rejects(names[1]), "Invalid decompressed size accepted");
    bank[start - 1] = 0;
  }
  bank.pop_back();
  tmp.Save(bank);
  Require(tmp.Rejects(names[1]), "Truncated second member accepted");
  std::fill(bank.begin() + 12, bank.begin() + start, 'X');
  tmp.Save(bank);
  Require(tmp.Rejects(names[0]), "Unterminated directory name accepted");
  bank.resize(start - 1);
  tmp.Save(bank);
  Require(tmp.Rejects(names[0]), "Truncated short directory accepted");
}

// 临时构造一个未压缩成员，不依赖外部档案。仅截断测试文件，不更改挂载的 ROM。
void Fixture() {
  TempFile tmp;
  Bytes bank{'F', 'A', 'R', 'C'};
  auto put = [&](uint32_t v) {
    for (int i = 24; i >= 0; i -= 8)
      bank.push_back(uint8_t(v >> i));
  };
  put(46);
  put(2);
  put(0);
  put(16);
  put(1);
  put(1);
  put(16);
  bank.insert(bank.end(), {'A', '.', 'b', 'i', 'n', 0});
  put(54);
  put(3);
  put(0);
  put(0);
  bank.insert(bank.end(), {4, 5, 6});
  tmp.Save(bank);
  Require(ArchiveNames(tmp.file) == std::vector<std::string>{"A.bin"},
          "Entry order or case");
  Require(ArchiveRead(tmp.file, "a.BIN") == std::vector<uint8_t>{4, 5, 6},
          "Stored member");
  Require(tmp.Rejects("unknown"), "Missing member accepted");
  Require(tmp.Rejects("") && tmp.Rejects(std::string_view("A.bin\0b", 7)) &&
              tmp.Rejects(std::string(4097, 'a')),
          "Invalid archive member accepted");
  bank.pop_back();
  tmp.Save(bank);
  Require(tmp.Rejects("A.bin"), "Truncated member accepted");
  bank.resize(7);
  tmp.Save(bank);
  Require(tmp.Rejects("A.bin"), "Truncated directory accepted");
  try {
    (void)ArchiveNames(tmp.file);
    throw std::logic_error("Truncated archive opened");
  } catch (const std::runtime_error& error) {
    auto label = tmp.file.filename().u8string();
    std::string_view expected(reinterpret_cast<const char*>(label.data()),
                              label.size());
    Require(
        std::string_view(error.what()).find(expected) != std::string_view::npos,
        "Invalid FARC diagnostic lost the Unicode filename");
  }
}
}  // namespace

// 传入 ROM 时额外检查四种实际物件包的模型和贴图成员。
int main(int argc, char** argv) try {
  Fixture();
  ShortDirectory(false);
  ShortDirectory(true);
  if (argc > 1) {
    fs::path root = argv[1];
    for (auto stem : {"mikitm001", "mikitm126", "kaiitm3005", "stgd2ns069"}) {
      auto path = root / "objset" / (std::string(stem) + ".farc");
      auto names = ArchiveNames(path);
      Require(names.size() == 2, "Expected model and texture");
      auto obj = ArchiveRead(path, std::string(stem) + "_obj.bin");
      Require(obj.size() > 36 && obj[0] == 0 && obj[1] == 0x25 && obj[2] == 6 &&
                  obj[3] == 5,
              "Object header");
      auto tex = ArchiveRead(path, std::string(stem) + "_tex.bin");
      Require(tex.size() > 12 && tex[0] == 'T' && tex[1] == 'X' &&
                  tex[2] == 'P' && tex[3] == 3,
              "Texture header");
    }
  }
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
