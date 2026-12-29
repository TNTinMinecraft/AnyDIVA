// 无窗口装配测试。只读取已挂载的模型、纹理和骨架，每套结束随即释放场景。
#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

#include "actors/assets.h"
#include "actors/costume.h"
#include "actors/garment.h"
#include "actors/model.h"
#include "animation/motion.h"
#include "physics/physics.h"
#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/scene.h"

namespace {
using namespace anydiva;
using Clock = std::chrono::steady_clock;
using Keys = std::set<std::string>;

struct Counts {
  std::size_t parts{}, batches{}, textures{}, vertices{}, indices{};
};

// 允许单独列键或用逗号拼接，保留造型键中已有的角色和印花分隔符。
Keys Requested(int argc, char** argv) {
  Keys result;
  for (int i = 3; i < argc; ++i) {
    std::string_view text(argv[i]);
    while (true) {
      auto comma = text.find(',');
      auto key = text.substr(0, comma);
      if (key.empty())
        throw std::invalid_argument("Empty outfit key");
      result.emplace(key);
      if (comma == text.npos)
        break;
      text.remove_prefix(comma + 1);
    }
  }
  return result;
}

// 两个目录必须构成无交集的完整分区。即使只抽测一套，也检查所有缺件都有文件名。
void CheckCatalog(const Wardrobe& raw, const Wardrobe& playable) {
  Keys entries;
  for (const auto& [key, name] : raw)
    if (!entries.insert(key).second)
      throw std::runtime_error("Duplicate raw outfit " + key);
  if (entries.empty() || playable.empty())
    throw std::runtime_error("Empty wardrobe");
  for (const auto& [key, name] : playable)
    if (!entries.erase(key))
      throw std::runtime_error("Unexpected playable outfit " + key);
  for (const auto& [key, file] : playable.Unavailable())
    if (!entries.erase(key) || file.empty())
      throw std::runtime_error("Inconsistent unavailable outfit " + key);
  if (!entries.empty())
    throw std::runtime_error("Missing wardrobe classification " +
                             *entries.begin());
}

// 用角色自己的静止骨架和空时间线装配，保留服装辅助骨、物理绑定和真实贴图解析。
// 不上传 GPU，不进行姿态采样。仅返回计数，不把上一套网格或像素携带到下一套。
Counts Assemble(const Rom& rom, const std::string& key) {
  Song song;
  song.cast[0] = key.substr(0, 3);
  ChartTimeline timeline;
  MotionPlayer motion(rom, song, timeline, 0, key);
  StageScene scene;
  ModelLoader loader(rom, scene);
  rig::Physics physics;
  GarmentDrivers garments;
  const auto parts = loader.Outfit(key, motion, physics, &garments);
  Counts counts{parts.size(), scene.batches.size(), scene.images.size()};
  for (const auto& batch : scene.batches) {
    counts.vertices += batch.vertices.size();
    counts.indices += batch.indices.size();
  }
  if (parts.empty() || !counts.batches || !counts.vertices || !counts.indices)
    throw std::runtime_error("Empty assembled geometry");
  for (const auto& part : parts)
    if (part.batch >= scene.batches.size())
      throw std::runtime_error("Invalid assembled batch index");
  return counts;
}

// UTF-8 原样写入，双引号按 CSV 规范转义。每套落一行，长批次异常中断时便于定位。
std::string Quote(std::string_view text) {
  std::string escaped = "\"";
  for (char c : text) {
    if (c == '"')
      escaped += '"';
    escaped += c;
  }
  return escaped + '"';
}

// 不可用造型只报告原目录的缺件。可用造型即使单项失败也继续完成其余独立装配。
int Probe(const Rom& rom, const std::filesystem::path& output, Keys keys) {
  const auto raw = CostumeList(rom.root);
  const auto playable = LoadWardrobe(rom);
  CheckCatalog(raw, playable);
  std::ofstream csv;
  csv.exceptions(std::ios::failbit | std::ios::badbit);
  csv.open(output, std::ios::binary);
  csv << "key,name,module,status,missing_bank,parts,batches,textures,vertices,"
         "indices,elapsed_ms,error\n"
      << std::fixed << std::setprecision(3);
  const bool all = keys.empty();
  int loaded = 0, unavailable = 0, failed = 0;
  const auto start = Clock::now();
  for (const auto& [key, name] : raw) {
    if (!all && !keys.erase(key))
      continue;
    Counts counts;
    std::string status, missing, error;
    const auto begin = Clock::now();
    if (auto it = playable.Unavailable().find(key);
        it != playable.Unavailable().end()) {
      status = "unavailable";
      missing = it->second;
      ++unavailable;
    } else {
      try {
        counts = Assemble(rom, key);
        status = "ok";
        ++loaded;
      } catch (const std::exception& e) {
        status = "failed";
        error = e.what();
        std::cerr << key << ' ' << error << '\n';
        ++failed;
      }
    }
    const auto elapsed =
        std::chrono::duration<double, std::milli>(Clock::now() - begin);
    csv << Quote(key) << ',' << Quote(name) << ',' << CostumeModule(raw, key)
        << ',' << status << ',' << Quote(missing) << ',' << counts.parts << ','
        << counts.batches << ',' << counts.textures << ',' << counts.vertices
        << ',' << counts.indices << ',' << elapsed.count() << ','
        << Quote(error) << std::endl;
  }
  for (const auto& key : keys)
    std::cerr << "Unknown outfit " << key << '\n';
  std::cout << "raw=" << raw.size() << " playable=" << playable.size()
            << " loaded=" << loaded << " unavailable=" << unavailable
            << " failed=" << failed << " unknown=" << keys.size() << " seconds="
            << std::chrono::duration<double>(Clock::now() - start).count()
            << '\n';
  return failed || !keys.empty() ? 1 : 0;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: wardrobe_probe GAME OUTPUT.csv [KEY[,KEY] ...]\n";
    return 2;
  }
  try {
    return Probe(anydiva::Rom::Open(argv[1], anydiva::AssetOptions{}), argv[2],
                 Requested(argc, argv));
  } catch (const std::exception& e) {
    std::cerr << "wardrobe probe failed " << e.what() << '\n';
    return 1;
  }
}
