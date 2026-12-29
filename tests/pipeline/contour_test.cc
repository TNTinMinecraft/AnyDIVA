#include "pipeline/contour.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using anydiva::pipeline_detail::ContourScale;
using anydiva::pipeline_detail::ContourThreshold;
using Vector = std::array<float, 4>;
using Row = std::vector<std::string>;

/// 同时拒绝非有限量和超出抓帧单精度舍入范围的偏差。
void Check(float value, float expected, float tolerance,
           const std::string& field) {
  if (!(std::abs(value - expected) <= tolerance))
    throw std::runtime_error(field + " mismatch: " + std::to_string(value));
}

/// 两个参考表的数值列均为四个空格分隔的单精度数。
Vector Values(const std::string& text) {
  std::istringstream input(text);
  Vector result{};
  for (float& x : result)
    if (!(input >> x))
      throw std::runtime_error("Missing component: " + text);
  return result;
}

/// 只读原始字段表中的无引号数值列。列不足时由 at() 拒绝不兼容的格式。
template <typename Visitor>
void ReadRows(const std::filesystem::path& path, Visitor visit) {
  std::ifstream input(path);
  std::string line;
  if (!std::getline(input, line))
    throw std::runtime_error("Missing reference: " + path.string());
  while (std::getline(input, line)) {
    if (line.empty())
      continue;
    std::istringstream fields(line);
    Row row;
    for (std::string s; std::getline(fields, s, ',');)
      row.push_back(s);
    visit(row);
  }
}

/// 从视图、投影视图矩阵独立推导 MM 系数，不把参考常量当作运行时输入。
void CheckReference(const std::filesystem::path& root) {
  std::map<std::string, Vector> views, projections;
  ReadRows(root / "light/fields.csv", [&](const Row& row) {
    if (row.at(1) != "Scene")
      return;
    if (row.at(2) == "g_view" && row.at(3) == "2")
      views[row[0]] = Values(row.at(7));
    if (row.at(2) == "g_projection_view" && row.at(3) == "1")
      projections[row[0]] = Values(row.at(7));
  });
  if (views.empty() || views.size() != projections.size())
    throw std::runtime_error("Incomplete camera matrices");
  const auto count = views.size();
  ReadRows(root / "post/constants.csv", [&](const Row& row) {
    if (row.at(1) != "mm" || row.at(13) != "g_contour")
      return;
    const auto& id = row[0];
    const Vector c = Values(row.at(17));
    const Vector p = projections.at(id);
    Check(ContourThreshold(views.at(id)[1]), c[0], 2e-9f, id + ".depth");
    Check(.003f, c[1], 1e-9f, id + ".back");
    Check(ContourScale(std::hypot(p[0], p[1], p[2])), c[2], 5e-7f,
          id + ".scale");
    Check(.0008f, c[3], 1e-9f, id + ".skin");
    views.erase(id);
  });
  if (!views.empty())
    throw std::runtime_error("Missing ContourCoef");
  std::cout << "MM contour matrices: " << count << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  for (float sign : {-1.f, 1.f}) {
    Check(ContourThreshold(sign * .1f), .0027f, 1e-9f, "flat");
    Check(ContourThreshold(sign * .5f), .0043f, 1e-9f, "inclined");
    Check(ContourThreshold(sign * 1.01f), .0063f, 1e-9f, "vertical");
    Check(ContourScale(sign * 2), .7f, 1e-7f, "projection");
  }
  // 交换远近平面后近端为 1，远端为 0。两种裁剪约定应还原相同眼深。
  for (bool gl : {false, true}) {
    const float z = .05f / (6000.f - .05f);
    auto ab = anydiva::pipeline_detail::ContourDepth(
        gl ? 1.f + 2.f * z : z, (gl ? 2.f : 1.f) * 6000.f * z, gl);
    Check(ab[0] / (1.f + ab[1]), .05f, 1e-7f, "near");
    Check(ab[0] / (.025f + ab[1]), 1.9993502f, 5e-6f, "subject");
    Check(ab[0] / ab[1], 6000.f, gl ? 15.f : .01f, "far");
  }
  if (argc > 1)
    CheckReference(argv[1]);
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
