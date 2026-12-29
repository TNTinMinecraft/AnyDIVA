// 无窗口探针。使用有效挂载与实际难度表，输出扩展编辑特效绑定，不导出模组图像。
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "sprites/sprites.h"
#include "sprites/sprites_aet.h"

namespace {
using namespace anydiva;

struct Effect {
  float frames{};
  size_t tiles{};
};

// 资料表中的文件名不保证一定包含演出入口，按实际装配顺序检查合成和非空图集。
Effect Inspect(const Rom& rom, int id) {
  const auto stem = "gam_eff" + sprites::PvCode(id);
  auto bytes = sprites::Read(sprites::AnimationPath(rom.root, stem), 64u << 20);
  const sprites::Bank bank(bytes);
  auto entry = bank.roots.find("eff__f");
  if (entry == bank.roots.end())
    entry = bank.roots.find("eff");
  if (entry == bank.roots.end())
    return {};
  auto atlas = sprites::Load(rom.root, stem);
  for (const auto& [name, tile] : atlas) {
    auto image = tile.Decode();
    if (image.width <= 0 || image.height <= 0)
      throw std::runtime_error("Failed to decode " + stem + "/" + name);
  }
  return {entry->second->end - entry->second->start, atlas.size()};
}

// 只统计每份谱面的普通分支。调用次数来自去重同刻指令后的时间线，未使用的声明单独统计。
void Probe(const std::filesystem::path& root,
           const std::filesystem::path& file) {
  const auto rom = Rom::Open(root, AssetOptions{});
  std::ofstream csv;
  csv.exceptions(std::ios::badbit | std::ios::failbit);
  csv.open(file);
  csv << "pv,chart,seconds,slot,id,rate,loop,frames,tiles\n"
      << std::setprecision(10);
  std::map<int, Effect> atlas;
  std::set<int> songs, fired;
  int charts = 0, count = 0;
  for (const auto& song : rom.songs) {
    if (!song.mod_definition)
      continue;
    for (const auto& chart : song.charts) {
      if (!chart.exists)
        continue;
      bool extra = false;
      for (const auto& [slot, id] : chart.edit_effects) {
        if (id < 84)
          continue;
        extra = true;
        if (!atlas.contains(id)) {
          auto resource = Inspect(rom, id);
          if (resource.frames <= 0 || !resource.tiles)
            throw std::runtime_error("Invalid extended effect " +
                                     std::to_string(id));
          atlas.emplace(id, resource);
        }
      }
      if (!extra)
        continue;
      const auto view = song.ForChart(chart);
      const auto timeline = ChartTimeline::Load(chart.path, 1, view.edit);
      bool used = false;
      for (const auto& key : timeline.EditEffects(view)) {
        const auto row = chart.edit_effects.find(key.index);
        if (row == chart.edit_effects.end() || row->second < 84)
          continue;
        if (key.id != row->second || key.loop)
          throw std::runtime_error("Unexpected extended effect binding");
        const auto& effect = atlas.at(key.id);
        csv << song.id << ',' << chart.label << ',' << key.time << ','
            << key.index << ',' << key.id << ',' << key.speed << ',' << key.loop
            << ',' << effect.frames << ',' << effect.tiles << '\n';
        songs.insert(song.id);
        fired.insert(key.id);
        used = true;
        ++count;
      }
      charts += used;
    }
  }
  std::cout << "extended effects=" << atlas.size() << " used=" << fired.size()
            << " songs=" << songs.size() << " charts=" << charts
            << " calls=" << count << '\n';
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3)
    return 2;
  try {
    Probe(argv[1], argv[2]);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
