#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "gameplay/note_display.h"
#include "gameplay/note_ribbon.h"
#include "gameplay/rhythm.h"

namespace {
using namespace anydiva;
using hud_internal::kRibbonPoints;
using hud_internal::NoteDisplay;
using hud_internal::RibbonPoint;
namespace fs = std::filesystem;

void Require(bool ok, const std::string& detail) {
  if (!ok)
    throw std::runtime_error(detail);
}

// 这些原始导出表仅使用数字、ASCII 图层名和时间戳。按表头查列，允许额外的统计列。
using Row = std::map<std::string, std::string>;

std::vector<Row> ReadTable(const fs::path& file) {
  std::ifstream stream(file);
  Require(bool(stream), "Cannot open " + file.string());
  std::string line;
  std::vector<std::string> columns;
  std::vector<Row> output;
  while (std::getline(stream, line)) {
    const bool header = columns.empty();
    if (header && line.starts_with("\xEF\xBB\xBF"))
      line.erase(0, 3);
    if (!header)
      output.emplace_back();
    std::size_t i = 0, first = 0;
    for (;;) {
      const auto end = line.find(',', first);
      const auto value = line.substr(first, end - first);
      if (header)
        columns.push_back(value);
      else
        output.back().emplace(columns.at(i), value);
      ++i;
      if (end == std::string::npos)
        break;
      first = end + 1;
    }
    Require(columns.size() == i, "Unexpected CSV fields: " + file.string());
  }
  Require(!output.empty(), "Empty " + file.string());
  return output;
}

struct Point {
  double x, y;
};

// 目标实例分辨率模式 13 是 1280×720。先还原为 480×272，再与 DSC 比对。
Point ChartPosition(const Row& layer) {
  Require(layer.at("res_mode") == "13", "Unexpected AET resolution");
  return {std::stod(layer.at("pos_x")) * 480 / 1280,
          std::stod(layer.at("pos_y")) * 272 / 720};
}

struct Match {
  const RhythmGroup* group{};
  const RhythmNote* note{};
};

// 同一靶位可能在曲中反复使用，按当前播放窗口与位置共同找回原始 TARGET 及所属组。
Match FindNote(const RhythmChart& chart, double time, const Row& layer) {
  const auto point = ChartPosition(layer);
  Match match;
  for (const auto& group : chart.groups) {
    if (time < group.spawn || time > group.hit + .4)
      continue;
    for (const auto& note : group.notes) {
      if (std::hypot(note.x - point.x, note.y - point.y) > .001)
        continue;
      Require(!match.note, "Ambiguous note at " + layer.at("id"));
      match = {&group, &note};
    }
  }
  Require(match.note && match.note->distance > 0,
          "Missing moving target " + layer.at("id"));
  return match;
}

// 抓帧期间同一 DSC 时刻反复出现。取最后一次前进的秒差，不能用采样线程 UTC 间隔。
double FrameStep(const std::vector<Row>& clocks, const std::string& scene,
                 double end) {
  double prior = 0, current = 0;
  for (const auto& sample : clocks) {
    if (sample.at("scene") != scene)
      continue;
    const double value = std::stod(sample.at("dsc_seconds"));
    if (value > current) {
      prior = current;
      current = value;
    }
  }
  Require(prior > 0 && current == end,
          "Missing two clock samples for " + scene);
  return current - prior;
}

// target_hand 的纹理为 32×128，使用靠下的 32×92。按真实图元顶点 0→2 的
// 方向求角度，不能用包围盒反推，也不依赖各场次会重新分配的纹理 ID。
std::vector<double> HandAngles(const fs::path& path,
                               const std::vector<Row>& vertices) {
  std::vector<double> result;
  for (const auto& s : ReadTable(path / "sprites.csv")) {
    if (s.at("tex_w") != "32" || s.at("tex_h") != "128" ||
        std::abs(std::stod(s.at("v0")) - .28125) > 1.e-5)
      continue;
    auto vertex = [&](int index) {
      for (const auto& v : vertices) {
        if (v.at("eid") == s.at("eid") &&
            std::stoi(v.at("element")) ==
                std::stoi(s.at("first_element")) + index)
          return Point{std::stod(v.at("x")), std::stod(v.at("y"))};
      }
      throw std::runtime_error("Missing GPU vertices at EID " + s.at("eid"));
    };
    const auto a = vertex(0), b = vertex(2);
    result.push_back(std::atan2(b.y - a.y, b.x - a.x) * 180 / std::numbers::pi);
  }
  return result;
}

struct Errors {
  double angle{}, flight{}, flash{}, scale{}, clock{};
  int notes{}, effects{}, shrinking{};
  double position{}, width{}, u{}, du{};
  int trails{}, links{}, full{}, collapsed{};
};

struct Button {
  RibbonPoint center;
  float elapsed, scale, angle;
};

// 采集没有逐个导出派发时长。沿运动轴投影得到推进后的剩余比例，垂直方向的摆幅
// 独立由 Flight 求出。用推进前的 AET 与推进后的按钮位置差重建初始时长，再交叉
// 核对未播完的光圈。光圈未封顶时反过来仅用光圈时长验证指针与 GPU 角度。
Button CheckNote(const RhythmNote& note, const Row& target, const Row& button,
                 const Row& flash, double step, double gpu_angle,
                 Errors& errors) {
  const double theta = note.angle * std::numbers::pi / 180;
  const auto p = ChartPosition(button);
  const double left =
      ((p.x - note.x) * std::sin(theta) - (p.y - note.y) * std::cos(theta)) /
      note.distance;
  const auto [x, y] = note.Flight(float(left));
  errors.flight = std::max(errors.flight,
                           std::hypot((x - p.x) * 4, (y - p.y) * 1080 / 272));
  const double phase = std::stod(target.at("frame")) - step * 60;
  const double duration = step / (1 - left - phase / 360);
  Require(duration > 0 && duration < 5, "Invalid projected duration");
  auto sample = [&](double flight) {
    return NoteDisplay{
        0, float(left), 1, float(left * flight), float(flight), float(step)};
  };
  const auto display = sample(duration);
  errors.clock =
      std::max(errors.clock, std::abs(std::remainder(phase - gpu_angle, 360.)));
  double flight = duration;
  const double elapsed = std::stod(flash.at("frame"));
  if (elapsed < std::stod(flash.at("last_frame"))) {
    ++errors.effects;
    errors.flash =
        std::max(errors.flash, std::abs(display.Flash() + 60 * step - elapsed));
    flight = elapsed / (60 * (1 - left));
  }
  const auto angle = sample(flight).Phase();
  errors.angle =
      std::max(errors.angle, std::abs(std::remainder(angle - gpu_angle, 360.)));
  const double scale = std::stod(target.at("scale_x"));
  if (scale < 1)
    ++errors.shrinking;
  const double expected =
      std::clamp(1 + (left * duration + step) / .130, 0., 1.);
  errors.scale = std::max(errors.scale, std::abs(expected - scale));
  ++errors.notes;
  return {{4.f * x, y * (1080.f / 272.f)},
          display.duration - display.remaining,
          static_cast<float>(scale),
          static_cast<float>(theta)};
}

struct Ribbon {
  RibbonPoint from, to;
  float elapsed, scale, width;
  bool sync;
};

// 从同一组内的飞行键构造连线。单键带宽按 DSC 运动轴计算，不能由波浪切线估算。
void AddRibbons(const std::vector<Button>& buttons, std::vector<Ribbon>& out) {
  const auto& first = buttons.front();
  if (buttons.size() == 1) {
    const float width = hud_internal::RibbonWidth(std::sin(first.angle),
                                                  -std::cos(first.angle));
    out.push_back({first.center, {}, first.elapsed, first.scale, width, false});
    return;
  }
  std::vector<RibbonPoint> centers;
  for (const auto& button : buttons)
    centers.push_back(button.center);
  for (auto [a, b] : hud_internal::SyncEdges(centers)) {
    const float width = hud_internal::RibbonWidth(b.x - a.x, b.y - a.y);
    out.push_back({a, b, first.elapsed, first.scale, width, true});
  }
}

using Strip = std::vector<const Row*>;

// 透视除法后的屏幕坐标保留 double，避免在大于 1920 的画外坐标处提前量化。
Point Vertex(const Row& row) {
  return {std::stod(row.at("x")), std::stod(row.at("y"))};
}

// 每两个顶点是一道截面。单键尾部的历史不足时后续截面会压成同一点。
Point Center(const Strip& strip, int index) {
  const auto a = Vertex(*strip[2 * index]);
  const auto b = Vertex(*strip[2 * index + 1]);
  return {(a.x + b.x) * .5, (a.y + b.y) * .5};
}

// 同押边允许相反的提交方向，匹配时同时检查两个端点。单键只用飞行键一端，
// 另一端受未记录的历史帧间隔影响。已匹配的边从候选中删除，禁止重复使用。
Ribbon MatchRibbon(const Strip& strip, std::vector<Ribbon>& pending) {
  const auto first = Center(strip, 0);
  const auto last = Center(strip, kRibbonPoints - 1);
  auto near = [](Point a, RibbonPoint b) {
    return std::hypot(a.x - b.x, a.y - b.y) < .005;
  };
  for (auto it = pending.begin(); it != pending.end(); ++it) {
    Ribbon ribbon = *it;
    if (ribbon.sync && near(first, ribbon.to))
      std::swap(ribbon.from, ribbon.to);
    if (!near(first, ribbon.from) || (ribbon.sync && !near(last, ribbon.to)))
      continue;
    pending.erase(it);
    return ribbon;
  }
  throw std::runtime_error("Unmatched GPU ribbon at EID " +
                           strip.front()->at("eid"));
}

// 同时验证位置和每个独立顶点的属性。U 的绝对值还受派发时长重建误差影响，
// 相邻截面的 U 差分不依赖时钟，因此使用更严格的独立阈值。
void CheckStrip(const Strip& strip, const Ribbon& ribbon, Errors& errors) {
  if (ribbon.sync)
    ++errors.links;
  else
    ++errors.trails;
  bool closed = false;
  const auto tail = Center(strip, kRibbonPoints - 1);
  for (int i = 0; i < kRibbonPoints; ++i) {
    const auto center = Center(strip, i);
    if (ribbon.sync || i == 0) {
      const double t = double(i) / (kRibbonPoints - 1);
      const double x = ribbon.from.x + (ribbon.to.x - ribbon.from.x) * t;
      const double y = ribbon.from.y + (ribbon.to.y - ribbon.from.y) * t;
      errors.position =
          std::max(errors.position, std::hypot(center.x - x, center.y - y));
    }
    const auto a = Vertex(*strip[2 * i]);
    const auto b = Vertex(*strip[2 * i + 1]);
    const double width = std::hypot(a.x - b.x, a.y - b.y);
    if (width < .001) {
      Require(!ribbon.sync && i > 0 &&
                  std::hypot(center.x - tail.x, center.y - tail.y) < .001,
              "Unexpected zero-width ribbon");
      closed = true;
      ++errors.collapsed;
    } else {
      Require(!closed, "Ribbon reopened after its collapsed tail");
      errors.width = std::max(errors.width, std::abs(width - ribbon.width));
      ++errors.full;
    }
    for (int j = 2 * i; j < 2 * i + 2; ++j) {
      const auto& row = *strip[j];
      const double u = std::stod(row.at("u"));
      const double v = j % 2 == 0 ? 1. : (ribbon.sync ? 0. : .5);
      const int alpha =
          static_cast<int>(std::lround(std::stod(row.at("a")) * 255.));
      const double predicted =
          hud_internal::RibbonU(ribbon.elapsed, i, ribbon.sync);
      errors.u = std::max(errors.u, std::abs(u - predicted));
      if (i) {
        const double previous =
            hud_internal::RibbonU(ribbon.elapsed, i - 1, ribbon.sync);
        const double step = u - std::stod(strip[j - 2]->at("u"));
        errors.du =
            std::max(errors.du, std::abs(step - (predicted - previous)));
      }
      Require(
          std::stoi(row.at("element")) == j && std::stod(row.at("v")) == v &&
              alpha == hud_internal::RibbonAlpha(i, ribbon.sync, ribbon.scale),
          "Unexpected UV or alpha at EID " + row.at("eid") + " vertex " +
              row.at("element"));
    }
  }
}

// 按绘制事件聚合顶点。纹理 ID 会随场次变化，不参与匹配。
void CheckRibbons(
    const std::vector<Row>& vertices,
    const std::map<const RhythmGroup*, std::vector<Button>>& groups,
    Errors& errors) {
  std::vector<Ribbon> pending;
  for (const auto& [group, buttons] : groups) {
    Require(buttons.size() == group->notes.size(), "Incomplete button group");
    AddRibbons(buttons, pending);
  }
  std::map<std::string, Strip> strips;
  for (const auto& row : vertices)
    strips[row.at("eid")].push_back(&row);
  for (const auto& [eid, strip] : strips)
    if (strip.size() == 2 * kRibbonPoints)
      CheckStrip(strip, MatchRibbon(strip, pending), errors);
  Require(pending.empty(), "Missing ribbon draws");
}

// 每个目标对应一个飞行按钮与一个出现光圈。独立投影只在普通单键中分配，
// 不能按固定的实例 ID 跨度假定同押和单键拥有同样数量的子层。
void Compare(const RhythmChart& chart, const fs::path& root,
             const std::vector<Row>& clocks, const Row& scene, Errors& errors) {
  const auto name = scene.at("scene");
  const auto path = root / "gpu" / fs::path(scene.at("file")).stem();
  const double time = std::stod(scene.at("dsc_seconds"));
  const double step = FrameStep(clocks, name, time);
  const auto vertices = ReadTable(path / "vertices.csv");
  const auto angles = HandAngles(path, vertices);
  std::vector<Row> targets, buttons, flashes;
  for (const auto& layer :
       ReadTable(root / "layout/hud/frames" / (name + "_aet.csv"))) {
    const auto& key = layer.at("root");
    if (key == "target_eff")
      flashes.push_back(layer);
    else if (key.starts_with("target_"))
      targets.push_back(layer);
    else if (key.starts_with("button_"))
      buttons.push_back(layer);
  }
  Require(targets.size() == angles.size() && targets.size() == buttons.size() &&
              targets.size() == flashes.size(),
          name + " mismatched AET / GPU counts");
  std::map<const RhythmGroup*, std::vector<Button>> groups;
  for (std::size_t i = 0; i < targets.size(); ++i) {
    const auto match = FindNote(chart, time, targets[i]);
    groups[match.group].push_back(CheckNote(*match.note, targets[i], buttons[i],
                                            flashes[i], step, angles[i],
                                            errors));
  }
  CheckRibbons(vertices, groups, errors);
}
}  // namespace

