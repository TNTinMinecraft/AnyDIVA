#include "resources/archive.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace anydiva;

// 让 CTest 在 Release 模式下也按实际读取结果执行断言。
static void Require(bool value, const char* error) {
  if (!value)
    throw std::runtime_error(error);
}

// 临时构造一个未压缩成员，不依赖外部档案。仅截断测试文件，不更改挂载的 ROM。
static void Fixture() {
  struct TempFile {
    fs::path file;

    ~TempFile() {
      std::error_code ec;
      fs::remove(file, ec);
    }
  };

  const auto stamp = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  fs::path filename("anydiva-archive-" + stamp);
  filename += u8"-舞台🎵.farc";
  TempFile tmp{fs::temp_directory_path() / filename};
  std::vector<uint8_t> bank{'F', 'A', 'R', 'C'};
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
  auto save = [&] {
    std::ofstream f(tmp.file, std::ios::binary);
    Require(
        bool(f.write(reinterpret_cast<const char*>(bank.data()), bank.size())),
        "Test file write");
  };
  save();
  Require(ArchiveNames(tmp.file) == std::vector<std::string>{"A.bin"},
          "Entry order or case");
  Require(ArchiveRead(tmp.file, "a.BIN") == std::vector<uint8_t>{4, 5, 6},
          "Stored member");
  auto rejects = [&](std::string_view name) {
    try {
      ArchiveRead(tmp.file, name);
    } catch (const std::runtime_error&) {
      return true;
    }
    return false;
  };
  Require(rejects("unknown"), "Missing member accepted");
  Require(rejects("") && rejects(std::string_view("A.bin\0b", 7)) &&
              rejects(std::string(4097, 'a')),
          "Invalid archive member accepted");
  bank.pop_back();
  save();
  Require(rejects("A.bin"), "Truncated member accepted");
  bank.resize(7);
  save();
  Require(rejects("A.bin"), "Truncated directory accepted");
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
// 传入 ROM 时额外检查四种实际物件包的模型和贴图成员。
int main(int argc, char** argv) try {
  Fixture();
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
