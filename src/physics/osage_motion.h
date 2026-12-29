#ifndef ANYDIVA_SRC_PHYSICS_OSAGE_MOTION_H_
#define ANYDIVA_SRC_PHYSICS_OSAGE_MOTION_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "animation/rig_math.h"
#include "physics/osage_profiles.h"

namespace anydiva::rig {

/// 单个动作的 MOTHEAD 数据。持有解析出的关键帧，不保留 ROM 或原文件视图。
class OsageMotion {
 public:
  static constexpr std::size_t kGroupCount = 13;
  using Spaces = std::array<Mat, 6>;

  /// 0x47 与 DSC 71 写入同一套挂点跟随系数。0 广播，1 和 2 只写对应的装备组。
  struct Follow {
    enum Group { kOther, kHair, kOuter };

    std::array<float, 3> values{};

    /// 47EF4D 中完全跟随的指令优先级最高。装备没有固定值时才使用普通动态系数。
    float Resolve(Group group, float fixed) const {
      const float dynamic = values[group];
      return dynamic == 1.f || fixed < 0 ? dynamic : fixed;
    }
  };

  /// 已转换到世界空间的分组外力。gain 为逐节递乘的 q，strength 为共同的轴向倍率 m。
  struct Effector {
    int space = 6;  ///< 禁用记录的默认空间，0 仍是有效的世界空间。
    Vec force{};
    float gain = 1, strength = 1;
    bool active = false;
  };

  /// 跟随物理检查点一起保存，不持有动作、关节或 ROM 指针。上一键停在切换前的世界姿态。
  struct Playback {
    struct Channel {
      Effector previous, current;
      std::size_t next{};       ///< 下一个待提交事件，回绕时只重置这个游标。
      std::size_t installed{};  ///< 当前键下标加一，零表示尚无事件。
      float phase_age{},
          blend_age{};  ///< 当前输出求值后，供下一次更新读取的两个时钟。
    };

    std::array<Channel, kGroupCount> channels{};
    Channel
        gravity_override{};  ///< 0x4B 独立于 13 个分组。启用且向量为零时也必须替换下拉项。
    int motion_id{-1};
    float frame{-1};

    /// 查询本轮派发给发链的有效外力，保留各组自己的混合历史。无组时返回零力和单位倍率。
    Effector Get(int part) const;
  };

  /// MOTHEAD 0x41 使用事件自身的整数帧查询快照。iterations 为 -1 时沿用演员预演次数。
  struct Preparation {
    int frame, iterations;
  };

  /// MOTHEAD 0x48 与 60 共用显示缩放参数。缺省锁定世界 XZ，Y 围绕零点缩放。
  struct SizePivot {
    int frame{};
    Vec center{};
    std::array<bool, 3> locked{true, false, true};
  };

  /// 时间按片段局部整数帧排序，借用视图在当前动作数据销毁时失效。
  std::span<const SizePivot> SizePivots() const { return size_pivots_; }

  /// MOTHEAD 静态表写入的演员 +1A20。未设置、表损坏或权重选择不唯一时返回 -1。
  int PreparationMode() const { return preparation_mode_; }

  /// 4C74EE 与 4C752D 仅在模式为 1 时连续推进，和逐帧事件 0x40、0x41 无关。
  bool Sequential() const { return preparation_mode_ == 1; }

  /// 0x44 写入演员 +1CF4 的正数轮次。-1 代表未覆盖，逐帧 0x41 的非负值优先。
  int PreparationIterations() const { return preparation_iterations_; }

  /// 保留所有 0x41 的原始帧内顺序；是否按帧去重由准备阶段决定。
  std::span<const Preparation> Preparations() const { return preparations_; }

  /// 在 Advance 前查询本步新到期的 0x41，不消费外力、跟随或绑定游标。
  std::span<const Preparation> DuePreparations(const Playback& last,
                                               double frame) const;

  /// 0x40 位于零帧时只抑制普通零帧候选，不撤销 osage_init 或 0x41。
  bool SuppressDefaultZero() const { return suppress_default_zero_; }

