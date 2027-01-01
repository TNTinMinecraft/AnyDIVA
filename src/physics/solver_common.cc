#include "physics/solver_common.h"

#include <limits>
#include <sstream>
#include <tuple>
#include <utility>

#include "platform/number.h"
#include "resources/asset_io.h"
#include "resources/rom.h"

namespace anydiva::rig::solver {
std::string Lower(std::string_view text) {
  std::string result(text);
  for (char& c : result)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return result;
}

bool Parameters::Read(const std::filesystem::path& path) {
  std::error_code ec;
  if (!AssetIsFile(path, ec) || AssetSize(path, ec) > (8u << 20) || ec)
    return false;
  AssetInput in(path);
  if (!in)
    return false;
  Parse(in);
  return true;
}

void Parameters::Parse(std::istream& in) {
  for (std::string row; std::getline(in, row);) {
    if (row.starts_with("\xef\xbb\xbf"))
      row.erase(0, 3);
    auto eq = row.find('=');
    if (eq == std::string::npos)
      continue;
    auto trim = [](std::string_view v) {
      auto begin = v.find_first_not_of(" \t\r");
      if (begin == v.npos)
        return std::string{};
      return Lower(v.substr(begin, v.find_last_not_of(" \t\r") - begin + 1));
    };
    std::string_view line(row);
    data[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
  }
}

std::string Parameters::Name(const std::string& key) const {
  auto it = data.find(key);
  return it == data.end() ? std::string{} : it->second;
}

float Parameters::Number(const std::string& key, float def, float lo,
                         float hi) const {
  auto it = data.find(key);
  if (it == data.end())
    return def;
  const auto& text = it->second;
  float n;
  auto result = platform::FromChars(text.data(), text.data() + text.size(), n);
  return result.ec == std::errc{} && std::isfinite(n) ? std::clamp(n, lo, hi)
                                                      : def;
}

float Parameters::Angle(const std::string& key, float def) const {
  const float value = Number(key, std::numeric_limits<float>::quiet_NaN(),
                             -360, 360);
  return std::isfinite(value) ? value * (kPi / 180.f) : def;
}

Vec Parameters::Offset(const std::string& key) const {
  return {Number(key + "x", 0, -10, 10), Number(key + "y", 0, -10, 10),
          Number(key + "z", 0, -10, 10)};
}

void Settings::Read(const Parameters& p, const std::string& name, int count) {
  auto r = name + ".root.";
  // 59F1DD、59F3FF、59F859、59F9B7 分别成对读取。显式零有效，缺一项则整对回退。
  const auto pair = [&](const char* a, const char* b, float lo, float hi,
                        float fallback = 0.f) {
    constexpr float missing = std::numeric_limits<float>::quiet_NaN();
    const float x = p.Number(r + a, missing, lo, hi);
    const float y = p.Number(r + b, missing, lo, hi);
    return std::isfinite(x) && std::isfinite(y) ? std::pair{x, y}
                                                : std::pair{fallback, fallback};
  };
  // 59F300 仅限制上界。解析后的缺省值与未装载的零初始化状态分开。
  air = std::min(p.Number(r + "air_res", .5f), .9f);
  std::tie(force, gain) = pair("force", "force_gain", 0, 1);
  // 17127EB0 和 196ADB8D 的自由点编号相差一位，但先写首点、逐次单精度舍入一致。
  axial.resize(std::max(count, 0));
  float value = force;
  for (auto& coefficient : axial) {
    coefficient = value;
    value *= gain;
  }
  friction = p.Number(r + "friction", 1, 0, 1);
  // 59F5AB 后的名称判断只在读取到风系数时执行。
  wind = p.Number(r + "wind_afc", .5f, 0, 5);
  if (name.find("c_opa") != std::string::npos &&
      p.data.contains(r + "wind_afc"))
    wind = 0.f;
  stiffness = p.Number(r + "stiffness", 0, 0, 1);
  // 1404502C 写入 0xBC23D70A。固定值为负时 47EF79 使用动态通道，显式零则保留。
  cancel = p.Number(r + "move_cancel", -.01f);
  radius = p.Number(r + "coli_r", 0, 0, .3f);
  constexpr float rad = kPi / 180.f;
  const auto [y, z] = pair("rot_y", "rot_z", -360, 360);
  const auto [iy, iz] = pair("init_rot_y", "init_rot_z", -360, 360);
  angles = {0, y * rad, z * rad};
  initial = {0, iy * rad, iz * rad};
  order = 0;
  route = {int(p.Number(r + "calc_type")), false};
  collision = int(p.Number(r + "coli_type"));
  normal_refs = int(p.Number(r + "normal_ref.length", 0, 0, 4096));
  const auto [hy, hz] = pair("hinge_y", "hinge_z", 0, 179, 90);
  hinge_y = hy * rad;
  hinge_z = hz * rad;
  target = p.Name(r + "colli_tgt_osg");
  links.clear();
  bodies.clear();
  shapes.clear();
  int link_count = int(p.Number(r + "boc.length", 0, 0, 4096));
  for (int i = 0; i < link_count; ++i) {
    auto k = r + "boc." + std::to_string(i) + ".";
    int a = int(p.Number(k + "st_node", -1, -1, 65535));
    int b = int(p.Number(k + "ed_node", -1, -1, 65535));
    auto other = p.Name(k + "ed_root");
    if (a >= 0 && a < count && b >= 0 && !other.empty())
      links.push_back({a, other, b});
  }
  // 59FE08 读取 SKP 时保留第 13 槽作终止项。舞台 object 表另行读取。
  int body_count = int(p.Number(r + "coli.length", 0, 0, 12));
  bodies.reserve(body_count);
  for (int i = 0; i < body_count; ++i) {
    auto k = r + "coli." + std::to_string(i) + ".";
    int type = int(p.Number(k + "type", 0, 0, 255));
    if (!type)
      break;
    bodies.push_back(
        {type, p.Name(k + "bone.0.name"), p.Name(k + "bone.1.name"),
         p.Offset(k + "bone.0.pos"), p.Offset(k + "bone.1.pos"),
         p.Number(k + "radius", 0, 0, 2), p.Number(k + "friction", 1, 0, 1)});
  }
  shapes.reserve(bodies.size());
}

void Settings::Update(const PhysicsPose& joints) {
  shapes.clear();
  VisitShapes(joints,
              [this](const Collider& shape) { shapes.push_back(shape); });
}

bool Stage::Read(const std::filesystem::path& path) {
  Parameters parameters;
  if (!parameters.Read(path))
    return false;
  Parse(parameters);
  return true;
}

void Stage::Parse(const Parameters& parameters) {
  auto number = [&](const std::string& key, float def = 0.f) {
    return parameters.Number(key, def);
  };
  auto vec = [&](const std::string& prefix) {
    return Vec{number(prefix + "x"), number(prefix + "y"),
               number(prefix + "z")};
  };
  // 5C2049–5C220D 在六项齐全后才提交地面。缺项不能把半张矩形与默认高度拼在一起。
  constexpr float missing = std::numeric_limits<float>::quiet_NaN();
  const std::array ring{number("ring.rect.x", missing),
                        number("ring.rect.y", missing),
                        number("ring.rect.width", missing),
                        number("ring.rect.height", missing),
                        number("ring.ring_height", missing),
                        number("ring.out_height", missing)};
  if (std::all_of(ring.begin(), ring.end(),
                  [](float v) { return std::isfinite(v); })) {
    x = ring[0];
    z = ring[1];
    width = ring[2];
    height = ring[3];
    inside = ring[4];
    outside = ring[5];
    has_ring = true;
  }
  int count = std::min(4096, int(number("object.length")));
  for (int i = 0; i < count; ++i) {
    auto key = "object." + std::to_string(i) + ".";
    int type = int(number(key + "type"));
    // 5C1A70 / 5C1ACA 缺少类型或半径即结束对象表，显式半径 0 仍然有效。
    const float raw_radius = number(key + "radius", missing);
    if (!type || !std::isfinite(raw_radius))
      break;
    if (type < 1 || type > 5)
      continue;
    Vec a = vec(key + "pos.0."), b = vec(key + "pos.1.");
    float radius = std::max(0.f, raw_radius);
    float friction = std::clamp(number(key + "friction", 1), 0.f, 1.f);
    auto first = parameters.Name(key + "bone.0.name");
    if (first.empty())
      solids.emplace_back(type, a, b, radius, friction, false);
    else
      attached.bodies.push_back(
          {type, first, parameters.Name(key + "bone.1.name"), a, b, radius,
           friction});
  }
}
}  // namespace anydiva::rig::solver
