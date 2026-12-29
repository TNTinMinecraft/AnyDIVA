#include "physics/osage_snapshots.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace anydiva::rig;
using namespace anydiva::rig::physics_detail;
using Lookup = OsageSnapshots::Lookup;
using Result = OsageSnapshots::Result;
using Payload = std::array<OsageLocal, 4>;
constexpr OsageKey kA{3, 60000}, kB{3, 61000}, kC{4, 60000}, kMissing{3, 62000};

void Check(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 四个自由点的局部坐标和长度各不相同，验证消费完整拷贝了所有 40 字节。
Payload Points(float x) {
  Payload points{};
  for (auto& node : points) {
    node = {{x, 0, 0}, {.25f, 0, 0}, {.1f, .2f, .3f}, x * .01f};
    x += 1;
  }
  return points;
}

bool Same(const Payload& a, const Payload& b) {
  return std::memcmp(a.data(), b.data(), a.size() * sizeof(OsageLocal)) == 0;
}

// snapshot/check.py 中 A、C 的四个自由点匹配，B 只有三个。三者均不含根节点。
OsageSnapshots Tree() {
  OsageSnapshots snapshots;
  snapshots.Save(kA, Points(2));
  const auto b = Points(4);
  snapshots.Save(kB, std::span(b).first(3));
  snapshots.Save(kC, Points(6));
  return snapshots;
}

// 合成三次连续查询，再插入一个只置位的请求，最后按当前父关节还原位置与速度。
void RequestOrder() {
  auto snapshots = Tree();
  auto local = Points(10);
  Check(snapshots.Consume(local) == Result::kNone, "Unrequested restoration");
  Check(snapshots.Request(kMissing, 4) == Lookup::kMissing &&
            snapshots.Consume(local) == Result::kLocal &&
            Same(local, Points(10)),
        "Cold miss discarded local nodes");
  snapshots.Finish();
  Check(snapshots.Request(kA, 4) == Lookup::kMatch &&
            snapshots.Request(kB, 4) == Lookup::kCountMismatch &&
            snapshots.Request(kMissing, 4) == Lookup::kMissing,
        "Expected a match, size mismatch and key miss");
  snapshots.Request();
  Check(snapshots.Pending() == kA &&
            snapshots.Consume(local) == Result::kSnapshot &&
            !snapshots.Pending() && Same(local, Points(2)),
        "Later miss or unkeyed request cleared the match");
  Vec p, v;
  const auto parent =
      Mul(Translate({100, 20, 30}), RotZ(std::numbers::pi_v<float> * .5f));
  local.front().Restore(parent, p, v);
  Check(Length(p - Vec{100, 22, 30}) < 1.e-6f &&
            Length(v - Vec{0, .25f, 0}) < 1.e-6f,
        "Restored velocity included parent translation");
  Check(snapshots.Consume(local) == Result::kNone && snapshots.Requested() &&
            snapshots.Restored() && snapshots.Contains(kA) &&
            snapshots.Size() == 3,
        "Consumed the same request twice or lost the tree");
  snapshots.Finish();
  snapshots.Request(kA, 4);
  snapshots.Request(kC, 4);
  Check(snapshots.Consume(local) == Result::kSnapshot && Same(local, Points(6)),
        "Last matching key did not win");
}

// deep/case.py 的合成请求顺序。前一轮曾命中，下一轮仅未命中时应使用现有
// 局部副本。随后同轮收到两次有效请求，按请求次序决定优先级，不按帧号大小。
void SameStepPriority() {
  OsageSnapshots snapshots;
  const auto a = MakeOsageKey(3022, 618).value();
  const auto b = MakeOsageKey(3022, 619).value();
  const auto c = MakeOsageKey(3022, 620).value();
  auto local = Points(10);
  snapshots.Save(a, Points(2));
  snapshots.Save(b, std::span(local).first(2));
  snapshots.Request(a, local.size());
  snapshots.Request(b, local.size());
  snapshots.Request(c, local.size());
  Check(snapshots.Consume(local) == Result::kSnapshot && Same(local, Points(2)),
        "Miss superseded a valid same-motion request");
  snapshots.Finish();
  local = Points(8);
  snapshots.Request(c, local.size());
  Check(snapshots.Consume(local) == Result::kLocal && Same(local, Points(8)),
        "Cold request reused the previous step's match");
  snapshots.Finish();
  snapshots.Save(c, Points(6));
  snapshots.Request(c, local.size());
  snapshots.Request(a, local.size());
  Check(snapshots.Consume(local) == Result::kSnapshot && Same(local, Points(2)),
        "Earlier event frame lost to the larger lookup key");
  Check(WarmupIterations(20, -1) == 20 && WarmupIterations(20, 0) == 0 &&
            WarmupIterations(20, 3) == 3 && WarmupIterations(0, -1) == 60,
        "Warmup priority differs from 4C6999");
}

// 快照树在消费后继续存在。待用项可被原位替换，独立复制的检查点不得引用旧树。
void ReplaceAndReset() {
  auto snapshots = Tree();
  auto local = Points(10);
  snapshots.Request(kA, 4);
  auto checkpoint = snapshots;
  snapshots.Save(kA, Points(12));
  Check(snapshots.Size() == 3 &&
            snapshots.Consume(local) == Result::kSnapshot &&
            Same(local, Points(12)),
        "Pending lookup did not observe same-key replacement");
  snapshots.Reset();
  Check(!snapshots.Requested() && !snapshots.Restored() && !snapshots.Size(),
        "Reset retained flags or tree");
  checkpoint.Finish();
  Check(
      checkpoint.Pending() == kA && checkpoint.Consume(local) == Result::kNone,
      "Clearing frame flags altered the unconsumed entry");
  checkpoint.Request();
  Check(
      checkpoint.Consume(local) == Result::kSnapshot && Same(local, Points(2)),
      "Checkpoint contains an alias to another tree");
  checkpoint.Finish();
  checkpoint.Request(kC, 4);
  checkpoint.Save(kC, std::span(local).first(3));
  Check(checkpoint.Consume(local) == Result::kLocal && Same(local, Points(2)),
        "A resized pending entry overwrote a prefix");
  checkpoint.Finish();
  checkpoint.Request(kA, 4);
  checkpoint.Reset();
  Check(!checkpoint.Pending() && !checkpoint.Contains(kA),
        "Unloaded chain retained a pending key");
}

// 参考表只有不带引号的短字段，末列经常为空，必须保留尾逗号后的空串。
template <std::size_t N>
std::array<std::string, N> Fields(const std::string& line) {
  std::array<std::string, N> values;
  std::size_t start = 0;
  for (std::size_t i = 0; i < N; ++i) {
    const auto end = line.find(',', start);
    Check((end == std::string::npos) == (i + 1 == N), "Unexpected CSV layout");
    values[i] = line.substr(start, end - start);
    if (end != std::string::npos)
      start = end + 1;
  }
  return values;
}

std::string_view Name(std::optional<OsageKey> key) {
  if (!key)
    return {};
  Check(*key == kA || *key == kC, "Unexpected pending entry");
  return *key == kA ? "A" : "C";
}

// 将原版恢复请求按表内顺序送给同一条发链。逐步核对前后状态和实际复制的载荷。
void StateTable(const std::filesystem::path& dir) {
  std::ifstream input(dir / "state_cases.csv");
  std::string line;
  Check(bool(std::getline(input, line)), "Missing state_cases.csv");
  auto snapshots = Tree();
  auto local = Points(10);
  int step = 0;
  while (std::getline(input, line)) {
    if (line.ends_with('\r'))
      line.pop_back();
    const auto row = Fields<10>(line);
    const auto before = Name(snapshots.Pending());
    std::string_view lookup, used;
    if (row[1] == "query") {
      const auto key = MakeOsageKey(std::stoi(row[2]), std::stof(row[3]));
      const auto result = snapshots.Request(key.value(), local.size());
      lookup = result == Lookup::kMatch     ? "match"
               : result == Lookup::kMissing ? "no key"
                                            : "count mismatch";
    } else if (row[1] == "flag") {
      snapshots.Request();
    } else if (row[1] == "finish") {
      snapshots.Finish();
    } else if (row[1] == "consume") {
      const auto saved = local;
      const auto result = snapshots.Consume(local);
      if (result == Result::kSnapshot) {
        used = before;
        Check(Same(local, Points(used == "A" ? 2 : 6)), "Wrong snapshot data");
      } else {
        Check(Same(local, saved), "Unexpected local write");
        if (result == Result::kLocal)
          used = "local";
      }
    } else {
      throw std::runtime_error("Unknown snapshot action");
    }
    ++step;
    Check(step == std::stoi(row[0]) && before == row[4] && lookup == row[5] &&
              Name(snapshots.Pending()) == row[6] &&
              snapshots.Requested() == (row[7] == "1") &&
              snapshots.Restored() == (row[8] == "1") && used == row[9],
          "Snapshot state mismatch at step " + std::to_string(step));
  }
  Check(step == 13, "Incomplete state_cases.csv");
}

// 缓存只使用千分帧无符号键，不使用参数绑定时的整数帧。
void KeyTable(const std::filesystem::path& dir) {
  std::ifstream input(dir / "key_cases.csv");
  std::string line;
  Check(bool(std::getline(input, line)), "Missing key_cases.csv");
  int count = 0;
  while (std::getline(input, line)) {
    const auto row = Fields<4>(line);
    const auto frame = std::stof(row[0]);
    const auto key = MakeOsageKey(3, frame);
    Check(
        frame == std::stof(row[1]) && key && key->second == std::stoul(row[2]),
        "Wrong thousandth-frame key for " + row[0]);
    ++count;
  }
  Check(count == 10, "Incomplete key_cases.csv");
}

// 4C6999 先读取演员的正数准备轮次，再由非负事件参数覆盖。显式零不应回退。
void WarmupTable(const std::filesystem::path& dir) {
  std::ifstream input(dir / "warmup_cases.csv");
  std::string line;
  Check(bool(std::getline(input, line)), "Missing warmup_cases.csv");
  int count = 0;
  while (std::getline(input, line)) {
    const auto row = Fields<3>(line);
    Check(WarmupIterations(std::stoi(row[0]), std::stoi(row[1])) ==
              std::stoi(row[2]),
          "Wrong warmup count for " + line);
    ++count;
  }
  Check(count == 6, "Incomplete warmup_cases.csv");
}
}  // namespace

// 无参数只跑合成测试。附加参数指向本机 physics/deep/snapshot 目录。
int main(int argc, char** argv) try {
  RequestOrder();
  SameStepPriority();
  ReplaceAndReset();
  if (argc > 1) {
    StateTable(argv[1]);
    KeyTable(argv[1]);
    WarmupTable(argv[1]);
    std::cout << "OSG snapshot states=13 keys=10 warmups=6\n";
  }
  std::cout << "OSG snapshots passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
