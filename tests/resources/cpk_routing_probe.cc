#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "resources/asset_io.h"
#include "resources/mod_plan.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// bcrypt.h 使用 Windows SDK 中的句柄类型。
#include <bcrypt.h>

namespace {
namespace fs = std::filesystem;
using std::string;
using std::string_view;

void Require(bool ok, const char* what) {
  if (!ok)
    throw std::runtime_error(what);
}

// 两份原版路径清单均为单行无引号的 ASCII 列，允许 UTF-8 表头标记。
std::ifstream OpenCsv(const fs::path& file, string_view header) {
  std::ifstream input(file);
  string line;
  Require(bool(std::getline(input, line)), "Cannot read CSV header");
  if (line.starts_with("\xef\xbb\xbf"))
    line.erase(0, 3);
  Require(line == header, "Unexpected path reference format");
  return input;
}

// 去重时保持物理清单的首次出现顺序。原请求保留大小写，只有写入摘要的键折叠。
std::vector<string> LogicalNames(const fs::path& file) {
  auto input = OpenCsv(file, "logical,layer,package,physical,sha256");
  std::set<string> seen;
  std::vector<string> names;
  for (string line; std::getline(input, line);) {
    const auto sep = line.find(',');
    const auto name = line.substr(0, sep);
    Require(sep != line.npos &&
                (name.starts_with("rom/") || name.starts_with("shader/")) &&
                name.find_first_of(":\\\"\t") == name.npos &&
                name.find("/../") == name.npos && !name.ends_with("/.."),
            "Bad logical name in inventory.csv");
    if (seen.insert(name).second)
      names.push_back(name);
  }
  Require(input.eof() && !names.empty(), "Empty or unreadable inventory");
  return names;
}

// 一组摘要只包含逻辑名和包内相对名，绝不读取或导出资源内容。
string Digest(string& data) {
  Require(data.size() <= std::numeric_limits<ULONG>::max(),
          "Routing result too large");
  std::array<UCHAR, 32> digest{};
  BCRYPT_ALG_HANDLE alg{};
  Require(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                      0) >= 0,
          "Cannot open SHA-256 provider");
  BCRYPT_HASH_HANDLE context{};
  auto status = BCryptCreateHash(alg, &context, nullptr, 0, nullptr, 0, 0);
  if (status >= 0) {
    status = BCryptHashData(context, reinterpret_cast<PUCHAR>(data.data()),
                            static_cast<ULONG>(data.size()), 0);
    if (status >= 0)
      status = BCryptFinishHash(context, digest.data(),
                                static_cast<ULONG>(digest.size()), 0);
    BCryptDestroyHash(context);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  Require(status >= 0, "Cannot calculate routing digest");
  constexpr char digits[] = "0123456789abcdef";
  string result;
  for (const auto b : digest) {
    result += digits[b >> 4];
    result += digits[b & 15];
  }
  return result;
}

// 当前测试强制关闭模组，不接受意外命中普通磁盘文件。
string Physical(const fs::path& path) {
  const auto source = anydiva::AssetSource(path);
  if (source.empty())
    return {};
  const auto at = source.rfind("!/");
  Require(at != source.npos, "Unexpected loose asset in CPK probe");
  return source.substr(at + 2);
}

// 根顺序也对照，防止本机恰无重名资源而遗漏优先级回归。
string PrefixOrder(const anydiva::AssetOptions& options) {
  string result;
  for (const auto& layer :
       anydiva::AssetPrefixes(options.language, options.dlc)) {
    if (!result.empty())
      result += " > ";
    result += layer.empty() ? "." : layer;
  }
  return result;
}

using Title = std::array<string, 3>;
using Row = std::array<string, 8>;

// 同语言的两次挂载必须使用相同的标题动画、图集和字符串来源。
bool Verify(const fs::path& game, const std::vector<string>& names,
            const Row& row, std::map<string, Title>& titles,
            std::ostream& out) {
  anydiva::AssetOptions options;
  options.mods = false;
  options.language = row[0];
  options.dlc = row[1] == "1";
  const auto mount = anydiva::MountAssets(game, options);
  const auto root = mount->Root();
  std::size_t hits = 0;
  string data;
  for (const auto& name : names) {
    const auto physical = Physical(root.parent_path() / name);
    hits += !physical.empty();
    for (char c : name)
      data += c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c;
    data += '\t';
    data += physical;
    data += '\n';
  }
  const auto digest = Digest(data);
  const auto lang = options.language == "base" ? "jp" : options.language;
  const Title title{Physical(root / "2d/aet_nswgam_adv.bin"),
                    Physical(root / "2d/spr_nswgam_adv.farc"),
                    Physical(root / "lang2" / lang / "str_array.bin")};
  const auto prior = titles.try_emplace(options.language, title).first;
  const bool match = prior->second == title && !title[0].empty() &&
                     !title[1].empty() && !title[2].empty() &&
                     mount->InstalledDlcCount() == 2 &&
                     mount->DlcCount() == (options.dlc ? 2u : 0u) &&
                     std::to_string(hits) == row[2] &&
                     std::to_string(names.size() - hits) == row[5] &&
                     digest == row[6] && PrefixOrder(options) == row[7];
  out << options.language << ',' << options.dlc << ',' << hits << ','
      << names.size() - hits << ',' << mount->DlcCount() << ','
      << mount->InstalledDlcCount() << ',' << digest << ',' << row[6] << ','
      << title[0] << ',' << title[1] << ',' << title[2] << ',' << match << '\n';
  if (!match)
    std::cerr << "Routing mismatch " << options.language
              << " dlc=" << options.dlc << '\n';
  return match;
}
}  // namespace

// 参数依次为四包游戏根、原版清单、逆向路径基准和新建的 CSV 报告。
int main(int argc, char** argv) {
  try {
    Require(argc == 5,
            "cpk_routing_probe game inventory.csv routing.csv new_report.csv");
    const auto names = LogicalNames(argv[2]);
    auto input = OpenCsv(
        argv[3],
        "language,dlc,hits,multiple_matches,different_contents,misses,winners_sha256,root_order");
    Require(!fs::exists(argv[4]), "Choose a new report path");
    std::ofstream out(argv[4]);
    Require(bool(out), "Cannot create routing report");
    out << "language,dlc,hits,misses,loaded_dlc,installed_dlc,winners_sha256,"
           "expected_sha256,title_aet,title_spr,strings,match\n";
    std::map<string, Title> titles;
    std::set<string> seen;
    int matched = 0;
    for (string line; std::getline(input, line);) {
      std::istringstream fields(line);
      Row row;
      for (auto& value : row)
        Require(bool(std::getline(fields, value, ',')), "Bad routing.csv row");
      Require(fields.eof() && (row[1] == "0" || row[1] == "1") &&
                  seen.insert(row[0] + "/" + row[1]).second,
              "Invalid or duplicate scenario");
      matched += Verify(argv[1], names, row, titles, out);
    }
    Require(input.eof() && out.flush(), "Incomplete CSV input or output");
    std::cout << "CPK routing " << matched << "/" << seen.size() << " ("
              << names.size() * seen.size() << " path lookups)\n";
    return matched == 18 && seen.size() == 18 && titles.size() == 9 ? 0 : 1;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
