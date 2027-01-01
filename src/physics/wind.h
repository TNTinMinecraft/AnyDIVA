#ifndef ANYDIVA_SRC_PHYSICS_WIND_H_
#define ANYDIVA_SRC_PHYSICS_WIND_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <locale>
#include <map>
#include <numbers>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "animation/rig_math.h"
#include "physics/step_units.h"
#include "resources/asset_io.h"
#include "resources/dsc.h"
#include "resources/rom.h"

namespace anydiva::rig {
/// 角色共用一个 CHARA WIND。以歌曲的固定步编号索引上一次恢复请求，
/// 无需在演员采样时修改时钟。暂停、回跳和多位演员并行读取均不重复推进。
class WindClock {
 public:
  explicit WindClock(const ChartTimeline& timeline) {
    // 未显式隐藏的角色沿用 ChartTimeline::Place 的显示缺省值。
    std::array<bool, 6> hidden{}, queued{};
    const auto& script = timeline.script;
    resets_.push_back(FirstStep(-timeline.music_start));
    for (const auto& cmd : script.commands) {
      if (cmd.op == 0 || cmd.op == 32)
        break;
      if (!cmd.Enabled(timeline.branch) ||
          (cmd.op != 2 && cmd.op != 3 && cmd.op != 4 && cmd.op != 7))
        continue;
      const auto args = script.Args(cmd);
      const int slot = script.modern ? args.front() : 0;
      if (static_cast<unsigned>(slot) >= hidden.size())
        continue;
      // 250AF9 隐藏时 SET_MOTION 进入队列，重新显示时才经过 25054B。
      // 显隐本身、切镜和 CHANGE_FIELD 都不等于请求。位置和朝向直接请求。
      if (cmd.op == 4) {
        hidden[slot] = args.back() != 1;
        if (hidden[slot] || !queued[slot])
          continue;
        queued[slot] = false;
      } else if (cmd.op == 7 && hidden[slot]) {
        queued[slot] = true;
        continue;
      }
      const int step = FirstStep(script.AudioTime(cmd, timeline.branch));
      if (step > resets_.back())
        resets_.push_back(step);
    }
  }

  /// 4F4DD0 重置输出、相位和渐入倍率。第一个有效更新使用零相位和零倍率。
  /// 原版六管理器的暂停位没有等价输入，这里只计播放时间轴上的 60 Hz 步。
  int UpdatesBefore(double seconds) const {
    const int step =
        static_cast<int>(std::floor(seconds * solver::kStepsPerSecond + 1.e-6));
    const auto end = std::upper_bound(resets_.begin(), resets_.end(), step);
    return end == resets_.begin() ? 0 : step - *std::prev(end);
  }

  /// 4F4F15 先读后增。逐次单精度相加使第 62 次短暂超过 1，第 63 次回到 1。
  static float Multiplier(int previous_updates) {
    static constexpr auto ramp = [] {
      std::array<float, 63> values{};
      for (std::size_t i = 1; i < values.size(); ++i)
        values[i] = values[i - 1] < 1.f
                        ? values[i - 1] + 1.f / solver::kStepsPerSecond
                        : 1.f;
      return values;
    }();
    return ramp[std::clamp(previous_updates, 0, int(ramp.size()) - 1)];
  }

 private:
  // DSC 时间是十万分之一秒，晚于整数帧一个刻度的请求要等下一步才生效。
  static int FirstStep(double time) {
    return static_cast<int>(std::ceil(time * solver::kStepsPerSecond - 1.e-6));
  }

  std::vector<int> resets_;
};

struct Wind {
  std::array<std::array<float, 2>, 16> coefficients{};
  float cycle = 0, scale = 0, bias = 0;
  Vec direction{};

  Wind() = default;

