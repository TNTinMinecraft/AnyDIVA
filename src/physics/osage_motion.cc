#include "physics/osage_motion.h"

#include <bit>
#include <charconv>
#include <limits>

#include "physics/solver_common.h"
#include "resources/asset_io.h"
#include "resources/rom.h"

namespace anydiva::rig {
namespace {
using Text = std::string_view;

// 原包静态覆盖的最大值为 180，事件覆盖为 60。防止畸形幅值阻塞预演线程。
constexpr int kMaxPreparationIterations = 65535;

struct StaticPreparation {
  int mode = -1;
  int iterations = -1;
};

// 小端表不要求自然对齐。调用者已验证对应字段及其所在记录的完整长度。
std::uint16_t HalfWord(std::span<const std::uint8_t> bytes, int p) {
  return std::uint16_t(bytes[p]) | (std::uint16_t(bytes[p + 1]) << 8);
}

int Word(std::span<const std::uint8_t> bytes, int p) {
  const std::uint32_t bits =
      HalfWord(bytes, p) | (std::uint32_t(HalfWord(bytes, p + 2)) << 16);
  return std::bit_cast<std::int32_t>(bits);
}

// 18ACB88D…18ACB903 把磁盘 +0x14 的 8 字节记录展开到运行时 +0x18，
// 每个载荷偏移相对同一内嵌表。18BAEEFD 读取，4F1F20 经 C135C0 按类型分派。
StaticPreparation ReadPreparation(std::span<const std::uint8_t> bytes, int at) {
  const int size = int(bytes.size());
  if (at < 16 || at > size - 8)
    return {};
  // 189E4973 先复位为 -1。4F2040 累加 +0x16 的无符号权重，和为零时不写。
  // 原包每个有模式的动作仅一条。不同模式均有正权重时，4F20DF 使用共享随机流，
  // 静态解码不能推定其结果，保留复位值。多个同模式候选仍有确定结果。
  StaticPreparation result;
  bool selected = false, ambiguous = false;
  for (int n = 0; n < 65536 && at <= size - 8; ++n, at += 8) {
    const int type = Word(bytes, at);
    const int data = Word(bytes, at + 4);
    if (type < 0) {
      if (ambiguous)
        result.mode = -1;
      return result;
    }
    if (data < 16 || data >= size)
      return {};
    if (type == 0x44) {
      // 189E4BD2 复位 +1CF4，4F24F0 只让正数覆盖前值。连续预演和固定预演共用。
      if (data > size - 4)
        return {};
      const int count = Word(bytes, data);
      if (count > 0 && count <= kMaxPreparationIterations)
        result.iterations = count;
      continue;
    }
    if (type != 0)
      continue;
    // 4F214B…4F21AB 读取至 +0x1B。首个有符号短整数写到演员 +19C8+58。
    if (data > size - 0x1c)
      return {};
    if (HalfWord(bytes, data + 0x16) == 0)
      continue;
    const int value = std::bit_cast<std::int16_t>(HalfWord(bytes, data));
    if (selected && result.mode != value)
      ambiguous = true;
    result.mode = value;
    selected = true;
  }
  return {};  // 未找到完整的结束记录。
}

// 可选参数缺失、溢出或包含非数字后缀时使用零，调用点再按字段限制范围。
int Integer(Text s) {
  if (s.empty())
    return 0;
  int value = 0;
  auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), value);
  return e == std::errc{} && p == s.data() + s.size() ? value : 0;
}

// 两份表独立挂载。一份文件缺失或路径无效时，另一份仍能决定本链的归属。
solver::Parameters ReadTable(const Rom& rom, Text path) {
  solver::Parameters table;
  try {
    table.Read(rom.Local(path));
  } catch (const std::runtime_error&) {
    return {};
  }
  return table;
}

// 仅展开 length 内的记录。上限覆盖原始 202 件装备、10 类及每类根表，并限制坏表循环。
int TableLength(const solver::Parameters& table, const std::string& prefix,
                int limit) {
  return std::clamp(Integer(table.Name(prefix + "length")), 0, limit);
}

}  // namespace

