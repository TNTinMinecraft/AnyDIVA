#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "resources/a3da.h"

namespace {
using namespace anydiva::a3da;

// 构造相机、标量曲线和普通文本混存的成员，不依赖本机的模组。
std::string Sample() {
  const std::string props =
      "camera_root.0.view_point.model_transform.bin_offset=0\n"
      "camera_root.0.view_point.fov.bin_offset=64\n"
      "play_control.size=61\n";
  const auto offset = 64 + props.size();
  std::string data(offset + 112, '\0');
  data.replace(0, 5, "#A3DC");
  data.replace(64, props.size(), props);
  auto put = [&](std::size_t pos, std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
      data[pos + (pos < 64 ? 3 - i : i)] = char(value >> (8 * i));
  };
  put(24, 32);
  put(28, 0x20010);
  put(32, 0x50000000);
  put(36, 64);
  put(40, props.size());
  put(48, 0x424c0000);
  put(52, offset);
  put(56, 112);
  for (unsigned i = 0; i < 10; ++i)
    put(offset + i * 4, i == 6 ? 56 : 48);
  put(offset + 48, 1);
  put(offset + 52, std::bit_cast<unsigned>(1.f));
  put(offset + 56, 1);
  put(offset + 60, std::bit_cast<unsigned>(-7.f));
  put(offset + 64, 0x2003);
  put(offset + 72, std::bit_cast<unsigned>(60.f));
  put(offset + 76, 2);
  put(offset + 84, std::bit_cast<unsigned>(.3f));
  put(offset + 96, std::bit_cast<unsigned>(60.f));
  put(offset + 100, std::bit_cast<unsigned>(.7f));
  return data;
}

// 可选地逐成员复核外部归档，检查真实曲线都能被原有属性读取器消费。
void Audit(const std::filesystem::path& root) {
  int members = 0, curves = 0;
  for (const auto& path : std::filesystem::recursive_directory_iterator(root)) {
    if (path.path().parent_path().filename() != "auth_3d" ||
        path.path().extension() != ".farc")
      continue;
    Clips archive(path.path());
    for (const auto& [name, slice] : archive.entries) {
      archive.file.seekg(slice.offset);
      char magic[5];
      if (!archive.file.read(magic, 5) || Text(magic, 5) != "#A3DC")
        continue;
      const auto clip = archive.Read(name);
      if (clip.empty())
        throw std::runtime_error("Rejected " + name);
      Props p;
      Lines(clip, [&](Text k, Text v) { p[k] = v; });
      for (const auto& [k, v] : p) {
        if (!k.ends_with(".raw_data.value_list"))
          continue;
        auto key = std::string(
            k.substr(0, k.size() - Text(".raw_data.value_list").size()));
        if (Curve(p, key).keys.empty())
          throw std::runtime_error("Missing keys in " + name);
        ++curves;
      }
      ++members;
    }
  }
  std::cout << members << " binary clips, " << curves << " animated curves\n";
}
}  // namespace

int main(int argc, char** argv) {
  try {
    auto bytes = Sample();
    const auto clip = ReadBinaryClip(bytes);
    Props p;
    Lines(clip, [&](Text k, Text v) { p[k] = v; });
    TransformTrack t;
    t.Read(p, "camera_root.0.view_point.");
    Curve fov(p, "camera_root.0.view_point.fov", 0, true);
    if (p["play_control.size"] != "61" || t.translation[0].At(30) != -7 ||
        fov.post != 2 || std::abs(fov.At(30) - .5f) > 1e-6f)
      throw std::runtime_error("Binary camera mismatch");
    for (auto pos : {24u, 28u, 36u, 52u, 56u, unsigned(bytes.size() - 36),
                     unsigned(bytes.size() - 112)}) {
      auto broken = bytes;
      broken.replace(pos, 4, 4, '\xff');
      if (!ReadBinaryClip(broken).empty())
        throw std::runtime_error("Accepted damaged binary clip");
    }
    if (argc == 2)
      Audit(argv[1]);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
