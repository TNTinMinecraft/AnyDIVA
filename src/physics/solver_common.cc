#include "physics/solver_common.h"

#include <sstream>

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
  return Number(key, def, -360, 360) * (kPi / 180.f);
}

Vec Parameters::Offset(const std::string& key) const {
  return {Number(key + "x", 0, -10, 10), Number(key + "y", 0, -10, 10),
          Number(key + "z", 0, -10, 10)};
}

void Settings::Read(const Parameters& p, const std::string& name, int count) {
  auto r = name + ".root.";
  // 0x59F300 将空气参数限制为 0.9，避免速度项在极端配置下完全失去衰减。
  air = p.Number(r + "air_res", .8f, 0, .9f);
  // 59F1DD 同时检查两个键。任一缺失时保留两个初始零值，显式零倍率仍保留首点的力。
  const bool paired =
      p.data.contains(r + "force") && p.data.contains(r + "force_gain");
  force = paired ? p.Number(r + "force", 0, 0, 1) : 0;
  gain = paired ? p.Number(r + "force_gain", 0, 0, 1) : 0;
  // 17127EB0 和 196ADB8D 的自由点编号相差一位，但先写首点、逐次单精度舍入一致。
  axial.resize(std::max(count, 0));
  float value = force;
  for (auto& coefficient : axial) {
    coefficient = value;
    value *= gain;
  }
  friction = p.Number(r + "friction", 1, 0, 1);
  wind = p.Number(r + "wind_afc", .5f, 0, 5);
  stiffness = p.Number(r + "stiffness", 0, 0, 1);
  // 1404502C 写入 0xBC23D70A。固定值为负时 47EF79 使用动态通道，显式零则保留。
  cancel = p.Number(r + "move_cancel", -.01f);
  radius = p.Number(r + "coli_r", 0, 0, .3f);
  angles = {0, p.Angle(r + "rot_y"), p.Angle(r + "rot_z")};
  initial = {0, p.Angle(r + "init_rot_y"), p.Angle(r + "init_rot_z")};
  order = 0;
  route = {int(p.Number(r + "calc_type")), false};
  raw_collision = int(p.Number(r + "coli_type"));
  normal_refs = int(p.Number(r + "normal_ref.length", 0, 0, 4096));
  collision = int(p.Number(r + "coli_type", 0, 0, 2));
  hinge_y = p.Number(r + "hinge_y", 179, 0, 179) * (kPi / 180.f);
  hinge_z = p.Number(r + "hinge_z", 179, 0, 179) * (kPi / 180.f);
  target = p.Name(r + "colli_tgt_osg");
  int link_count = int(p.Number(r + "boc.length", 0, 0, 4096));
  for (int i = 0; i < link_count; ++i) {
    auto k = r + "boc." + std::to_string(i) + ".";
    int a = int(p.Number(k + "st_node", -1, -1, 65535));
    int b = int(p.Number(k + "ed_node", -1, -1, 65535));
    auto other = p.Name(k + "ed_root");
    if (a >= 0 && a < count && b >= 0 && !other.empty())
      links.push_back({a, other, b});
  }
  int body_count = int(p.Number(r + "coli.length", 0, 0, 128));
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
  auto& data = parameters.data;
  auto number = [&](const std::string& key, float def = 0.f) {
    return parameters.Number(key, def);
  };
  auto vec = [&](const std::string& prefix) {
    return Vec{number(prefix + "x"), number(prefix + "y"),
               number(prefix + "z")};
  };
  x = number("ring.rect.x");
  z = number("ring.rect.y");
  width = number("ring.rect.width");
  height = number("ring.rect.height");
  inside = number("ring.ring_height", -1000);
  outside = number("ring.out_height", -1000);
  int count = std::min(4096, int(number("object.length")));
  for (int i = 0; i < count; ++i) {
    auto key = "object." + std::to_string(i) + ".";
    int type = int(number(key + "type"));
    if (!type)
      break;
    if (type < 1 || type > 5)
      continue;
    Vec a = vec(key + "pos.0."), b = vec(key + "pos.1.");
    float radius = std::max(0.f, number(key + "radius"));
    float friction = std::clamp(number(key + "friction", 1), 0.f, 1.f);
    auto first = data[key + "bone.0.name"];
    if (first.empty())
      solids.emplace_back(type, a, b, radius, friction, false);
    else
      attached.bodies.push_back(
          {type, first, data[key + "bone.1.name"], a, b, radius, friction});
  }
  return true;
}
}  // namespace anydiva::rig::solver