OsageMotion OsageMotion::Load(const Rom& rom, Text set, int motion_id) {
  if (motion_id < 0 || set.empty() || set.size() > 240 ||
      set.find_first_not_of(
          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
          Text::npos)
    return {};
  try {
    auto path = rom.Local("rob/mothead_" + std::string(set) + ".bin");
    AssetInput in(path, std::ios::binary | std::ios::ate);
    auto length = in.tellg();
    if (length < 64 || length > (32 << 20))
      return {};
    in.seekg(0);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    if (!in.read(reinterpret_cast<char*>(bytes.data()), length))
      return {};
    return Decode(bytes, motion_id);
  } catch (const std::runtime_error&) {
    return {};
  }
}

OsageMotion OsageMotion::Decode(std::span<const std::uint8_t> bytes,
                                int motion_id) {
  if (motion_id < 0 || bytes.size() < 64 || bytes.size() > (32u << 20))
    return {};
  auto word = [&](int p) { return Word(bytes, p); };
  // 第二版的偏移相对内嵌表起点。索引是动作的数据库 ID，并非片段序号。
  if (word(0) == 2) {
    int origin = word(4);
    if (origin < 0 || origin > int(bytes.size()) - 16)
      return {};
    bytes = bytes.subspan(origin);
  }
  int size = int(bytes.size());
  int first = word(4), last = word(8), table = word(12);
  if (first < 0 || motion_id < first || motion_id > last || table < 16 ||
      table + 4LL * (std::int64_t(last) - first + 1) > size)
    return {};
  int entry = word(table + 4 * (motion_id - first));
  if (entry < 16 || entry > size - 32)
    return {};
  OsageMotion result;
  result.motion_id_ = motion_id;
  const auto preparation = ReadPreparation(bytes, word(entry + 0x14));
  result.preparation_mode_ = preparation.mode;
  result.preparation_iterations_ = preparation.iterations;
  // 静态表和逐帧事件表独立。仅有静态设置的动作也必须保留其模式。
  int at = word(entry + 0x18);
  if (at < 16 || at > size - 12)
    return result;
  auto scalar = [&](int offset, float low, float high, float fallback = 0) {
    float x = std::bit_cast<float>(word(offset));
    return std::isfinite(x) ? std::clamp(x, low, high) : fallback;
  };
  for (int n = 0; n < 65536 && at <= size - 12; ++n, at += 12) {
    int op = word(at), frame = word(at + 4), p = word(at + 8);
    if (op < 0 || op > 255)
      break;
    if (frame < 0)
      continue;
    if (op == 0x40 && frame == 0) {
      result.suppress_default_zero_ = true;
    } else if (op == 0x41 && p >= 0 && p <= size - 4) {
      // 4C76C0 空载荷显式指定 60 次。负值回退演员轮次，零则仍保存但不预演。
      const int count = p ? word(p) : 60;
      result.preparations_.push_back(
          {frame, count < 0 || count > kMaxPreparationIterations ? -1 : count});
    } else if (op == 0x42 && p > 0 && p <= size - 4) {
      // 4F10E0 只读一个 float，经 509F80 与 DSC 70 共用步长。负值留到采样时再解析。
      const float scale = std::bit_cast<float>(word(p));
      if (std::isfinite(scale))
        result.step_keys_.push_back({frame, scale});
    } else if (op == 0x47 && p > 0 && p <= size - 8) {
      // 4F1200 传递类型字节和 +4 的单精度系数。类型 0 会覆盖此前两个分组。
      const int type = bytes[p];
      const float amount = std::bit_cast<float>(word(p + 4));
      if (type <= 2 && std::isfinite(amount))
        result.follow_keys_.push_back(
            {frame, type, std::clamp(amount, 0.f, 1.f)});
    } else if (op == 0x48 && p > 0 && p <= size - 27) {
      // A539F 写 DBB770[48h]。4F1210 只读取 XYZ 和 +18h 的三个分轴开关。
      Vec center{std::bit_cast<float>(word(p)),
                 std::bit_cast<float>(word(p + 4)),
                 std::bit_cast<float>(word(p + 8))};
      if (std::isfinite(center.x) && std::isfinite(center.y) &&
          std::isfinite(center.z))
        result.size_pivots_.push_back(
            {frame,
             center,
             {bytes[p + 24] != 0, bytes[p + 25] != 0, bytes[p + 26] != 0}});
    } else if (op == 0x4a && p > 0 && p <= size - 2) {
      // 4F63B0 只读两个字节。组 0 是左发束，非广播；零值是显式恢复接触。
      const int part = std::bit_cast<std::int8_t>(bytes[p]);
      if (part >= 0 && part < int(kGroupCount))
        result.bound_keys_[part].push_back({frame, bytes[p + 1] != 0});
    } else if (op == 0x4f && p > 0 && p < size) {
      // 只有第一个字节是编号，紧邻的第二字节可以是 FF。
      int id = bytes[p];
      result.collisions_.push_back({frame, id == 255 ? -1 : id});
    } else if (op == 0x3e || op == 0x4b) {
      // 4F1560 的全局记录只有 52 字节。空间和波形位置不同，也没有逐节倍率尾部。
      const bool global = op == 0x4b;
      if (p <= 0 || p > size - (global ? 52 : 64))
        continue;
      unsigned part = global ? kGroupCount : bytes[p + 4];
      if (!global && part >= kGroupCount)
        continue;
      Cue cue;
      cue.frame = frame;
      const auto space = bytes[p + (global ? 4 : 5)];
      // 18D1AE2C / 4F63F0 作无符号比较。撤销也必须按原顺序提交默认记录，
      // 不能混入载荷里的时长、向量和倍率，或丢掉这次写入。
      if (space >= Spaces{}.size()) {
        result.tracks_[part].push_back(cue);
        ++result.count_;
        continue;
      }
      cue.duration = word(p);
      cue.gain_duration = global ? 0 : word(p + 60);
      cue.compensate_gravity = !global && bytes[p + 6] != 0;
      cue.wave = std::bit_cast<std::int8_t>(bytes[p + (global ? 5 : 7)]);
      // 三个连续的向量分别为基础力、相对振幅和波形偏置。偏置不直接叠到基础力上。
      auto triple = [&](int offset, float limit) -> Vec {
        return {scalar(p + offset, -limit, limit),
                scalar(p + offset + 4, -limit, limit),
                scalar(p + offset + 8, -limit, limit)};
      };
      cue.amplitude = triple(20, 16);
      cue.bias = triple(32, 16);
      cue.frequency = scalar(p + 44, -60, 60, 1);
      cue.phase = scalar(p + 48, -16, 16);
      auto& e = cue.value;
      e.space = space;
      e.active = true;
      e.force = triple(8, .2f);
      if (!global)
        e.strength = scalar(p + 52, 0, 8, 1);
      // 4815F0 的 q 逐节相乘。部分原始键让发梢比发根受到更强的外力，
      // 实际 MOTHEAD 的上界为 1.5。它与装备自身的轴向恢复力系数相互独立。
      if (!global)
        e.gain = scalar(p + 56, 0, 1.5f, 1);
      result.tracks_[part].push_back(cue);
      ++result.count_;
    }
  }
  std::stable_sort(result.preparations_.begin(), result.preparations_.end(),
                   [](const Preparation& a, const Preparation& b) {
                     return a.frame < b.frame;
                   });
  for (auto& track : result.tracks_)
    std::stable_sort(
        track.begin(), track.end(),
        [](const Cue& a, const Cue& b) { return a.frame < b.frame; });
  std::stable_sort(
      result.follow_keys_.begin(), result.follow_keys_.end(),
      [](const FollowKey& a, const FollowKey& b) { return a.frame < b.frame; });
  std::stable_sort(
      result.step_keys_.begin(), result.step_keys_.end(),
      [](const StepKey& a, const StepKey& b) { return a.frame < b.frame; });
  std::stable_sort(
      result.size_pivots_.begin(), result.size_pivots_.end(),
      [](const SizePivot& a, const SizePivot& b) { return a.frame < b.frame; });
  std::stable_sort(
      result.collisions_.begin(), result.collisions_.end(),
      [](const Collision& a, const Collision& b) { return a.frame < b.frame; });
  for (auto& keys : result.bound_keys_)
    std::stable_sort(
        keys.begin(), keys.end(),
        [](const BoundKey& a, const BoundKey& b) { return a.frame < b.frame; });
  return result;
}

// 18961030 使用事件自己的整数帧。回跳、切换动作时从表头开始，暂停重采样不重复发请求。
std::span<const OsageMotion::Preparation> OsageMotion::DuePreparations(
    const Playback& last, double frame) const {
  const float at = static_cast<float>(frame);
  if (!std::isfinite(at) || at < 0 || preparations_.empty())
    return {};
  const float from =
      last.motion_id == motion_id_ && last.frame <= at ? last.frame : -1.f;
  const auto after = [&](float time) {
    return std::upper_bound(
        preparations_.begin(), preparations_.end(), time,
        [](float t, const Preparation& p) { return t < p.frame; });
  };
  return {after(from), after(at)};
}

void OsageMotion::UpdateFollow(Follow& follow, const Playback& last,
                               double frame, const Follow& baseline,
                               float script_frame) const {
  // 回卷或更换片段时从歌曲指令恢复两个分组。没有 0x47 的动作同样必须撤销上一动作的广播。
  const float at = static_cast<float>(frame);
  const bool restart =
      last.motion_id != motion_id_ || at < last.frame || !std::isfinite(at);
  if (restart)
    follow = baseline;
  if (follow_keys_.empty() || !std::isfinite(at))
    return;
  const float from = restart ? -1.f : last.frame;
  auto key =
      std::upper_bound(follow_keys_.begin(), follow_keys_.end(), from,
                       [](float t, const FollowKey& k) { return t < k.frame; });
  for (; key != follow_keys_.end() && key->frame <= at; ++key) {
    // 重建时较早的广播仍作用于其它装备。头发和外衣则以时间较晚的写入为准，同步时保留 DSC。
    if (key->frame <= script_frame) {
      if (key->type == 0)
        follow.values[Follow::kOther] = key->amount;
    } else if (key->type == 0)
      follow.values.fill(key->amount);
    else
      follow.values[key->type] = key->amount;
  }
}

float OsageMotion::StepAt(double frame, float fallback, double script_frame,
                          float motion_rate) const {
  // 与骨架共享单精度帧边界。二分查找允许直接回跳，同帧的复位和赋值按文件顺序生效。
  const float at = static_cast<float>(frame);
  float scale = fallback;
  if (std::isfinite(at) && !step_keys_.empty()) {
    const auto next = std::upper_bound(
        step_keys_.begin(), step_keys_.end(), at,
        [](float f, const StepKey& key) { return f < key.frame; });
    if (next != step_keys_.begin() &&
        std::prev(next)->frame > static_cast<float>(script_frame))
      scale = std::prev(next)->scale;
  }
  // 501E9F 每步重新选择动作速率，避免把复位那一帧的速率永久锁住。
  if (std::isfinite(scale) && scale >= 0.f)
    return scale;
  return std::isfinite(motion_rate) && motion_rate >= 0.f ? motion_rate : 1.f;
}

int OsageMotion::CollisionAt(double frame) const {
  if (!std::isfinite(frame))
    return -1;
  // MOT 曲线本身使用单精度片段时间。碰撞和外力也应在同一个动作键切换。
  frame = static_cast<float>(frame);
  const auto it = std::upper_bound(
      collisions_.begin(), collisions_.end(), frame,
      [](double f, const Collision& c) { return f < c.frame; });
  return it == collisions_.begin() ? -1 : std::prev(it)->id;
}

bool OsageMotion::SkipBoundAt(double frame, int part, bool inherited) const {
  if (part < 0 || part >= int(kGroupCount) || !std::isfinite(frame) ||
      frame < 0 || frame > std::numeric_limits<float>::max())
    return false;
  // 4F6104 以单精度包含当前帧，按原表顺序执行到期写入。直接定位最后一键，
  // 使预演、回跳和重复查询均不依赖上一次游标，也不会把其他组的撤销带进来。
  const auto& keys = bound_keys_[part];
  const auto next = std::upper_bound(
      keys.begin(), keys.end(), static_cast<float>(frame),
      [](float at, const BoundKey& key) { return at < key.frame; });
  return next == keys.begin() ? inherited : std::prev(next)->skip;
}

OsageGroups::OsageGroups(const Rom& rom) {
  // 59DE40 依前缀顺序读取。每张表独立编号，追加表中的 obj.0 不能覆盖基础表的第零行。
  // 只按最终装备与根名合并，允许稀疏物件编号与共用类别。
  for (const auto& path : TablePaths(rom, "skin_param/osage_setting.txt")) {
    solver::Parameters table;
    if (!table.Read(path))
      continue;
    constexpr std::array<Text, OsageMotion::kGroupCount> kParts = {
        "left",    "right",    "center",   "long_c",  "short_l",
        "short_r", "append_l", "append_r", "muffler", "white_one_l",
        "pony",    "angel_l",  "angel_r"};
    std::unordered_map<std::string, std::unordered_map<std::string, Group>>
        categories;
    const int count = TableLength(table, "cat.", 256);
    for (int i = 0; i < count; ++i) {
      const auto key = "cat." + std::to_string(i) + ".";
      const auto name = table.Name(key + "name");
      if (name.empty())
        continue;
      auto& roots = categories[name];
      const int size = TableLength(table, key + "osg.", 256);
      for (int j = 0; j < size; ++j) {
        const auto sub = key + "osg." + std::to_string(j) + ".";
        const auto root = table.Name(sub + "root");
        const auto part =
            std::find(kParts.begin(), kParts.end(), table.Name(sub + "parts"));
        if (!root.empty() && part != kParts.end())
          roots[root] = {int(part - kParts.begin()),
                         std::clamp(Integer(table.Name(sub + "exf")), 0, 256)};
      }
    }
    const int objects = TableLength(table, "obj.", 4096);
    for (int i = 0; i < objects; ++i) {
      const auto key = "obj." + std::to_string(i) + ".";
      const auto object = table.Name(key + "name");
      const auto category = categories.find(table.Name(key + "cat"));
      if (object.empty() || category == categories.end())
        continue;
      for (const auto& [root, force] : category->second)
        groups_[object + "/" + root].force = force;
    }
  }

  // 592C46 只把指定装备的特定根交给外衣跟随。装饰链可以不在外力表中。
  const auto outer = ReadTable(rom, "skin_param/outer_mvccl_root.prop");
  const int exceptions = TableLength(outer, "obj.", 4096);
  for (int i = 0; i < exceptions; ++i) {
    const auto key = "obj." + std::to_string(i) + ".";
    const auto object = outer.Name(key + "name");
    if (object.empty())
      continue;
    const int roots = TableLength(outer, key + "ex.", 256);
    for (int j = 0; j < roots; ++j) {
      auto root = outer.Name(key + "ex." + std::to_string(j));
      if (!root.empty())
        groups_[object + "/" + root].outer_follow = true;
    }
  }
}

OsageGroups::Group OsageGroups::Resolve(Text object, Text root) const {
  return Bind(object, root, -1).force;
}

OsageGroups::Binding OsageGroups::Bind(Text object, Text root,
                                       int costume_slot) const {
  using Follow = OsageMotion::Follow;
  constexpr int kHairSlot = 1, kOuterSlot = 10, kMuffler = 8;
  const auto it =
      groups_.find(solver::Lower(object) + "/" + solver::Lower(root));
  const Rule rule = it == groups_.end() ? Rule{} : it->second;
  Binding binding;
  if (costume_slot == kHairSlot)
    binding.follow = rule.outer_follow ? Follow::kOuter : Follow::kHair;
  else if (costume_slot == kOuterSlot)
    binding.follow = Follow::kOuter;

  // 4E1804 的外力分派始终按原始装备槽。运行时槽 15、16 分别对应 KAMI、OUTER，
  // 跟随通道的例外不能把发束变成围巾，也不能让别的装备收到同名根的外力。
  const int target = rule.force.part == kMuffler ? kOuterSlot : kHairSlot;
  if (costume_slot < 0 || costume_slot == target)
    binding.force = rule.force;
  return binding;
}

}  // namespace anydiva::rig
