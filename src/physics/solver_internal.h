#ifndef ANYDIVA_SRC_PHYSICS_SOLVER_INTERNAL_H_
#define ANYDIVA_SRC_PHYSICS_SOLVER_INTERNAL_H_

// 仅在物理模块内共享。演员、调试和测试均通过 physics.h 访问求解器。
#include <array>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "animation/motion.h"
#include "animation/rig_math.h"
#include "physics/cloth.h"
#include "physics/hair_constraints.h"
#include "physics/hair_transition.h"
#include "physics/opd.h"
#include "physics/osage_motion.h"
#include "physics/osage_profiles.h"
#include "physics/osage_snapshots.h"
#include "physics/osage_transition.h"
#include "physics/physics.h"
#include "physics/physics_carrier.h"
#include "physics/solver_common.h"
#include "resources/rom.h"

namespace anydiva::rig {
struct Physics::Impl {
  // 实时调度独立于固定步检查点。entry_tick 是本次跨过的动作入口，-1 表示没有入口。
  bool runtime_step{};
  int entry_tick{-1};
  double runtime_seconds{-1.};
  double previous_runtime_seconds{-1.};
  bool runtime_hidden{};
  // 固定步与实时模式衔接时，保存上次真正呈现的时刻，不能用插值右端代替。
  double sample_seconds{-1.};
  double ClockSeconds() const;
  bool Resumed() const;
  bool AtBoundary() const;
  void AdvanceRuntime(double seconds, const solver::Frame& input);

  // 可复制的固定步检查点。tick 包含隐藏期，last_visible 仅在实际积分时更新。
  struct State {
    int tick = -1, last_visible = -1;
    bool snapshot{};
    // 完整换位快照开启的片段。与检查点一起保存，避免回跳改变接触路径。
    bool relocated_hair{};
    physics_detail::CarrierMotion carrier;
    float parent_height = 1.f;  // 与上次求解写入的挂点一起进出检查点。
    physics_detail::HairTransition hair_blend;
    OsageMotion::Playback external;
    OsageMotion::Follow follow;
    std::vector<solver::Particle> particles;
    // 实时局部副本与世界状态同存同取。记录标志按链管理，OPD 回放期间不覆盖。
    std::vector<physics_detail::OsageLocal> local;
    std::vector<unsigned char> has_local;
    std::vector<Mat> parents;
    std::vector<solver::GridState> grids;
    // 每件装备保留上次命中的链配置。检查点只存编号，不复制链表或借用动作对象。
    std::vector<unsigned> bindings;
    std::string profile_name;
    int profile_start{-2}, profile_frame{-1};
  };

  // 链和布片只在参数改变时交换，粒子位置、速度和检查点始终由 State 持有。
  struct Overrides {
    std::vector<std::pair<std::size_t, unsigned>> bindings;
    int chain_count{};
    std::vector<std::pair<int, solver::Chain>> garments;
    std::vector<std::pair<int, solver::Settings>> grids;

    // 调试面板按发生覆盖的链与布片计数，不按参数字段数计数。
    int Count() const {
      return chain_count + int(garments.size() + grids.size());
    }

    bool Empty() const {
      return bindings.empty() && garments.empty() && grids.empty();
    }
  };

  struct Preset {
    OsageMotion motion;
    std::vector<std::shared_ptr<const Opd>> tracks;
    Overrides defaults;
    std::unordered_map<int, Overrides> by_start;
    bool ready{};
  };

  Rom resources;
  std::vector<solver::Recording> objects;
  std::unordered_map<std::string, Preset> presets;
  // 编号 0 代表装备内置参数，其他编号从 1 起。交换仅移动参数和绑定骨架，粒子仍归 State。
  using ChainProfile = std::vector<std::pair<int, solver::Chain>>;
  std::vector<ChainProfile> chain_profiles;
  std::vector<unsigned> installed;
  Overrides object_defaults;
  // 借用 presets 下的稳定表项。更换演出前须先退回基础参数，再清空该表。
  Preset* active = nullptr;
  Overrides* active_start = nullptr;
  std::string performance_key;
  // 所有碰撞场景由 stages 持有。时间轴和动作只记录指向同一份场景数据的引用。
  std::map<int, solver::Stage*> motion_stages;
  std::size_t recorded{};
  std::map<std::string, solver::Stage> stages;
  std::map<double, solver::Stage*> cues;
  std::map<double, float> step_cues;
  std::map<double, std::array<float, 2>> follow_cues;
  std::vector<int> motion_boundaries;
  std::vector<int> motion_starts;  // 只含本槽 SET_MOTION，不含场景和相机事件。

  // SET_MOTION 的查询帧和当前播放帧分开维护，防止一次推进跨过事件时用错键。
  struct HairEntry {
    double time{};
    int frame{};
    bool continuing{}, covered{}, listed{}, stage_changed{};
    bool same_view{};  // 同舞台、切段前后均可见，允许显示层连续衔接。
  };