  /// 读取原始舞台风配置。资源缺失时保持零强度。
  explicit Wind(const std::filesystem::path& path) {
    std::error_code ec;
    if (!AssetIsFile(path, ec) || AssetSize(path, ec) > (1u << 20) || ec)
      return;
    AssetInput file(path);
    float yaw = 0, pitch = 0;
    for (std::string row; std::getline(file, row);) {
      if (row.starts_with("\xef\xbb\xbf"))
        row.erase(0, 3);
      std::istringstream in(row);
      std::string key;
      in.imbue(std::locale::classic());
      if (!(in >> key))
        continue;
      float v;
      if (key == "rot")
        in >> yaw >> pitch;
      else if (key == "spc") {
        int n;
        float a, b;
        if (in >> n >> a >> b && n >= 0 && n < 16)
          coefficients[n] = {std::clamp(a, -1.f, 1.f),
                             std::clamp(b, -1.f, 1.f)};
      } else if (in >> v) {
        if (key == "scale")
          scale = std::clamp(v, 0.f, .02f);
        if (key == "cycle")
          cycle = std::clamp(v, 0.f, 1.f);
        if (key == "bias")
          bias = std::clamp(v, -1.f, 1.f);
      }
    }
    constexpr float rad = std::numbers::pi_v<float> / 180.f;
    direction =
        TransformVector(Mul(RotY(yaw * rad), RotZ(pitch * rad)), {1, 0, 0});
  }

  /// 4F4FA6 使用更新前的内部时间，超过 65535 后归零。渐入只在这里应用一次。
  Vec AtStep(int previous_updates) const {
    if (scale == 0)
      return {};
    double phase = (previous_updates % 65536) * cycle;
    double power = bias;
    for (auto [a, b] : coefficients) {
      if (a || b)
        power += a * std::cos(phase) + b * std::sin(phase);
      phase *= 2;
    }
    return direction * float(power * scale * solver::kStepsPerSecond) *
           WindClock::Multiplier(previous_updates);
  }
};

class WindTrack {
  WindClock clock_;
  std::map<std::string, Wind> tracks_;
  std::map<int, std::string> fields_;

 public:
  /// 装载时确定脚本分支及请求时间。风配置按文件复用，不持有 ROM 或时间轴引用。
  WindTrack(const Rom& rom, const Song& s, const ChartTimeline& timeline)
      : clock_(timeline) {
    for (auto& [field, name] : s.fields) {
      if (name.size() <= 3 || !name.starts_with("STG") ||
          name.find_first_not_of(
              "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") !=
              std::string::npos)
        continue;
      auto stem = name.substr(3);
      for (char& c : stem)
        if (c >= 'A' && c <= 'Z')
          c += 32;
      auto file = "light_param/wind_" + stem + ".txt";
      for (auto& [i, key] : s.parameter_stages)
        if (key == name && s.wind_files.contains(i)) {
          const auto& custom = s.wind_files.at(i);
          constexpr std::string_view prefix = "rom/light_param/wind_";
          if (custom.starts_with(prefix) && custom.ends_with(".txt") &&
              custom.size() > prefix.size() + 4 &&
              custom.find_first_not_of(
                  "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_",
                  prefix.size()) == custom.size() - 4)
            file = custom;
        }
      if (!tracks_.contains(file))
        tracks_.try_emplace(file, rom.Local(file));
      fields_[field] = file;
    }
  }

  // 角色 WIND 只在特定物理入口应用。即使倍率为零也要保留全局向量。
  Vec Sample(const ChartTimeline& tl, double seconds) const {
    auto it = std::upper_bound(
        tl.fields.begin(), tl.fields.end(), seconds,
        [](double t, const FieldCue& c) { return t < c.time; });
    // 空场次沿用前一份风配置。角色独立的 WIND 倍率不改变共享相位。
    auto field = fields_.end();
    while (it != tl.fields.begin() && field == fields_.end())
      field = fields_.find((--it)->index);
    if (field == fields_.end())
      field = fields_.find(1);
    if (field == fields_.end())
      return {};
    return tracks_.at(field->second).AtStep(clock_.UpdatesBefore(seconds));
  }

  // 单独采样某个角色时，保留原接口的角色风速。
  Vec Sample(const ChartTimeline& tl, int slot, double seconds) const {
    return Sample(tl, seconds) * tl.WindScale(slot, seconds);
  }
};
}  // namespace anydiva::rig

#endif  // ANYDIVA_SRC_PHYSICS_WIND_H_