// 仅读取用户提供的原始 DSC 和离线采集 CSV，不启动游戏或 RenderDoc。
int main(int argc, char** argv) try {
  Require(argc == 3, "Expected ROM and runtime_capture directories");
  const fs::path root(argv[2]);
  const auto chart = RhythmChart::Read(
      DscScript::Load(fs::path(argv[1]) / "script/pv_413_hard.dsc"));
  const auto clocks = ReadTable(root / "gpu/clock.csv");
  Errors errors;
  int scenes = 0;
  for (const auto& scene : ReadTable(root / "layout/hud/frames/index.csv")) {
    if (scene.at("pv_checked") != "413" || scene.at("dsc_match") != "1")
      continue;
    Compare(chart, root, clocks, scene, errors);
    ++scenes;
  }
  std::cout << scenes << " frames, " << errors.notes << " targets, "
            << errors.effects << " flashes, " << errors.shrinking
            << " shrinking. Max errors: " << errors.angle << " deg, "
            << errors.flight << " px, " << errors.flash << " AET frames, "
            << errors.scale << " scale, " << errors.clock << " clock deg\n";
  Require(scenes == 8 && errors.notes == 34 && errors.effects == 24 &&
              errors.shrinking == 2,
          "Incomplete HUD capture set");
  Require(errors.angle < .025 && errors.flight < .002 && errors.flash < .02 &&
              errors.scale < .001 && errors.clock < .005,
          "Original HUD geometry or timing differs");
  std::cout << errors.trails << " trails, " << errors.links << " sync edges, "
            << 2 * (errors.full + errors.collapsed)
            << " vertices. Max errors: " << errors.position << " px centers, "
            << errors.width << " px widths, " << errors.u << " U, " << errors.du
            << " U step\n";
  Require(errors.trails == 20 && errors.links == 11 && errors.full == 498 &&
              errors.collapsed == 122,
          "Incomplete GPU ribbon set");
  Require(errors.position < .005 && errors.width < .001 && errors.u < .00035 &&
              errors.du < 1.e-6,
          "Original ribbon geometry or UV differs");
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
