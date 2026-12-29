#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "physics/wind.h"

namespace {
using anydiva::ChartTimeline;
using anydiva::DscScript;
using anydiva::rig::Wind;
using anydiva::rig::WindClock;

void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 由原始格式的操作码构造轨道，覆盖现代六人槽和旧版无槽号的编码。
ChartTimeline Timeline(std::initializer_list<int> words, int branch = 1) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (int bit = 0; bit < 32; bit += 8)
      bytes.push_back(
          static_cast<std::uint8_t>(static_cast<std::uint32_t>(word) >> bit));
  return ChartTimeline::Project(DscScript::Decode(bytes), branch);
}

// 位置、旋转、动作属于不同角色。镜头、场次、时间原点和单人 WIND 均不触发请求。
void SharedClock() {
  const auto timeline = Timeline({
      0x15122517, 1,      0,  7,   0,     1,  -1,   1000,  // 槽 0 开场动作
      1,          50000,  25,                              // MUSIC_PLAY
      1,          100000, 13, 0,   1,     14, 1,    8,
      0,          1,                              // 镜头、场次、动作时间基准
      69,         0,      0,  500,                // 槽 0 风力减半
      1,          150000, 2,  1,   1000,  0,  0,  // 槽 1 移动
      1,          200001, 3,  5,   90000,  // 槽 5 在第 90 步后一个刻度旋转
      1,          300000, 7,  2,   3,     0,  1000,  // 槽 2 切动作
      1,          400000, 14, 2,   0,                // 只切场次
  });
  const WindClock clock(timeline);
  Check(clock.UpdatesBefore(0) == 30 && clock.UpdatesBefore(.5) == 60 &&
            timeline.WindScale(0, .5) == .5f && timeline.WindScale(1, .5) == 1,
        "Music origin, camera, field or slot scale reset the global clock");
  Check(clock.UpdatesBefore(1) == 0 && clock.UpdatesBefore(1.5) == 30 &&
            clock.UpdatesBefore(91 / 60.) == 0,
        "Position or rotation reset at the wrong fixed step");
  Check(clock.UpdatesBefore(2.5) == 0 && clock.UpdatesBefore(3.5) == 60 &&
            clock.UpdatesBefore(1.5) == 30 && clock.UpdatesBefore(3.5) == 60,
        "Wind advanced during a seek or repeated sample");
  const WindClock legacy(Timeline({1, 0, 25, 1, 100000, 3, 180000, 0}));
  Check(legacy.UpdatesBefore(1) == 0, "Legacy rotation did not target slot 0");
}

// 250AF9 隐藏时积压动作，25054B 在该槽重新显示时执行。分支和同刻顺序不能丢失。
void Deferred() {
  const auto script = {
      0x15122517, 1,      0,  25,     4, 2,  0,     // 隐藏槽 2
      1,          100000, 7,  2,      1, -1, 1000,  // 暂存动作
      1,          150000, 4,  3,      1,            // 无关角色登场
      1,          200000, 4,  2,      1,            // 槽 2 登场、消费队列
      1,          300000, 65, 2,      7, 0,  1,    -1,
      1000,                                            // 仅成功分支切动作
      65,         0,      1,  400000, 4, 2,  1,    0,  // 空队列重复显示
  };
  const WindClock normal(Timeline(script));
  const WindClock success(Timeline(script, 2));
  Check(normal.UpdatesBefore(1.5) == 90 && normal.UpdatesBefore(2) == 0,
        "Hidden action was applied before its own actor became visible");
  Check(normal.UpdatesBefore(4) == 120 && success.UpdatesBefore(4) == 60,
        "Another branch or empty queue sent a reset");
}

// 使用单一余弦谐波，把相位重置和渐入重复相乘这两类错误分开检查。
void Wave() {
  Wind wind;
  wind.direction = {1, 0, 0};
  wind.scale = 1.f / 60.f;
  wind.cycle = .25f;
  wind.coefficients[0] = {1, 0};
  Check(wind.AtStep(0).x == 0 &&
            std::abs(wind.AtStep(1).x - std::cos(.25f) / 60.f) < 1.e-7f,
        "Wind ramp should be applied once");
  Check(std::abs(wind.AtStep(65536).x - 1.f) < 1.e-6f,
        "Phase wrap also reset the ramp");
  Check(WindClock::Multiplier(60) < 1 && WindClock::Multiplier(61) > 1 &&
            WindClock::Multiplier(62) == 1,
        "Missing single-precision overshoot");
}

// wind.csv 的更新编号从 1 开始。每行同时核对本轮读值和下一轮寄存值。
void Reference(const std::filesystem::path& dir) {
  std::ifstream input(dir / "wind.csv");
  std::string line;
  Check(bool(std::getline(input, line)), "Missing wind.csv");
  int updates = 0;
  while (std::getline(input, line)) {
    std::istringstream row(line);
    std::string index, used, after;
    Check(std::getline(row, index, ',') && std::getline(row, used, ',') &&
              std::getline(row, after),
          "Missing wind reference column");
    ++updates;
    Check(std::stoi(index) == updates &&
              WindClock::Multiplier(updates - 1) == std::stof(used) &&
              WindClock::Multiplier(updates) == std::stof(after),
          "Wind multiplier mismatch at update " + index);
  }
  Check(updates == 64, "Incomplete wind table");
  std::cout << "OSG shared wind updates=" << updates << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  SharedClock();
  Deferred();
  Wave();
  if (argc > 1)
    Reference(argv[1]);
  std::cout << "OSG shared wind passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
