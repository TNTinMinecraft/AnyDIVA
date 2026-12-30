#include "actors/garment.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "animation/motion_internal.h"
#include "physics/physics_skin.h"
#include "platform/number.h"

namespace anydiva {
namespace {

using rig::Mat;
using rig::Vec;

constexpr float kRadiansPerDegree = std::numbers::pi_v<float> / 180;
constexpr int kStackCapacity = 32;

enum class Op {
  kNumber,
  kVariable,
  kSqrt,
  kNeg,
  kAv,
  kSine,
  kCosine,
  kAdd,
  kSubtract,
  kMultiply,
  kDivide,
  kMin,
  kMax,
  kLe,
  kGe,
  kSelect
};

struct Term {
  Op op;
  float number{};
  int joint{}, channel{};

  // 同名骨仅在操作和参数完全一致时才可以共享。
  bool operator==(const Term&) const = default;
};

struct Formula {
  int channel{};  // 通道 0–2 为平移，3–5 为旋转，6–8 为缩放。
  std::vector<Term> terms;

  // 同时核对目标通道和已解析的变量编号。
  bool operator==(const Formula&) const = default;
};

// 将原始 EXP 后缀表达式编译成有界栈指令，并提前解析局部姿态变量引用。
// 参照 Rig.Expressions.cs，未知操作、缺失骨骼或栈深异常时放弃整根辅助骨。
template <class Lookup>
bool Compile(const std::string& text, Formula& program, Lookup lookup) {
  if (text.size() > 2048)
    return false;
  std::istringstream in(text);
  std::string kind, arg;
  if (!(in >> kind >> program.channel) || kind != "=" ||
      unsigned(program.channel) >= 9)
    return false;

  int depth = 0;
  while (in >> kind) {
    if (!(in >> arg))
      return false;
    Term term{};
    if (kind == "n") {
      auto end = arg.data() + arg.size();
      auto [p, ec] = platform::FromChars(arg.data(), end, term.number);
      if (p != end || ec != std::errc() || !std::isfinite(term.number))
        return false;
      term.op = Op::kNumber;
      ++depth;
    } else if (kind == "v") {
      // 变量名前的数字指定局部通道，0–2 是位置（米），3–5 是欧拉角（度）。
      if (arg.size() < 3 || arg[1] != '.' || arg[0] < '0' || arg[0] > '5')
        return false;
      term.op = Op::kVariable;
      term.joint = lookup(arg.substr(2));
      if (term.joint < 0)
        return false;
      term.channel = arg[0] - '0';
      ++depth;
    } else if (kind == "f" && depth >= 1) {
      if (arg == "neg")
        term.op = Op::kNeg;
      else if (arg == "sqrt")
        term.op = Op::kSqrt;
      else if (arg == "av")
        term.op = Op::kAv;
      else if (arg == "sin")
        term.op = Op::kSine;
      else if (arg == "cos")
        term.op = Op::kCosine;
      else
        return false;
    } else if (kind == "g" && depth >= 2) {
      if (arg == "+")
        term.op = Op::kAdd;
      else if (arg == "-")
        term.op = Op::kSubtract;
      else if (arg == "*")
        term.op = Op::kMultiply;
      else if (arg == "/")
        term.op = Op::kDivide;
      else if (arg == "min")
        term.op = Op::kMin;
      else if (arg == "max")
        term.op = Op::kMax;
      else if (arg == "<=")
        term.op = Op::kLe;
      else if (arg == ">=")
        term.op = Op::kGe;
      else
        return false;
      --depth;
    } else if (kind == "h" && arg == "cond" && depth >= 3) {
      // MIK072 袖口使用角度阈值，入栈顺序为条件、真值、假值。
      term.op = Op::kSelect;
      depth -= 2;
    } else {
      return false;
    }
    if (depth > kStackCapacity)
      return false;
    program.terms.push_back(term);
  }
  return depth == 1;
}

// 原始袖裙包含不参与蒙皮的中间骨，保留它们的模型空间姿态供物理层读取。
bool SleeveOrSkirt(std::string_view name) {
  return name.starts_with("n_") &&
         (name.find("sleeve_") != name.npos ||
          name.find("sode_") != name.npos || name.find("skirt") != name.npos);
}

// 按 ROM 骨名识别领口、肩窝、肘部、分区袖口和手套。collor 是资源中的另一种拼写。
// 这些辅助骨只在当前对象有逆绑定时写入蒙皮，不覆盖骨库和物理链的姿态。
bool UpperBodySkin(std::string_view name) {
  if (!name.ends_with("_wj_ex"))
    return false;
  return name.starts_with("n_kubi_b_") || name.starts_with("n_kubi_f_") ||
         name.starts_with("n_neck_") || name.starts_with("n_collar_") ||
         name.starts_with("n_collor_") || name.starts_with("n_waki_") ||
         name.starts_with("n_hiji_scale_") || name.starts_with("n_te_l_") ||
         name.starts_with("n_te_r_") || name.starts_with("n_snaka_") ||
         name == "n_tte_l_wj_ex" || name == "n_tte_r_wj_ex";
}

// 脚踝 EXP 从小腿终点起算，脚趾 EXP 再继承该辅助踝骨。二者各有自己的
// 平移及逆绑定，直接套用同侧身体骨的蒙皮矩阵会丢失鞋型对应的偏移。
bool FootSkin(std::string_view name) {
  return name == "n_asi_l_wj_ex" || name == "n_asi_r_wj_ex" ||
         name == "n_toe_l_wj_ex" || name == "n_toe_r_wj_ex";
}

// 夹克及长衣下摆用大腿局部角度控制分片。仅对 OSG 实际引用的根输出绝对姿态，
// 其余分片由父子依赖或蒙皮表决定是否参与计算。
bool Hem(std::string_view name) {
  return name.starts_with("n_jacket_") || name.starts_with("n_jacketvr_") ||
         name.starts_with("n_long_") || name.starts_with("n_outer_") ||
         name.starts_with("n_suit_") || name.starts_with("n_suit2_") ||
         name.starts_with("n_koshi_frill_");
}

// 轴编号由编译期的通道检查保证为 0、1 或 2。
float& Channel(Vec& v, int axis) {
  return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
}

// 求值过程只使用本帧姿态。EXP 按度计算三角函数，av 按原始单位换算乘 0.1。
// 编译阶段已验证每条指令所需的栈深，非有限结果交给调用方保留默认通道。
template <class Variable>
float Evaluate(const Formula& program, Variable variable) {
  float stack[kStackCapacity];
  int n = 0;
  for (const auto& term : program.terms) {
    switch (term.op) {
      case Op::kNumber:
        stack[n++] = term.number;
        break;
      case Op::kVariable:
        stack[n++] = variable(term.joint, term.channel);
        break;
      case Op::kSqrt:
        stack[n - 1] = std::sqrt(stack[n - 1]);
        break;
      case Op::kNeg:
        stack[n - 1] = -stack[n - 1];
        break;
      case Op::kAv:
        stack[n - 1] *= .1f;
        break;
      case Op::kSine:
        stack[n - 1] =
            std::sin(std::fmod(stack[n - 1], 360.f) * kRadiansPerDegree);
        break;
      case Op::kCosine:
        stack[n - 1] =
            std::cos(std::fmod(stack[n - 1], 360.f) * kRadiansPerDegree);
        break;
      case Op::kAdd:
        stack[n - 2] += stack[n - 1];
        --n;
        break;
      case Op::kSubtract:
        stack[n - 2] -= stack[n - 1];
        --n;
        break;
      case Op::kMultiply:
        stack[n - 2] *= stack[n - 1];
        --n;
        break;
      case Op::kDivide:
        stack[n - 2] /= stack[n - 1];
        --n;
        break;
      case Op::kMin:
        stack[n - 2] = std::min(stack[n - 2], stack[n - 1]);
        --n;
        break;
      case Op::kMax:
        stack[n - 2] = std::max(stack[n - 2], stack[n - 1]);
        --n;
        break;
      case Op::kLe:
        stack[n - 2] = stack[n - 2] <= stack[n - 1];
        --n;
        break;
      case Op::kGe:
        stack[n - 2] = stack[n - 2] >= stack[n - 1];
        --n;
        break;
      case Op::kSelect:
        stack[n - 3] = stack[n - 3] != 0 ? stack[n - 2] : stack[n - 1];
        n -= 2;
        break;
    }
    if (!std::isfinite(stack[n - 1]))
      return stack[n - 1];
  }
  return stack[0];
}

}  // namespace

// 辅助骨的局部初值和逆绑定来自对象自身，world 为角色模型空间矩阵。
// 上游骨先加入数组，采样时无需递归，也不再持有归档中字符串或矩阵的指针。
struct GarmentDrivers::Driver {
  enum class Output { kInternal, kSkinOnly, kJoint } output = Output::kInternal;
  std::string name;
  int parent{};
  int position_source = -1;
  bool uses_position_constraint{};
  Vec translation, rotation, scale;
  std::vector<Formula> programs;
  bool weighted{};
  Mat inverse_bind{}, world{};
  Vec local_position{}, angles{};

