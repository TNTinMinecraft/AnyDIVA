#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "debug/audit.h"
#include "platform/platform.h"
#include "resources/asset_io.h"
#include "resources/rom.h"

namespace {
namespace fs = std::filesystem;
using std::string;
using std::string_view;

void Require(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

struct TempDir {
  fs::path root;

  TempDir() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch();
    root = fs::temp_directory_path() /
           ("anydiva-dsc-audit-" + std::to_string(stamp.count()));
    Require(fs::create_directory(root), "Cannot create DSC fixture directory");
  }

  ~TempDir() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

// 用 Python hashlib 独立计算 struct.pack('<20i', ...) 和手列的紧凑事件
// JSON 的摘要。覆盖首个 TIME 前的 null、两个分支和带符号的场次参数。
constexpr char kFileHash[] =
    "1e279ee2d5c36e643ebad6f457cf6e0adff6d124de8e8e55229dd972b2af0ffb";
constexpr char kEventHash[] =
    "4bde6aa7f711b78eff6b985bbdf74bc625f1b5f960b5c6b6f07fc5881daa233b";

void WriteScript(const fs::path& root) {
  constexpr std::int32_t words[] = {
      0x14050921, 65, 0, 1, 100000, 25, 65, 1, 14, -1,
      65, 2, 14, 2, 65, 0, 1, 200000, 32, 0};
  fs::create_directories(root / "script");
  std::ofstream out(root / "script/pv_001_easy.dsc", std::ios::binary);
  for (std::uint32_t word : words)
    for (int shift = 0; shift < 32; shift += 8)
      out.put(static_cast<char>((word >> shift) & 0xff));
  out.close();
  Require(bool(out), "Cannot write DSC fixture");
}

void Reference(const fs::path& root, string_view file, string_view events) {
  const auto data = root / "divamegamix/dsc/data";
  fs::create_directories(data);
  std::ofstream out(data / "scripts.csv", std::ios::binary);
  out << "file,header,bytes,instructions,different_ids,time_count,first_tick,"
         "last_tick,end_seconds,repeated_times,backward_times,branch_changes,"
         "common,mode1,mode2,field_count,target_count,pv_refs,candidates,"
         "package,physical,sha256,events_sha256\r\n"
         "pv_001_easy.dsc,0x14050921,80,11,6,2,100000,200000,2,0,0,3,"
         "1,1,1,2,0,1,1,fixture,rom/script/pv_001_easy.dsc,"
      << file << ',' << events << "\r\n";
  out.close();
  Require(bool(out), "Cannot write DSC reference");
}

string Run(const anydiva::Rom& rom, const fs::path& dir, int expected) {
  Require(anydiva::Audit(rom, dir, "--audit-dsc") == expected,
          "Unexpected DSC audit exit status");
  std::ifstream report(dir / "audit-dsc.csv");
  string header, row, extra;
  Require(std::getline(report, header) && std::getline(report, row) &&
              !std::getline(report, extra) && report.eof(),
          "Expected a single DSC report row");
  if (row.ends_with('\r'))
    row.pop_back();
  return row;
}

void Fixture() {
  TempDir temp;
  anydiva::Rom rom;
  rom.root = temp.root / u8"测试" / "rom";
  rom.source = rom.root;
  rom.songs.emplace_back().id = 1;
  WriteScript(rom.root);
  const string row = string("\"pv_001_easy.dsc\",11,2,1,1,1,2,0,0,") +
                     kFileHash + ',' + kEventHash + ',';
  Require(Run(rom, temp.root / "no-reference", 0) == row + "unavailable,\"\"",
          "DSC digests missing or incorrect without reference");
  Reference(temp.root, kFileHash, kEventHash);
  Require(Run(rom, temp.root / "match", 0) == row + "match,\"\"",
          "Expected a full DSC digest match");

  // 两次仅替换一列，保留所有计数以及另一列的真实摘要。
  Reference(temp.root, kEventHash, kEventHash);
  Require(Run(rom, temp.root / "bad-file", 1)
              .ends_with(",failed,\"DSC SHA-256 differs\""),
          "Expected a file digest mismatch");
  Reference(temp.root, kFileHash, kFileHash);
  Require(Run(rom, temp.root / "bad-events", 1)
              .ends_with(",failed,\"Decoded events SHA-256 differs\""),
          "Expected an event digest mismatch");
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const auto args = anydiva::platform::CommandLineUtf8(argc, argv);
    if (args.size() == 1) {
      Fixture();
      return 0;
    }
    Require(args.size() == 3, "dsc_audit_test [rom-or-game new-output-dir]");
    anydiva::AssetOptions options;
    options.mods = false;
    const auto rom = anydiva::Rom::Open(anydiva::platform::Utf8Path(args[1]),
                                        options);
    const auto output = anydiva::platform::Utf8Path(args[2]);
    Require(fs::create_directories(output),
            "Choose a new DSC output directory");
    return anydiva::Audit(rom, output, "--audit-dsc");
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
