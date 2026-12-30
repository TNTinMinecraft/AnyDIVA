#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "platform/platform.h"
#include "platform/sha256.h"
#include "resources/asset_io.h"
#include "resources/mod_plan.h"

namespace {
namespace fs = std::filesystem;
using anydiva::platform::Utf8Path;
using std::string;
using std::string_view;

void Require(bool ok, const char* what) {
  if (!ok)
    throw std::runtime_error(what);
}

// 两份清单均为单行无引号的列。兼容 CRLF 和 LF，保留字段内的空格。
bool ReadLine(std::istream& input, string& line) {
  if (!std::getline(input, line))
    return false;
  if (line.ends_with('\r'))
    line.pop_back();
  return true;
}

std::ifstream OpenCsv(const fs::path& file, string_view header) {
  std::ifstream input(file, std::ios::binary);
  string line;
  Require(ReadLine(input, line), "Cannot read CSV header");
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
  for (string line; ReadLine(input, line);) {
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
    const auto physical = Physical(root.parent_path() / Utf8Path(name));
    hits += !physical.empty();
    for (char c : name)
      data += c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c;
    data += '\t';
    data += physical;
    data += '\n';
  }
  const auto digest = anydiva::Sha256::Digest(data);
  const auto lang = options.language == "base" ? "jp" : options.language;
  const Title title{Physical(root / "2d/aet_nswgam_adv.bin"),
                    Physical(root / "2d/spr_nswgam_adv.farc"),
                    Physical(root / "lang2" / Utf8Path(lang) / "str_array.bin")};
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
      << title[0] << ',' << title[1] << ',' << title[2] << ',' << match
      << "\r\n";
  if (!match)
    std::cerr << "Routing mismatch " << options.language
              << " dlc=" << options.dlc << '\n';
  return match;
}
}  // namespace

// 参数依次为四包游戏根、原版清单、逆向路径基准和新建的 CSV 报告。
int main(int argc, char** argv) {
  try {
    const auto args = anydiva::platform::CommandLineUtf8(argc, argv);
    Require(args.size() == 5,
            "cpk_routing_probe game inventory.csv routing.csv new_report.csv");
    const auto game = Utf8Path(args[1]);
    const auto names = LogicalNames(Utf8Path(args[2]));
    auto input = OpenCsv(
        Utf8Path(args[3]),
        "language,dlc,hits,multiple_matches,different_contents,misses,winners_sha256,root_order");
    const auto report = Utf8Path(args[4]);
    Require(!fs::exists(report), "Choose a new report path");
    // 报告与既有 Windows 文件一样使用 CRLF，路由摘要仍按 LF 拼接。
    std::ofstream out(report, std::ios::binary);
    Require(bool(out), "Cannot create routing report");
    out << "language,dlc,hits,misses,loaded_dlc,installed_dlc,winners_sha256,"
           "expected_sha256,title_aet,title_spr,strings,match\r\n";
    std::map<string, Title> titles;
    std::set<string> seen;
    int matched = 0;
    for (string line; ReadLine(input, line);) {
      std::istringstream fields(line);
      Row row;
      for (auto& value : row)
        Require(bool(std::getline(fields, value, ',')), "Bad routing.csv row");
      Require(fields.eof() && (row[1] == "0" || row[1] == "1") &&
                  seen.insert(row[0] + "/" + row[1]).second,
              "Invalid or duplicate scenario");
      matched += Verify(game, names, row, titles, out);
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