  // 头部与上衣可能共用同一圈领口。必须同时匹配父骨、初值、表达式和逆绑定。
  // 上游依赖若属于不同对象，编号不同，安全地视为不兼容。
  bool SameBinding(const Driver& other) const {
    auto same = [](Vec a, Vec b) {
      return a.x == b.x && a.y == b.y && a.z == b.z;
    };
    return output == other.output && weighted == other.weighted &&
           parent == other.parent && position_source == other.position_source &&
           same(translation, other.translation) &&
           same(rotation, other.rotation) && same(scale, other.scale) &&
           programs == other.programs && inverse_bind == other.inverse_bind;
  }
};

// 在 Driver 定义完整后生成特殊成员函数，使调用方无需包含表达式和 ROM 读取实现。
GarmentDrivers::GarmentDrivers() = default;
GarmentDrivers::~GarmentDrivers() = default;
GarmentDrivers::GarmentDrivers(const GarmentDrivers&) = default;
GarmentDrivers& GarmentDrivers::operator=(const GarmentDrivers&) = default;
GarmentDrivers::GarmentDrivers(GarmentDrivers&&) noexcept = default;
GarmentDrivers& GarmentDrivers::operator=(GarmentDrivers&&) noexcept = default;

// 读取单个对象的 EXP、位置约束和逆绑定表。各对象的依赖只在本对象内递归解析。
void GarmentDrivers::Append(const MotionPlayer& motion,
                            const rig::SkinSource& source) {
  rig::physics_detail::SkinReader r(source);
  if (!r.extra)
    return;

  struct Block {
    std::size_t offset;
    bool position;
  };

  std::unordered_map<std::string, Block> blocks;
  std::unordered_set<std::string> anchors;
  bool has_position = false;
  for (std::size_t it = r.U32(r.extra + 20), n = 0; it && r.U32(it + 4);
       it += 8) {
    r.Require(++n <= 16384, "Unterminated garment block list");
    auto type = r.Name(it);
    auto block = r.U32(it + 4);
    if (type == "exp") {
      blocks.try_emplace(r.Name(block + 40), Block{block, false});
    } else if (type == "cns" && r.Name(block + 40) == "position" &&
               r.U32(block + 48) == 1) {
      // 已核实的 position 记录在 +44 命名输出，+52 引用位置源。
      // 其他约束模式继续由模型自身挂接，不将类型名误读为 EXP 骨名。
      blocks.try_emplace(r.Name(block + 44), Block{block, true});
      has_position = true;
    } else if (type == "osg" && r.U32(block + 44) &&
               !r.Symbol(block + 48).empty()) {
      anchors.insert(r.Name(block));
    }
  }
  if (blocks.empty())
    return;

  std::unordered_map<std::string, int> resolved;
  // 骨库节点优先，例如 MIK065 的 n_naka_l_ex 在对象中也有同名 EXP。
  // 展开前写入 -1 阻断循环引用，只有父骨和全部变量都解析成功才分配编号。
  auto resolve = [&](auto&& self, const std::string& name, int depth) -> int {
    int bone = motion.Find(name);
    if (bone >= 0)
      return bone;
    auto it = blocks.find(name);
    if (it == blocks.end() || depth > 64)
      return -1;
    auto [slot, created] = resolved.try_emplace(name, -1);
    if (!created)
      return slot->second;

    const auto [block, position] = it->second;
    Driver driver;
    driver.name = name;
    auto dependency = [&](const std::string& key) {
      int id = self(self, key, depth + 1);
      if (id >= kSkeletonSize &&
          drivers_[id - kSkeletonSize].uses_position_constraint)
        driver.uses_position_constraint = true;
      return id;
    };
    driver.parent = dependency(r.Name(block));
    if (driver.parent < 0)
      return -1;
    driver.translation = r.ReadVector(block + 4);
    driver.rotation = r.ReadVector(block + 16);
    driver.scale = r.ReadVector(block + 28);
    if (position) {
      driver.position_source = dependency(r.Name(block + 52));
      if (driver.position_source < 0)
        return -1;
      driver.uses_position_constraint = true;
    }
    auto count = position ? 0u : r.U32(block + 44);
    if (count > 9)
      return -1;
    for (unsigned i = 0; i < count; ++i) {
      auto text = r.Name(block + 48 + 4 * i);
      // LUK028 的中间骨将 X 缩放赋给自身，保留原值即可。
      if (text.empty() || text == "= 6 v 6." + name)
        continue;

      // MIK009、010、079 的裙摆使用带后缀 1 或 2 的大腿变量。
      // 原名在骨库和当前对象都不存在时，才允许这四个名称退回无编号版本。
      auto lookup = [&](const std::string& key) {
        int id = dependency(key);
        if (id >= 0 || blocks.contains(key))
          return id;
        if (key == "n_momo_a_l_wj_cd_ex1" || key == "n_momo_a_l_wj_cd_ex2" ||
            key == "n_momo_a_r_wj_cd_ex1" || key == "n_momo_a_r_wj_cd_ex2")
          return motion.Find(std::string_view(key).substr(0, key.size() - 1));
        return -1;
      };
      if (!Compile(text, driver.programs.emplace_back(), lookup))
        return -1;
    }

    int id = kSkeletonSize + int(drivers_.size());
    drivers_.push_back(std::move(driver));
    return resolved[name] = id;
  };

  // 先解析实际物理锚点，再补齐蒙皮表中的辅助骨。由此跳过未使用的同名前缀。
  for (const auto& [name, block] : blocks) {
    bool anchor = anchors.contains(name);
    bool garment = SleeveOrSkirt(name) || (anchor && Hem(name));
    if (!garment && !(anchor && has_position))
      continue;
    int id = resolve(resolve, name, 0);
    if (id < kSkeletonSize)
      continue;
    auto& driver = drivers_[id - kSkeletonSize];
    // 只有真实 OSG 父骨且依赖该约束的驱动才可以额外写出公共关节。
    if (garment || driver.uses_position_constraint)
      driver.output = Driver::Output::kJoint;
  }

  // 非蒙皮骨也可驱动 OSG 根。只有出现在蒙皮骨表中的关节需要乘逆绑定矩阵。
  auto names = r.U32(r.skin + 8), binds = r.U32(r.skin + 4),
       count = r.U32(r.skin + 16);
  r.Require(count <= 65536, "Invalid garment palette");
  for (unsigned i = 0; i < count; ++i) {
    auto name = r.Name(names + 4 * i);
    const auto block = blocks.find(name);
    if (block == blocks.end())
      continue;
    // 只有本对象显式绑定且含 EXP 的辅助骨可写出足部蒙皮。无权重的
    // 中间踝骨由 resolve 沿父链求值，不向骨库和碰撞体导出重复关节。
    const bool foot = FootSkin(name) && !block->second.position &&
                      r.U32(block->second.offset + 44) != 0;
    const bool skin = UpperBodySkin(name) || Hem(name) || foot;
    if (!skin && !resolved.contains(name))
      continue;
    int id = resolve(resolve, name, 0);
    if (id < kSkeletonSize)
      continue;
    auto& driver = drivers_[id - kSkeletonSize];
    if (skin && driver.output == Driver::Output::kInternal)
      driver.output = Driver::Output::kSkinOnly;
    driver.weighted = true;
    driver.inverse_bind = r.Matrix(binds + 64 * i);
  }
}

// 换装会改变驱动依赖及逆绑定，先丢弃旧姿态并按当前角色重新获取父节点索引。
void GarmentDrivers::Load(const MotionPlayer& motion,
                          std::span<const rig::SkinSource> objects) {
  drivers_.clear();
  motion.Hierarchy(parents_);
  for (const auto& object : objects)
    Append(motion, object);

  // 帧数据按骨名索引，不能让加载顺序决定同名关节的姿态。完全相同的绑定只输出
  // 一次。其余冲突保留对象内部计算，但不写公共帧，让模型沿用本来的挂接。
  std::unordered_map<std::string_view, Driver*> outputs;
  for (auto& driver : drivers_) {
    if (driver.output == Driver::Output::kInternal)
      continue;
    auto [it, inserted] = outputs.try_emplace(driver.name, &driver);
    if (inserted)
      continue;
    if (!driver.SameBinding(*it->second))
      it->second->output = Driver::Output::kInternal;
    driver.output = Driver::Output::kInternal;
  }
}

// 统计含中间节点的已解析驱动，供 ROM 回归检查使用。
std::size_t GarmentDrivers::size() const {
  return drivers_.size();
}

// 每次从对象初始变换开始计算，保证跳转和物理回放不会沿用前一帧的表达式值。
void GarmentDrivers::Sample(const MotionPlayer& motion,
                            rig::PhysicsFrame& frame) {
  Sample(motion.world, frame);
}

void GarmentDrivers::Sample(const std::array<rig::Mat, 201>& joints,
                            rig::PhysicsFrame& frame) {
  if (drivers_.empty())
    return;
  std::array<Vec, kSkeletonSize> local_angles, local_positions;
  std::array<bool, kSkeletonSize> cached{};

  auto matrix = [&](int id) -> const Mat& {
    return id < kSkeletonSize ? joints[id] : drivers_[id - kSkeletonSize].world;
  };
  // 辅助骨直接复用上游求值后的局部量。普通骨只在第一次引用时转入父空间。
  auto variable = [&](int joint, int channel) {
    if (joint >= kSkeletonSize) {
      auto& driver = drivers_[joint - kSkeletonSize];
      return channel < 3
                 ? Channel(driver.local_position, channel)
                 : Channel(driver.angles, channel - 3) / kRadiansPerDegree;
    }
    if (!cached[joint]) {
      auto local = joints[joint];
      if (parents_[joint] >= 0)
        local = rig::Mul(rig::Inverse(joints[parents_[joint]]), local);
      local_positions[joint] = rig::Pos(local);
      local_angles[joint] = mot::Angles(local);
      cached[joint] = true;
    }
    return channel < 3
               ? Channel(local_positions[joint], channel)
               : Channel(local_angles[joint], channel - 3) / kRadiansPerDegree;
  };

  for (auto& driver : drivers_) {
    const auto& parent = matrix(driver.parent);
    Vec p = driver.translation, r = driver.rotation, s = driver.scale;
    // 源骨和输出骨可能分别挂在手臂、胸部。只把源骨原点投到输出骨的
    // 父空间，保留本骨旋转和缩放，供后续 EXP 计算中点及距离。
    if (driver.position_source >= 0)
      p = rig::TransformPoint(rig::Inverse(parent),
                              rig::Pos(matrix(driver.position_source)));
    for (const auto& f : driver.programs) {
      float value = Evaluate(f, variable);
      if (!std::isfinite(value))
        continue;
      if (f.channel < 3)
        Channel(p, f.channel) = value;
      else if (f.channel < 6)
        Channel(r, f.channel - 3) = value * kRadiansPerDegree;
      else
        Channel(s, f.channel - 6) = value;
    }
    driver.local_position = p;
    driver.angles = r;

    // 列向量顺序为父姿态 × 平移 × 旋转 × 缩放。角色在舞台上的变换由外层应用。
    Mat local = rig::Mul(mot::Rotation(r), rig::Scale(s));
    local[12] = p.x;
    local[13] = p.y;
    local[14] = p.z;
    driver.world = rig::Mul(parent, local);

    if (driver.output == Driver::Output::kInternal)
      continue;
    if (driver.output == Driver::Output::kJoint)
      frame.joints[driver.name] = driver.world;
    if (driver.weighted)
      frame.skin[driver.name] = rig::Mul(driver.world, driver.inverse_bind);
  }
}
}  // namespace anydiva
