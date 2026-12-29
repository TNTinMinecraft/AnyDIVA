#include "physics/opd.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "animation/motion.h"
#include "animation/rig_math.h"
#include "resources/rom.h"

namespace {
using namespace anydiva;
using namespace anydiva::rig;
namespace fs = std::filesystem;

// 失败时保留具体回放阶段，便于区分原始资源缺失和计算误差。
void Check(bool condition, const char* message) {
  if (!condition)
    throw std::runtime_error(message);
}

// 第 2 帧时间标记后紧跟奇数值，中间缺少的关键帧按轴分别插值。
void Unit() {
  std::vector<std::uint8_t> data(20);
  data[8] = 12;
  data[12] = 3;
  data[16] = 1;
  for (auto v : {3, 0, 2, 5, 5, 3, 1, -4, -2, 2, 3, 0, -2, 5, -3}) {
    data.push_back(std::uint8_t(v));
    data.push_back(std::uint8_t(v >> 8));
  }
  auto clip = Opd::Decode(data, 12, 4, 1);
  Check(bool(clip), "Sparse OPD not decoded");
  Check(Length(clip->Tip(0, 1) - Vec{3.5f, -1, -2.5f}) == 0, "OPD gap");
  Check(Length(clip->Tip(0, 2.5) - Vec{3.5f, -.5f, -2.5f}) == 0, "OPD wrap");
  Check(Length(clip->Tip(0, 3.5) - Vec{2, -2, -2}) == 0, "OPD reset");
  for (int order : {0, 1}) {
    auto cursor = clip->begin(0, 0, Identity(), Identity(), order);
    auto span = cursor.Next();
    Check(std::abs(span.length - std::sqrt(12.f)) < 1e-6f,
          "OPD segment length");
    if (!order) {
      auto tip = TransformPoint(span.Apply(Identity()), {span.length, 0, 0});
      Check(Length(tip - clip->Tip(0, 0)) < 1e-6f, "OPD reconstruction");
    } else {
      // 模式 1 的求向为 Y 后 Z，最终写骨仍为 Z 后 Y。
      Check(std::abs(span.y - std::atan2(2.f, 2.f)) < 1.e-6f &&
                std::abs(span.z - std::atan2(-2.f, std::sqrt(8.f))) < 1.e-6f &&
                span.Apply(Identity()) == Mul(RotZ(span.z), RotY(span.y)),
            "OPD order changed during reconstruction");
    }
  }
  constexpr float limit = 3.12413931f;
  const Opd::SpanPose clipped{.1f, 4.f, -4.f};
  Check(clipped.Apply(Identity()) == Mul(RotZ(-limit), RotY(limit)),
        "OPD final 179 degree clamp");
  Check(!Opd::Decode(data, 11, 4, 1) && !Opd::Decode(data, 12, 3, 1) &&
            !Opd::Decode(data, 12, 4, 2),
        "Mismatched OPD metadata");
  data.pop_back();
  Check(!Opd::Decode(data, 12, 4, 1), "Truncated OPD");
}

// 构造连续两节转向的原始 OPD，验证缩放在世界坐标采样后不再重复乘入。
void ScaledChain() {
  std::vector<std::uint8_t> data(20);
  data[8] = 12;
  data[12] = 1;
  data[16] = 2;
  // 每个轴一项，指数 7，两个端点均在上游关节局部空间。
  for (std::uint8_t value : {8, 4, 2, 12, 12, 8})
    data.insert(data.end(), {1, 0, 7, 0, value, 0});
  const auto clip = Opd::Decode(data, 12, 2, 2);
  Check(bool(clip), "Two-segment OPD not decoded");
  const Mat rigid = Mul(Translate({.23f, .32f, -.7f}), RotY(.6f));
  for (float scale : {.9f, 1.1f, 1.f, .999999f, 1.000001f}) {
    const Mat parent = Mul(rigid, Scale({scale, scale, scale}));
    auto cursor = clip->begin(0, 0, parent, parent, 0);
    Mat frame = parent;
    Vec previous{};
    for (int i = 0; i < 2; ++i) {
      const auto pose = cursor.Next();
      const Vec point = clip->Tip(i, 0);
      const float world = Length(point - previous) * scale;
      Check(std::abs(pose.length - world) < 1.e-6f, "OPD lost world length");
      const Mat bone = pose.Apply(frame);
      const float step = pose.LocalSpan(bone);
      if (std::abs(scale - 1.f) < 2.e-6f)
        Check(step == pose.length, "Near-unit OPD drift");
      frame = Mul(bone, Translate({step, 0, 0}));
      Check(Length(Pos(frame) - TransformPoint(parent, point)) < 1.e-6f,
            "OPD applied parent scale twice");
      previous = point;
    }
  }
  const Opd::SpanPose pose{.06f, .4f, -.8f};
  const Mat bone = pose.Apply(Scale({.9f, 1.1f, 1.f}));
  const float step = pose.LocalSpan(bone);
  Check(std::abs(Length(TransformVector(bone, {step, 0, 0})) - pose.length) <
            1.e-7f,
        "OPD used pre-rotation axis");
  for (float scale : {0.f, 1.e-9f, std::numeric_limits<float>::infinity()})
    Check(pose.LocalSpan(Scale({scale, 1, 1})) == pose.length,
          "Invalid OPD axis did not preserve length");
}

// 模式 1 和 3 只在零权重时更新起始快照，2 则与当前姿态递归混合。
void BlendModes() {
  const Opd::SpanPose target{3, -3, 3};
  for (int mode : {1, 2, 3}) {
    Opd::SpanPose current{1, 3, -3}, snapshot{};
    current.BlendLayer(target, 0, mode, snapshot);
    current.BlendLayer(target, .5f, mode, snapshot);
    Check(current.y == 0 && current.z == 0, "OPD unexpected angle wrap");
    current.BlendLayer(target, .75f, mode, snapshot);
    Check(current.length == (mode == 2 ? 2.75f : 2.5f),
          "OPD wrong blend baseline");
    current.BlendLayer(target, 1, 9, snapshot);
    Check(current.length != 3, "Unknown blend mode overwrote OPD pose");
  }
}

// 逆向验证表均为无引号的逗号分隔记录，检查行数避免截断表误通过。
template <class F>
void Compare(const fs::path& path, int count, F test) {
  std::ifstream in(path);
  std::string line;
  Check(bool(std::getline(in, line)), "Missing OPD reference file");
  int seen = 0;
  while (std::getline(in, line)) {
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    test(row);
    Check(!row.fail(), "Bad reference data");
    ++seen;
  }
  Check(seen == count, "Missing OPD reference samples");
}

// osage/trace.py 使用 RIN 后发链的 7、8、9 三轨。分别比较两帧段长的
// 混合、两插值点的弦长和二者的差，覆盖末帧回绕与完全越界两条分支。
void CompareSegments(const Opd& clip, const fs::path& path) {
  float max_error = 0;
  Compare(path, 46, [&](auto& row) {
    float time{}, fraction{}, rest{}, mixed{}, chord{}, difference{};
    int a{}, b{}, from{}, to{};
    row >> time >> a >> b >> fraction >> from >> to >> rest >> mixed >> chord >>
        difference;
    Check(!row.fail() && (from == 7 || from == 8) && to == from + 1 &&
              rest == .06f,
          "OPD reference segment");
    for (int track : {from, to}) {
      const Vec point =
          clip.Tip(track, a) * (1 - fraction) + clip.Tip(track, b) * fraction;
      Check(Length2(clip.Tip(track, time) - point) == 0,
            "OPD frame pair or fraction");
    }
    auto cursor = clip.begin(7, time, Identity(), Identity(), 0);
    for (int track = 7; track < to; ++track)
      cursor.Next();
    const float span = cursor.Next().length;
    const float distance = Length(clip.Tip(to, time) - clip.Tip(from, time));
    for (float error :
         {span - mixed, distance - chord, span - distance - difference}) {
      Check(std::abs(error) < 1.e-7f, "OPD interpolated segment mismatch");
      max_error = std::max(max_error, std::abs(error));
    }
  });
  std::cout << "Checked 46 OPD segment pairs, max error " << max_error << '\n';
}

// 解码本地 ROM 的原始 OPD，有逆向参考目录时再逐行对照采样和混合。
void Integration(const Rom& rom, const fs::path& reference) {
  MotionLayer layer{"CMN_MCA00_50_10", 0, 1, 23, 123, "CMN"};
  auto info = rom.Motion(layer.name);
  Check(info && info->id == layer.motion_id, "Missing OPD reference motion");
  std::map<std::string, std::shared_ptr<const Opd>> clips;
  std::string tail = "mikitm500_atam_atama_00__divskn";
  auto read = [&](const std::string& object, int count) {
    auto clip = Opd::Load(rom, layer, object, count);
    Check(bool(clip), "Missing OPD recording");
    clips[object] = clip;
    return clip;
  };
  auto hair = read(tail, 115);
  read("lukitm001_joha_outer_01_zzc__divskn", 179);
  read("mikitm001_joha_outer_01__divskn", 78);
  auto raw = read("hakitm001_joha_outer_01__divskn", 9);
  Vec target{28834.f / 131072, 6492.f / 2097152, -32052.f / 524288};
  Check(Length(raw->Tip(0, 0) - target) == 0, "Stored OPD data");
  Check(!Opd::Load(rom, layer, tail, 114), "Partial OPD accepted");
  Check(!Opd::Load(rom, layer, "../invalid", 1), "Unsafe OPD path");
  if (reference.empty())
    return;
  Compare(reference / "assets/frames.csv", 8184, [&](auto& row) {
    std::string object;
    int id{}, node{}, frame{};
    Vec value;
    row >> object >> id >> node >> frame >> value.x >> value.y >> value.z;
    Check(id == layer.motion_id &&
              Length(clips.at(object)->Tip(node, frame) - value) == 0,
          "OPD frame");
  });
  Opd::Cursor cursor;
  Compare(reference / "hair/replay_lengths.csv", 437, [&](auto& row) {
    float time{}, t{}, la{}, lb{}, span{};
    int a{}, b{}, first{}, last{};
    row >> time >> a >> b >> t >> first >> last >> la >> lb >> span;
    if (first == 9) {
      cursor = hair->begin(first, time, Identity(), Identity(), 0);
      cursor.Next();
    }
    Check(std::abs(cursor.Next().length - span) <= 1e-7f, "OPD lengths");
  });
  Opd::SpanPose from{1, 0, 0}, to{3, .5f, -.5f}, current, snapshot;
  Compare(reference / "hair/replay_blend.csv", 9, [&](auto& row) {
    int mode{}, step{};
    float weight{}, span{}, x{}, y{}, z{};
    row >> mode >> step >> weight >> span >> x >> y >> z;
    if (!step)
      current = from;
    current.BlendLayer(to, weight, mode, snapshot);
    Check(current.length == span && x == 0 && current.y == y && current.z == z,
          "OPD blend");
  });
  std::cout << "Checked 8184 OPD frames, 437 lengths, 9 blends\n";
  auto rin = read("rinitm516_atam_atama_16__divskn", 15);
  CompareSegments(*rin, reference / "osage/opd-check.csv");
}
}  // namespace

// 依次可选传入 ROM 根目录和 divamegamix/physics 逆向参考目录。
int main(int argc, char** argv) try {
  Unit();
  ScaledChain();
  BlendModes();
  if (argc > 1)
    Integration(Rom::Open(argv[1]), argc > 2 ? argv[2] : "");
  std::cout << "OPD tests passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
