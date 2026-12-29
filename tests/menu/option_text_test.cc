#include "menu/option_text.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "menu/menu_language.h"

namespace {
namespace fs = std::filesystem;

// Release 构建同样检查所有失败分支。
void Check(bool result, const char* message) {
  if (!result)
    throw std::runtime_error(message);
}

// 独立目录中的微型表含共享记录和错误记录，坏项不能影响相邻项或其他语言。
void TestFallbacks() {
  const auto root =
      fs::temp_directory_path() /
      ("anydiva-option-text-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  Check(fs::create_directory(root), "temporary directory");

  struct Cleanup {
    fs::path path;

    ~Cleanup() {
      std::error_code ignored;
      fs::remove_all(path, ignored);
    }
  } cleanup{root};

  const auto file = root / "lang2/jp/str_array.bin";
  fs::create_directories(file.parent_path());
  constexpr unsigned char kData[] = {
      32,  0,   0,   0,   38,  0,   0,   0,   38,  0,   0, 0,    0,  0,  0, 0,
      3,   0,   0,   0,   255, 255, 255, 255, 43,  0,   0, 0,    45, 0,  0, 0,
      'B', 'L', 'A', 'N', 'K', 0,   'T', 'e', 'x', 't', 0, 0xc2, 0,  'X'};
  std::ofstream(file, std::ios::binary)
      .write(reinterpret_cast<const char*>(kData), sizeof(kData));
  anydiva::OptionText text;
  Check(text.Load(root, "ja") && text.Lookup(1, "") == "Text" &&
            text.Lookup(2, "") == "Text",
        "shared text offset");
  for (int id : {-1, 0, 3, 4, 5, 6, 7, 8, 1000000})
    Check(text.Lookup(id, "fallback") == "fallback", "invalid string");
  Check(!text.Load(root, "en") && text.Lookup(1, "").empty(),
        "stale text after missing language");
  Check(!text.Load(root, "../lang2/jp"), "invalid language code");
  Check(text.Load(root, ""), "default language");
  for (unsigned offset : {0, 3, 5, 32}) {
    std::ofstream(file, std::ios::binary)
        .put(static_cast<char>(offset))
        .write("\0\0\0x", 4);
    Check(!text.Load(root, "jp") && text.Lookup(1, "").empty(),
          "invalid index boundary");
  }
  fs::resize_file(file, 3);
  Check(!text.Load(root, "ja"), "truncated offset");
  fs::resize_file(file, 1024 * 1024 + 1);
  Check(!text.Load(root, "ja"), "oversized table");
}

// 原版常规列表共 6+5+3+5 个帮助项。用窗口模式验证切换时确实读到了目标语言。
void TestRom(const fs::path& root) {
  constexpr int kHelp[] = {0xcc, 0xe0, 0xe6, 0xee, 0xcf, 0xd0, 0x110,
                           0xdc, 0xdd, 0xde, 0xdf, 0xe1, 0xe2, 0xe3,
                           0xe7, 0xe8, 0xe9, 0xeb, 0xed};
  constexpr int kValues[] = {0x32, 0x33, 0xef, 0xf0, 0xf1, 0xf3,  0xf4,
                             0xf5, 0xf6, 0xf7, 0xf8, 0xfb, 0x10d, 0x10e};
  anydiva::OptionText text;
  for (const auto& language : anydiva::kMenuLanguages) {
    Check(text.Load(root, language.code), "missing language table");
    for (int id : kHelp)
      Check(!text.Lookup(id, "").empty(), "missing option help");
    for (int id : kValues)
      Check(!text.Lookup(id, "").empty(), "missing option value");
    Check(text.Lookup(0x112, "").find("%d") != std::string_view::npos,
          "display label");
  }
  Check(text.Load(root, "ja") && text.Lookup(0xef, "") == "枠あり",
        "Japanese table");
  Check(text.Load(root, "zh-CN") && text.Lookup(0xef, "") == "窗口模式",
        "Simplified Chinese table");
  Check(text.Load(root, "en") && text.Lookup(0xef, "") == "With Frame",
        "English table");
}
}  // namespace

int main(int argc, char** argv) {
  TestFallbacks();
  if (argc > 1)
    TestRom(argv[1]);
  std::cout << "Option text checks passed\n";
}