  /// 装载动作集中的指定数据库 ID。文件缺失、大小异常或表项无效时返回空轨道。
  static OsageMotion Load(const Rom& rom, std::string_view set, int motion_id);
  /// 解析小端外力、预演、步长、挂点跟随、绑骨接触开关与舞台碰撞配置指令。
  static OsageMotion Decode(std::span<const std::uint8_t> bytes, int motion_id);
  /// 以单位姿态、每步一帧和未修正的原始频率离线审计。需要实际片段周期时用 Advance。
  Effector Sample(int group, double frame) const;
  /// 连续预演先清空旧记录，再安装截至准备帧的事件。首步 Advance 才求值并推进时钟。
  void PrimeSequence(Playback& state, int previous_frame) const;
  /// 一次提交全部到期键再求值。delta 是本轮角色推进的动作帧数，与物理步长分开。
  /// wrapped 只表示同一动作实例自然回绕，主动回跳重建记录，不继承未来时钟。
  /// frames 是含重复末帧的 MOT 帧数。edit_loop 仅覆盖本次播放的频率模式，
  /// 装载期连续预演仍由 MOTHEAD 静态选择器独立决定。
  void Advance(Playback& state, double frame, const Spaces& spaces,
               float delta = 1.f, bool wrapped = false, int frames = 0,
               bool edit_loop = false) const;
  /// 仅重放本步实际跨过的跟随指令，避免每帧重复覆盖之后收到的 DSC 值。
  void UpdateFollow(Follow& follow, const Playback& last, double frame,
                    const Follow& baseline, float script_frame = -1.f) const;
  /// 查询动作局部帧的步长倍率。fallback 为最近的 DSC 写入，script_frame 为其对应的局部帧。
  /// 同帧以 DSC 为准。负值撤销覆盖，跟随 motion_rate。零值冻结物理，允许大于一的快进。
  float StepAt(double frame, float fallback = 1.f, double script_frame = -1.,
               float motion_rate = 1.f) const;
  /// 选择最后生效的碰撞配置，-1 表示沿用舞台默认值。相同帧按文件顺序覆盖。
  int CollisionAt(double frame) const;
  /// 按动作局部帧查询 0x4A。part 使用链的外力组号，未知组或首键前保留绑骨接触。
  /// 返回 true 时跳过绑骨点与分段接触，仍需处理静态点和地面。
  /// 仅连续预演用 inherited 保留上轮最后一次写入，普通播放按局部帧独立查询。
  bool SkipBoundAt(double frame, int part, bool inherited = false) const;

  /// 已解码的外力关键帧数，含撤销事件，不含碰撞配置或快照请求。
  std::size_t Count() const { return count_; }

 private:
  struct Cue {
    int frame{}, duration{}, gain_duration{};
    int wave{};
    bool compensate_gravity{};
    Vec amplitude{}, bias{};
    float frequency{}, phase{};
    Effector value{};

    /// 18FB5FA0 只比较空间、波形、补偿和连续 11 个浮点形状参数。
    bool SameSignal(const Cue& old) const;
    /// 先取旧相位和混合年龄计算世界空间的力，再分别推进两处时钟。
    void Evaluate(Playback::Channel& channel, const Spaces& spaces, float delta,
                  float frequency_scale) const;
  };

  /// 提交该组已到期的键，返回待求值的通道。自然回绕只重建游标，保留上一轮信号。
  Playback::Channel& InstallDue(Playback& state, std::size_t group, float at,
                                bool wrapped) const;

  struct Collision {
    int frame, id;
  };

  struct FollowKey {
    int frame, type;
    float amount;
  };

  struct StepKey {
    int frame;
    float scale;
  };

  struct BoundKey {
    int frame;
    bool skip;
  };

  int motion_id_{-1};
  int preparation_mode_{-1};
  // 4DD77F 在分组循环后以同一个波形求值器单独计算替代向量。
  std::array<std::vector<Cue>, kGroupCount + 1> tracks_;
  std::vector<Preparation> preparations_;
  bool suppress_default_zero_{};
  int preparation_iterations_{-1};
  std::vector<Collision> collisions_;
  std::vector<FollowKey> follow_keys_;
  std::vector<StepKey> step_keys_;
  std::vector<SizePivot> size_pivots_;
  std::array<std::vector<BoundKey>, kGroupCount> bound_keys_;
  std::size_t count_ = 0;
};

/// 两套独立的装备分组。外力按 osage_setting 关联，跟随按槽位及 outer_mvccl_root 例外关联。
class OsageGroups {
 public:
  /// part 为外力轨道下标，start 为发根使用的衰减指数 exf。
  struct Group {
    int part = -1, start = 0;
  };

  struct Binding {
    Group force;
    OsageMotion::Follow::Group follow = OsageMotion::Follow::kOther;
  };

  OsageGroups() = default;
  /// 在加载阶段展开共享分类。无配置时保留空表，基础解算仍可运行。
  explicit OsageGroups(const Rom& rom);
  /// 装备和发根按 ASCII 忽略大小写查询，未知挂点返回 part=-1。
  Group Resolve(std::string_view object, std::string_view root) const;
  /// costume_slot 是 chritm 的 sub_id。无装备表的独立模型保留外力映射，仅接收广播跟随。
  Binding Bind(std::string_view object, std::string_view root,
               int costume_slot) const;

 private:
  struct Rule {
    Group force;
    bool outer_follow = false;
  };

  std::unordered_map<std::string, Rule> groups_;
};

}  // namespace anydiva::rig

#endif  // ANYDIVA_SRC_PHYSICS_OSAGE_MOTION_H_