  std::map<int, HairEntry> hair_entries;
  // 进入或退出 77/91 实例的歌曲时刻。按秒比较，不能用头发快照或取整后的动作帧代替。
  std::vector<double> edit_loop_edges;
  std::set<int>
      garment_entries;  // 只含本槽无混合的动作交界，实际恢复仍需挂点跳变。
  solver::Stage* stage = nullptr;
  std::vector<solver::Chain> chains;
  std::vector<std::vector<int>> levels;
  std::vector<std::vector<int>>
      hair_levels;  // 仅用于固定步头发显示衔接，预演使用完整 levels。
  std::vector<int> hair_roots;  // 每个子链沿父关节回溯到的动画挂点所属链。
  std::vector<std::vector<int>> child_chains;  // 仅直接挂接，按装配顺序。
  std::vector<solver::Grid> sheets;
  std::vector<solver::Tie> ties;
  PhysicsPose binds, body_joints;
  // 中间几何可在显示子帧修改，既不序列化也不随检查点复制。
  std::vector<solver::Scratch> scratch;
  std::vector<unsigned char>
      garment_moved;  // 候选步按根链记录，供子链和显示插值共用。
  // 离线核验可关闭本地稳定措施，独立检查逆向公式。该选项在同一段历史中保持不变。
  bool raw_osage = false;
  // 只在发生深接触的换位步复用。试解失败时不写入粒子和检查点。
  struct TailFit;

  struct TailGuide {
    Vec point;
    Mat trial;
  };

  std::vector<TailGuide> tail_guides;
  std::vector<Mat> display_frames;
  std::vector<int> seam_chains;
  bool has_display_chains = false;
  float hair_height = 1.f;  // 当前求解输入的演员身高，和积分时间倍率独立。
  State current;
  std::map<int, State> saved;
  // 每个实例独立持有，固定步检查点只复制当前局部状态。换演员或重新载入时清空。
  std::vector<physics_detail::OsageSnapshots> prepared_hair;
  bool precomputed{};  // 仅本演员本次装配有效，回跳和从头播放时保留。
  struct Preparation;
  using StageFiles = std::map<std::string, solver::Stage*>;
  void PrepareHair(const Rom& rom, const Song& song,
                   const ChartTimeline& timeline, int performer,
                   const MotionPlayer& motion, const StageFiles& files,
                   const PoseBinder& bind);
  void RestartPlayback();
  // 在外力时钟更新之前截取本步跨过的 MOTHEAD 0x41 事件，借用活动动作表。
  std::span<const OsageMotion::Preparation> hair_events;
  PhysicsFrame sampled;
  physics_detail::CarrierChange carrier_change{};
  std::size_t cache_limit{};
  std::unordered_map<std::string, ClothBinding> cloth;
  using SiblingTable =
      std::unordered_map<std::string, std::pair<std::string, float>>;
  enum class ContactPass { kPoints, kSegments };

  // 构造装备、发束依赖和动作参数覆盖。候选配置就绪之后再交换活动表。
  PhysicsPose ReadPalette(const solver::SkinReader& r);
  static SiblingTable ReadSiblings(const solver::SkinReader& r);
  static void ReadNodes(solver::Chain& c, const solver::SkinReader& r,
                        std::size_t block, std::size_t node_table,
                        unsigned first, unsigned size, const PhysicsPose& local,
                        const SiblingTable& siblings);
  void Read(const Rom& rom, const std::vector<SkinSource>& sources);
  void RegisterShapes(const solver::Settings& s);
  void Resolve();
  void LinkChain(solver::Chain& c);
  Overrides ReadProfile(const std::string& key, bool allow_performance);
  void SwapSettings(Overrides* changes);
  void BindProfile(const Preset& preset, int frame);
  void InstallBindings();
  void Activate(Preset* next, int frame);
  void PrepareProfiles(const OsageProfiles& plan);
  Preset& GetPreset(const MotionLayer& layer);
  void Select(std::span<const MotionLayer> layers, bool advance = false);
  void SelectBoundContacts(double frame);

  // 按层推进 OSG。预测、碰撞、限角、速度回写有先后依赖，OPD 链独立回放。
  void CaptureHair(float scale);
  // 入段时先冻结父链尚未接受碰撞的挂点，避免下游把同一几何修正当作整束换位。
  std::vector<Mat> restore_anchors;
  // 根挂点在本拍的第一层即被覆盖。子链计算跟随时仍要使用上一拍的根。
  std::vector<Mat> prior_roots;
  std::vector<solver::Particle>
      restore_points;  // 仅用于贴近原发梢的几何参考，不能作为速度起点。
  // 仅本步已经完成预测的横向邻点可以参与恢复预处理。
  std::vector<unsigned char> restore_ready;
  void GatherAnchors(const solver::Frame& input);
  // 命中标记仅在当前步有效，不进入检查点或下次动作请求。
  std::vector<unsigned char> restored_chains;
  void RestoreSnapshots(const solver::Frame& input);
  void RestoreHair(int index, const Mat& parent);
  void MoveChain(const solver::Chain& c, const Mat& delta, float follow,
                 bool transported);

  // 真实播放只消费脚本恢复请求。衣料的载体判定不能替长发生成无键请求。
  bool HairRebased() const {
    return runtime_step ? carrier_change.head_cut : carrier_change.Rebase(true);
  }

