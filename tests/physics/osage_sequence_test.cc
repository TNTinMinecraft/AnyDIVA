#include "physics/osage_sequence.h"

#include <array>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <vector>

namespace {
using anydiva::rig::physics_detail::SequencePlan;

struct Step {
  int frame;
  bool wrapped{}, save{}, alias{};
  bool operator==(const Step&) const = default;
};

// 首个不一致立即终止，避免错误的终止条件把回归测试本身变成无限循环。
void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

// 依次比较准备帧、实际推进与保存标志。结束后重复读取不能改写调用方输出。
void Expect(SequencePlan& plan, int previous, const std::vector<Step>& steps) {
  Check(plan.Previous() == previous, "Incorrect context frame");
  Step actual{};
  for (const auto& step : steps) {
    Check(!plan.Empty() && plan.Next(actual.frame, actual.wrapped, actual.save,
                                     actual.alias),
          "Unexpected end of sequence");
    Check(actual == step, "Incorrect frame or dispatch flags");
  }
  const Step sentinel{99, true, true, true};
  actual = sentinel;
  Check(
      plan.Empty() && plan.Previous() == previous &&
          !plan.Next(actual.frame, actual.wrapped, actual.save, actual.alias) &&
          actual == sentinel,
      "Completed sequence still active");
}

// 4C6E12 仅在第一目标耗尽预演次数后才保存。第一轮的前置帧不会额外发回绕事件。
void LeadIn() {
  std::set<int> seen;
  SequencePlan short_clip(5, 6, std::array{1, 3}, seen);
  Expect(
      short_clip, 3,
      {{0}, {1}, {2}, {3}, {0, true}, {1, false, true}, {2}, {3, false, true}});
  for (int count : {0, -1, 60}) {
    seen.clear();
    SequencePlan normal(101, count, std::array{0}, seen);
    std::vector<Step> expected;
    for (int i = 41; i < 100; ++i)
      expected.push_back({i});
    expected.push_back({0, true, true});
    Expect(normal, 40, expected);
  }
  seen.clear();
  SequencePlan single(2, 3, std::array{1}, seen);
  Expect(single, 0, {{0}, {0, true}, {0, true, true, true}});
}

// 目标按输入次序处理。4C6E76 向后跳时不遍历中间帧，也不触发自然回绕。
void GroupOrder() {
  std::set<int> seen{3};
  std::vector<int> targets{3, 5, 2, 1, 2, 7, 0, 4};
  SequencePlan plan(7, 1, targets, seen);
  targets.clear();
  Check(seen == std::set<int>({0, 1, 2, 3, 4, 5}),
        "Expected normalized targets in group cache");
  Expect(plan, 4,
         {{5, false, true},
          {2, false, true},
          {1, false, true},
          {0, false, true},
          {1},
          {2},
          {3},
          {4, false, true}});
  SequencePlan duplicate(7, 1, std::array{6, 8, 3}, seen);
  Expect(duplicate, -1, {});
  seen.clear();
  SequencePlan next_motion(7, 1, std::array{3}, seen);
  Expect(next_motion, 2, {{3, false, true}});
}

// 末帧标记在整组扫描期间生成。零先出现、L 后出现时也必须先存 L 再存零。
void Alias() {
  std::set<int> seen;
  SequencePlan both(6, 2, std::array{0, 5, 10}, seen);
  Expect(both, 3, {{4}, {0, true, true, true}});
  Check(seen == std::set<int>{0}, "Alias was inserted as a separate target");
  seen.clear();
  SequencePlan twice(6, 1, std::array{10}, seen);
  Expect(twice, 4, {{0, false, true}});
  SequencePlan prior_zero(6, 1, std::array{5, 2}, seen);
  Expect(prior_zero, 1, {{2, false, true}});
  seen.clear();
  SequencePlan descending(6, 1, std::array{4, 5}, seen);
  Expect(descending, 3, {{4, false, true}, {0, false, true, true}});
}

// 检验整批拒绝。即使前几项已读入，后续超限也不能污染下一轮动作准备。
void Limits() {
  const auto reject = [](int frames, int count,
                         const std::vector<int>& targets) {
    std::set<int> seen{9};
    SequencePlan plan(frames, count, targets, seen);
    Expect(plan, -1, {});
    Check(seen == std::set<int>{9}, "Invalid input changed seen frames");
  };
  reject(21, 60, {});
  reject(1, 60, {0});
  reject(-1, 60, {0});
  reject(65536, 1, {1});
  reject(65535, std::numeric_limits<int>::max(), {7});
  reject(10, 1, {3, -1});
  reject(10, 1, {3, std::numeric_limits<int>::max()});
  reject(10, 1, std::vector<int>(65536));
  reject(65535, 10, {0, 65533, 1, 65532});
  std::set<int> seen;
  SequencePlan largest(65535, 1, std::array{1 << 24}, seen);
  Expect(largest, 511, {{512, false, true}});
}
}  // namespace

// 测试只依赖标准库，不加载 ROM，也不运行物理解算器。
int main() try {
  LeadIn();
  GroupOrder();
  Alias();
  Limits();
  std::cout << "OSG sequence tests passed\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << "osage_sequence_test " << e.what() << '\n';
  return 1;
}