  bool ChainRebased(int index) const;
  void Transport(int index, const Mat& parent);
  void PredictForces(const solver::Chain& c, const Mat& base, Vec world_wind);
  void RestoreShape(const solver::Chain& c, Mat frame);
  void ProjectRestoredHair(int index);
  void PredictChain(int index, const solver::Frame& input, bool initial,
                    float step = 1.f);
  void ConstrainChain(int index, float scale);
  // 分阶段路径分别在挂点跟随后和预测限长后提供一次临时父骨。
  enum class EarlyPose { kTransported, kPredicted };
  void WriteEarlyPose(int index, EarlyPose phase);
  void CollideLink(int index, ContactPass pass, int start, int end,
                   float radius);
  void ChainContacts(int index, ContactPass pass);
  void ProjectMerged(int index, int j, Vec parent, float scale);
  Vec AvoidTarget(Vec tip, float radius, const solver::Chain& target,
                  const solver::Chain& source) const;
  static bool PinnedStrand(const solver::Chain& c);
  // 固定步内比较原解和搬移后近邻解。仅改动 scratch，速度在整链选定后统一回算。
  bool FitTransportedTail(int index);
  void FitHairPose(int index, float scale, bool warm = false);
  void FinishHair(int index, float scale, bool warm = false);
  void HoldHair(int index, const solver::Frame& input);
  std::vector<int> staged_chains,
      merged_chains;  // 按挂接依赖排序，整步复用。
  bool ReplayChain(int index, const solver::Frame& input,
                   PhysicsPose* output = nullptr,
                   const Mat& local = Identity());

  // 一个常规固定步、衣料初始化或发束预演。预演轮次从零开始。
  struct ChainStep {
    float scale{1.f};
    bool initial{};
    bool sequence{};  // 4C6AE0 逐帧动作预演，使用普通时钟，不叠加回放保护。
    int warm_round{-1};
    int source{-1};
  };

  void SolveChains(const solver::Frame& input, ChainStep step);
  void IntegrateChains(const solver::Frame& input, bool initial, float scale);
  void CollectTransitionEntries(const Song& song, const ChartTimeline& timeline,
                                int performer);
  /// 准备树覆盖全部实时 OSG 装备。OPD 和 CLS 各用独立的播放路径。
  bool HasRealtimeHair() const;
  bool HasPreparedHair(physics_detail::OsageKey key) const;
  void RequestHair(std::optional<physics_detail::OsageKey> key);
  bool ConsumeHair();
  void SeedHair(const solver::Frame& input, int source);
  void WarmHairRound(const solver::Frame& input, int round, int source = -1);
  void WarmHair(const solver::Frame& input, double frame, int iterations,
                std::optional<solver::Stage*> base_stage = {});
  void SavePreparedHair(physics_detail::OsageKey key);
  void PrepareHairEntry(const solver::Frame& input, float scale, bool slow,
                        const Mat& previous_head);
  void HoldHairDirections(const Mat& previous_head);
  bool BeginHairSegment(const solver::Frame& input, float scale);

  // 显示子帧和局部接触修正。此处不修改固定步粒子或检查点。
  void LinkDisplayChains(const std::vector<int>& owner);
  void FitSeam(const solver::Chain& c, int j, const Mat& frame, Vec old,
               solver::Scratch& fit) const;
  bool KeepsAttachments(int chain_index);
  bool TryDisplayChain(int chain_index, Mat frame, bool stitch,
                       bool round_contact);
  void FitDisplayChains(std::span<const int> group, const solver::Frame& input,
                        PhysicsPose& skin, const Mat& local);
  void DrawLayer(std::span<const int> group, const solver::Frame& input,
                 PhysicsPose& skin, float fraction, const Mat& local);
  void PrepareDisplay(const solver::Frame& input);
  void Draw(const solver::Frame& input, PhysicsPose& skin, float fraction);

  // 时间轴、参考系迁移、检查点与公开查询。
  void Reset();
  void ClearState();
  static OsageMotion::Spaces ForceSpaces(const solver::Frame& input);
  void Forces(const solver::Frame& input);
  void UpdateJoints(const solver::Frame& input);
  void Colliders(const solver::Frame& input);
  Mat ParentFrame(const solver::Chain& chain, const solver::Frame& input) const;
  solver::Stage* BaseStage(double seconds) const;
  solver::Stage* BaseStage() const { return BaseStage(ClockSeconds()); }
  void SelectStage(const solver::Frame& input, solver::Stage* base_stage);
  Mat HeadFrame(const solver::Frame& input) const;
  void UpdateCarrier(const solver::Frame& input, bool initial);
  void IntegrateSheets(const solver::Frame& input, bool initial, bool resumed,
                       float scale);
  float StepScale(const solver::Frame& input) const;
  void Tick(const solver::Frame& input);
  void RememberSpanStart();
  void RestoreBefore(int target);
  float Advance(double seconds, const solver::Frame& input,
                const History& history);
};
}  // namespace anydiva::rig

#endif  // ANYDIVA_SRC_PHYSICS_SOLVER_INTERNAL_H_
