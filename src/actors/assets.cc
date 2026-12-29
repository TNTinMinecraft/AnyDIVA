#include "actors/assets.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <iostream>
#include <mutex>
#include <new>
#include <span>
#include <system_error>
#include <thread>
#include <unordered_map>

#include "actors/actor_rig.h"
#include "actors/ageage.h"
#include "actors/item_animation.h"
#include "actors/model.h"
#include "actors/props.h"
#include "actors/shirt.h"
#include "animation/motion.h"
#include "debug/rig_debug.h"
#include "physics/physics.h"
#include "physics/wind.h"
#include "resources/camera_settings.h"
#include "resources/dsc.h"
#include "resources/rom.h"
#include "scene/capture_sizes.h"

namespace anydiva {
using namespace rig;

void Part::Apply(StageScene& scene, const std::vector<Mat>& matrices,
                 float alpha) {
  auto& dst = scene.batches[batch];
  if (!(alpha > 0) || matrices.empty()) {
    dst.transforms.clear();
    return;
  }
  if (dst.transforms.empty())
    dst.transforms.push_back(Identity());
  dst.transparent = transparent || alpha < 1;
  alpha = std::min(alpha, 1.f);
  // 原始 cloth_defaultas、hair_defaultas、tightsas 和 item_blinnas 顶点程序都不读 COLOR0。
  // 这几类装备由纹理和材质决定覆盖率。仅传递演出透明度，避免把建模顶点色当作透明遮罩。
  const auto& shader = dst.material.shader;
  const bool use_vertex_alpha = shader != "CLOTH" && shader != "HAIR" &&
                                shader != "TIGHTS" && shader != "ITEM";
  for (size_t i = 0; i < rest.size(); ++i) {
    auto& r = rest[i];
    auto& w = weights[i];
    Vec p{}, n{}, t{};
    Vec tangent{float(r.tangent[0]), float(r.tangent[1]), float(r.tangent[2])};
    for (int k = 0; k < 4; k++) {
      if (w.amount[k] <= 0)
        continue;
      const auto& m = matrices[size_t(w.joint[k])];
      p += TransformPoint(m, {r.x, r.y, r.z}) * w.amount[k];
      n += TransformVector(m, {r.nx, r.ny, r.nz}) * w.amount[k];
      t += TransformVector(m, tangent) * w.amount[k];
    }
    auto& v = dst.vertices[i];
    v = r;
    v.x = p.x;
    v.y = p.y;
    v.z = p.z;
    v.nx = n.x;
    v.ny = n.y;
    v.nz = n.z;
    v.color[3] = use_vertex_alpha ? r.color[3] * alpha : alpha;
    auto pack = [](float x) {
      return int16_t(std::clamp(x, -32767.f, 32767.f));
    };
    v.tangent[0] = pack(t.x);
    v.tangent[1] = pack(t.y);
    v.tangent[2] = pack(t.z);
  }
  // 图层隐藏时 CPU 仍可采样。暂停后重显也要保证透明排序和 GPU 顶点来自同一姿态。
  ++dst.vertex_revision;
}

namespace {
// 原始 tightss.vert 在角色定位、身高缩放与权重混合之前比较两个关节变换后的法线。
void SampleWeave(const Part& part, std::vector<float>& bend) {
  bend.resize(part.rest.size());
  for (size_t i = 0; i < part.rest.size(); ++i) {
    const auto& w = part.weights[i];
    if (w.amount[0] <= 0 || w.amount[1] <= 0) {
      bend[i] = 0;
      continue;
    }
    const auto& r = part.rest[i];
    Vec n{r.nx, r.ny, r.nz};
    Vec a = TransformVector(part.palette[w.joint[0]], n);
    Vec b = TransformVector(part.palette[w.joint[1]], n);
    bend[i] = std::min(1.f, Length2(Cross(a, b)));
  }
}

struct Performer {
  int slot;
  std::string outfit;
  std::uint64_t shirt_revision{};
  std::vector<Part> parts;
  ActorRig rig;
  AgeAgeEffect age_age;
  float opacity{};
  bool visible = false;  // 角色运动轨道仍在场，独立于服装和道具显隐。
  bool costume_shown = true;
  int shadow_index = -1;  // 每帧按实际显示顺序重建，不能使用含空位的角色槽号。

  // 衣装的实际可见性由所有部位合并得出，独立于运动轨和测光关节。
  bool DrawsBody() const { return visible && costume_shown && opacity > 0; }

  // ActorRig 在构造时填充网格，附加发片随后加入同一份批次表，预览撤回时一起移交。
  Performer(int slot, const std::string& outfit, ModelLoader& loader,
            StageScene& scene, const Rom& rom, const Song& song,
            const ChartTimeline& tl, const WindTrack& wind)
      : slot(slot),
        outfit(outfit),
        shirt_revision(ShirtRevision(ShirtSlot(outfit))),
        rig(slot, outfit, loader, parts, rom, song, tl, wind) {
    age_age.Bind(loader, scene, parts, tl, slot);
  }

  // 仅写本人所占的批次。隐藏网格仍更新物理和手腕，重新显示时沿用连续轨迹。
  void Sample(StageScene& scene, double t, const ChartTimeline& display,
              float merged_ratio = 0.f,
              const EditCameraClock* camera_clock = nullptr) {
    costume_shown = false;
    visible = rig.Sample(t, merged_ratio, camera_clock);
    // 实播过渡按 2B7370 的步数推进，既有骨架可能比绝对时间透明度更晚淡出。
    // 只复用本拍有效的姿态，并且仍服从 MIKU_DISP。
    if (!visible && opacity > 0 && rig.PoseValid() &&
        display.ActorAlpha(slot, t) <= 0) {
      const auto placement = display.Place(slot, t);
      visible = !placement || placement->visible;
    }
    if (!visible || opacity <= 0) {
      for (auto& part : parts)
        scene.batches[part.batch].transforms.clear();
      return;
    }
    const auto& pose = rig.Pose();
    // 批量关闭后脚本可单独重开一件。只有未映射位置的网格沿用批量开关。
    const bool bulk = display.CostumeVisible(slot, t);
    const auto face = display.EditBlush(slot, t);
    for (auto& part : std::span(parts).first(age_age.CostumeCount())) {
      const bool shown = part.runtime_part < 0
                             ? bulk
                             : display.PartVisible(slot, part.runtime_part, t);
      if (!shown || (part.edit_blush_id && part.edit_blush_id != face)) {
        scene.batches[part.batch].transforms.clear();
        continue;
      }
      for (size_t i = 0; i < part.bones.size(); ++i) {
        const auto& b = part.bones[i];
        Mat result;
        if (b.id >= 0)
          result = Mul(pose.joints.at(rig.BoneKey(b.id)), b.inverse_bind);
        else if (auto it = pose.skin.find(b.key); it != pose.skin.end())
          result = it->second;
        else
          result = pose.skin.at(rig.BoneKey(b.anchor));
        part.palette[i] = result;
      }
      auto& batch = scene.batches[part.batch];
      if (batch.material.shader == "TIGHTS")
        SampleWeave(part, batch.weave_bend);
      for (auto& joint : part.palette)
        joint = Mul(pose.model, joint);
      part.Apply(scene, part.palette, opacity);
      costume_shown |= !batch.transforms.empty();
    }
    if (bulk) {
      age_age.Sample(scene, parts, pose, t, opacity);
    } else {
      for (auto& part : std::span(parts).subspan(age_age.CostumeCount()))
        scene.batches[part.batch].transforms.clear();
    }
  }
};

struct Prop {
  PropTrack track;
  std::vector<Part> parts;
  std::vector<ModelBone> joints;
  std::vector<Mat> matrices;
  PropTrack::Nodes nodes;

  // 接管本件道具的动画和模型，刚体也保留一个世界矩阵。
  Prop(PropTrack&& info, PropGeometry&& model)
      : track(std::move(info)),
        parts(std::move(model.parts)),
        joints(std::move(model.joints)),
        matrices(std::max<size_t>(1, joints.size())) {}

  // 手持物跟随手腕。独立乐器按节点动画求解，个别骨骼缺轨时继承已解析的首个节点。
  void Sample(StageScene& scene, double t, const ChartTimeline& tl,
              Performer* owner, const DscAlphaClock& clock) {
    Mat main = Identity();
    int slot = track.performer;
    const auto visibility = track.evaluate(t, nodes, main);
    bool visible = visibility.visible;
    const auto fade = track.hand >= 0 ? DscAlpha{} : clock.Item(slot);
    const float alpha = fade.value;
    if (slot >= 0 && (!owner || !owner->visible))
      visible = false;
    // 独立场景层级只服从自己的 objhrc.shadow。绑定演员的物件还要通过对应的 DSC 开关。
    bool cast = visible && visibility.casts_shadow && alpha >= .5f &&
                (slot < 0 || tl.CastsShadow(slot, t));
    for (const auto& part : parts) {
      auto& batch = scene.batches[part.batch];
      batch.cast_shadow = cast;
      batch.alpha_order =
          AlphaOrder::ForBatch(alpha, fade.mode, batch.alpha_test,
                               part.transparent || batch.additive);
    }
    if (!visible || !(alpha > 0)) {
      for (auto& part : parts)
        scene.batches[part.batch].transforms.clear();
      return;
    }
    if (track.hand >= 0) {
      auto& wrist = owner->rig.BoneKey(track.hand ? 146 : 110);
      matrices[0] =
          Mul(owner->rig.Pose().model, owner->rig.Pose().skin.at(wrist));
    } else {
      // 2DF023 / 2DFB37。model 已含演员朝向、身高和 62 的显示偏移，只叠加一次。
      const auto world = owner && visibility.follows_actor
                             ? owner->rig.Pose().model
                             : Identity();
      Mat fallback = Mul(world, main);
      bool have = false;
      for (size_t i = 0; i < joints.size(); i++) {
        auto it = nodes.find(joints[i].key);
        if (it == nodes.end())
          continue;
        matrices[i] = Mul(world, Mul(it->second, joints[i].inverse_bind));
        if (!have) {
          fallback = matrices[i];
          have = true;
        }
      }
      for (size_t i = 0; i < matrices.size(); i++)
        if (joints.empty() || !nodes.contains(joints[i].key))
          matrices[i] = fallback;
    }
    // m_objhrc 在局部空间只蒙皮一次。各实例沿用已有的绘制、投影和反射变换通路。
    for (auto& part : parts) {
      part.Apply(scene, matrices, alpha);
      if (!visibility.instances.empty()) {
        auto& transforms = scene.batches[part.batch].transforms;
        transforms.assign(visibility.instances.begin(),
                          visibility.instances.end());
      }
    }
  }
};
}  // namespace

struct Actors::State {
  // 演员内部持有这两条轨道的引用。跨阵容复用演员时，轨道地址必须保持不变。
  struct Tracks {
    ChartTimeline timeline;
    rig::WindTrack wind;
    bool track_hidden;

    Tracks(const Rom& rom, const Song& song, const ChartTimeline& tl)
        : timeline(tl),
          wind(rom, song, timeline),
          track_hidden(ReadCameraSettings(rom.root).enabled) {}
  };

  std::shared_ptr<const Tracks> tracks;
  std::map<uint64_t, int> images;
  std::map<int, std::unique_ptr<Performer>> members;
  std::vector<Prop> props;
  InstrumentTracks instruments;
  ItemAnimationClocks item_clocks;
  double display_time{};
  // 当前姿态留给下一拍的 256118。跳转、重载和换演员均从空记录起步。
  std::optional<CameraTargets> recorded_targets;
  // 在第一次呈现之前和重置后，不得把装载或换装预演误作当前帧。
  std::optional<double> anchor_time;

  explicit State(std::shared_ptr<const Tracks> source)
      : tracks(std::move(source)) {}

  // 按角色代号解析道具动作，只保留实际包含模型批次的挂接对象。
  void LoadProps(ModelLoader& loader, StageScene& scene, const Rom& rom,
                 const Song& song, const SlotNames& codes) {
    auto items = PropTracks(rom, song, tracks->timeline, codes, &instruments,
                            &item_clocks);
    auto models = loader.Props(items);
    for (size_t i = 0; i < items.size(); ++i)
      if (!models[i].parts.empty()) {
        for (const auto& part : models[i].parts)
          scene.batches[part.batch].is_prop = true;
        props.emplace_back(std::move(items[i]), std::move(models[i]));
      }
  }

  // 每个任务独占一位演员的批次。工作线程运行期间不可调整批次数组大小。
  struct Frame {
    StageScene& scene;
    const ChartTimeline& opacity;
    double time;
    float merged_ratio;
    const EditCameraClock* camera_clock;
    decltype(members)::const_iterator next;
    size_t remaining;
    std::exception_ptr error{};
  };

  Frame* frame = nullptr;
  std::mutex mutex;
  std::condition_variable ready, finished;
  std::vector<std::thread> workers;
  bool started = false, stopping = false;

  // 主线程先停止发放任务，再回收所有使用本对象的采样线程。
  ~State() {
    {
      std::lock_guard lock(mutex);
      stopping = true;
    }
    ready.notify_all();
    for (auto& worker : workers)
      worker.join();
  }

  // 在锁内领取演员、锁外采样。保留首个异常，最后完成的线程唤醒调用方。
  void Run(std::unique_lock<std::mutex>& lock) {
    auto& current = *frame;
    while (current.next != members.cend()) {
      auto job = current.next++;
      auto& actor = *job->second;
      lock.unlock();
      std::exception_ptr error;
      try {
        actor.Sample(current.scene, current.time, current.opacity,
                     current.merged_ratio, current.camera_clock);
      } catch (...) {
        error = std::current_exception();
      }
      lock.lock();
      if (error && !current.error)
        current.error = error;
      if (--current.remaining == 0)
        finished.notify_one();
    }
  }

  // 调用线程也处理一位演员，创建线程失败时保留已成功创建的部分。
  void StartWorkers() {
    started = true;
    size_t threads = std::max(1u, std::thread::hardware_concurrency());
    size_t count =
        std::min(members.size(), threads) - 1;  // 调用线程也领取任务。
    try {
      workers.reserve(count);
      for (size_t i = 0; i < count; ++i)
        workers.emplace_back([this] {
          std::unique_lock lock(mutex);
          for (;;) {
            ready.wait(lock, [this] {
              return stopping || (frame && frame->next != members.cend());
            });
            if (stopping)
              return;
            Run(lock);
          }
        });
    } catch (const std::system_error&) {
      // 保留已创建的线程。如果一个都未创建，SampleMembers 自动使用单线程。
    } catch (const std::bad_alloc&) {
    }
  }

  // 单人直接采样，多人共享任务表。即使出错，也要等所有写入结束才能释放栈上的帧。
  void SampleMembers(StageScene& scene, double seconds, const ChartTimeline& tl,
                     float merged_ratio, const EditCameraClock* camera_clock) {
    if (!started && members.size() > 1)
      StartWorkers();
    if (workers.empty()) {
      for (auto& [slot, actor] : members)
        actor->Sample(scene, seconds, tl, merged_ratio, camera_clock);
      return;
    }
    Frame current{scene,         tl,           seconds,
                  merged_ratio,  camera_clock, members.cbegin(),
                  members.size()};
    std::unique_lock lock(mutex);
    frame = &current;
    ready.notify_all();
    Run(lock);
    // 等全部写入结束，才允许取手腕、头部位置或释放时间轴引用。
    finished.wait(lock, [&] { return current.remaining == 0; });
    frame = nullptr;
    if (current.error)
      std::rethrow_exception(current.error);
  }
};

Actors::Actors(const Rom& rom, const Song& song, const ChartTimeline& tl,
               const std::string& cast)
    : state_(std::make_unique<State>(
          std::make_shared<State::Tracks>(rom, song, tl))) {
  ModelLoader loader(rom, scene);
  auto outfits = ResolveCast(song, LoadWardrobe(rom), cast);
  SlotNames codes;
  for (auto& [slot, outfit] : outfits) {
    codes[slot] = outfit.substr(0, 3);
    state_->members[slot] = std::make_unique<Performer>(
        slot, outfit, loader, scene, rom, song, state_->tracks->timeline,
        state_->tracks->wind);
  }
  if (state_->members.empty())
    throw std::runtime_error("No actor models");
  state_->LoadProps(loader, scene, rom, song, codes);
  state_->images = std::move(loader).TakeImages();
  BindPropCaptures(rom, song, scene, state_->images);
}

Actors::Actors(std::unique_ptr<State> next) : state_(std::move(next)) {
}

void Actors::PreviewShirt(const Rom& rom, const ShirtDesign& design) {
  if (state_->members.size() != 1)
    throw std::invalid_argument("Shirt preview requires one actor");
  auto key = state_->members.begin()->second->shirt_revision;
  if (!key || !state_->images.contains(key))
    throw std::invalid_argument("No editable shirt in preview");
  scene.images.at(state_->images.at(key)) = CustomShirtImage(rom.root, design);
}

Actors::Change::Change(Actors& previous)
    : pending_(new Actors(std::make_unique<State>(previous.state_->tracks))),
      source_(&previous) {
}

Actors::Change Actors::PrepareCast(const Rom& rom, const Song& song,
                                   const SlotNames& outfits, double time,
                                   bool reuse,
                                   const std::atomic_bool* cancelled) {
  if (outfits.empty() || outfits.size() != state_->members.size())
    throw std::invalid_argument("Invalid cast size");
  auto check_cancel = [&] {
    if (cancelled && cancelled->load(std::memory_order_relaxed))
      throw std::runtime_error("Cast change cancelled");
  };
  Change change(*this);
  auto& plan = change.mapping_;
  auto& next = *change.pending_;
  auto& dst = *next.state_;
  auto& tracks = *dst.tracks;
  ModelLoader loader(rom, next.scene);
  if (reuse) {
    loader.Reuse(scene, state_->images, plan.images);
    plan.batches.assign(scene.batches.size(), SIZE_MAX);
  }
  auto retain = [&](const auto& parts) {
    for (const auto& part : parts) {
      plan.batches.at(part.batch) = next.scene.batches.size();
      loader.Retain(part);
    }
  };
  SlotNames codes;
  plan.props = reuse;
  for (const auto& [slot, outfit] : outfits) {
    check_cancel();
    const auto& old = *state_->members.at(slot);
    codes[slot] = outfit.substr(0, 3);
    auto& actor = dst.members[slot];
    // 相同的设计槽可在两次试穿之间被改写。只重建使用变更槽的演员，其余位置保留物理历史。
    if (reuse && old.outfit == outfit &&
        old.shirt_revision == ShirtRevision(ShirtSlot(outfit))) {
      plan.slots |= 1u << slot;
      retain(old.parts);
    } else {
      if (old.outfit.substr(0, 3) != codes.at(slot))
        plan.props = false;
      actor = std::make_unique<Performer>(slot, outfit, loader, next.scene, rom,
                                          song, tracks.timeline, tracks.wind);
      check_cancel();
      // 仅预热新创建的求解器，避免与主线程采样同一个演员。
      actor->Sample(next.scene, time, tracks.timeline);
    }
  }
  check_cancel();
  if (plan.props) {
    for (const auto& prop : state_->props)
      retain(prop.parts);
  } else
    dst.LoadProps(loader, next.scene, rom, song, codes);
  dst.images = std::move(loader).TakeImages();
  // 保留的道具跟随旧批次一起移交材质。重新装配时须使用新图像键表重绑。
  if (!plan.props)
    BindPropCaptures(rom, song, next.scene, dst.images);
  return change;
}

unsigned CastReuse::KeptBatches() const noexcept {
  return unsigned(batches.size() -
                  std::count(batches.begin(), batches.end(), SIZE_MAX));
}

unsigned CastReuse::KeptImages() const noexcept {
  return unsigned(images.size() -
                  std::count(images.begin(), images.end(), SIZE_MAX));
}

CastReuse CastReuse::Reverse(const StageScene& destination) const {
  CastReuse result;
  result.slots = slots;
  result.props = props;
  auto invert = [](const auto& old, auto& reverted, size_t count) {
    reverted.assign(count, SIZE_MAX);
    for (size_t i = 0; i < old.size(); ++i) {
      if (old[i] == SIZE_MAX)
        continue;
      auto& source = reverted.at(old[i]);
      if (source != SIZE_MAX)
        throw std::logic_error("Duplicate destination in Live cast mapping");
      source = i;
    }
  };
  invert(batches, result.batches, destination.batches.size());
  invert(images, result.images, destination.images.size());
  return result;
}

std::unique_ptr<Actors> Actors::Change::Commit() && noexcept {
  pending_->Retain(*source_, mapping_);
  return std::move(pending_);
}

void Actors::Retain(Actors& from, const CastReuse& mapping) noexcept {
  // 包括 map 节点在内的目标位置都已预留。移动 bgfx 句柄后禁止再解码或分配。
  auto& previous = *from.state_;
  auto& next = *state_;
  for (size_t i = 0; i < mapping.images.size(); ++i) {
    auto dst = mapping.images[i];
    if (dst != SIZE_MAX)
      scene.images[dst] = std::move(from.scene.images[i]);
  }
  auto reindex = [&](int& id) {
    if (id >= 0)
      id = int(mapping.images[size_t(id)]);
  };
  for (size_t i = 0; i < mapping.batches.size(); ++i) {
    auto dst = mapping.batches[i];
    if (dst == SIZE_MAX)
      continue;
    auto& batch = scene.batches[dst];
    batch = std::move(from.scene.batches[i]);
    auto& m = batch.material;
    for (auto index : {&batch.image, &m.second_image, &m.normal_image,
                       &m.specular_image, &m.opacity_image, &m.cube_image})
      reindex(*index);
  }
  auto remap = [&](auto& parts) {
    for (auto& part : parts)
      part.batch = mapping.batches[part.batch];
  };
  for (auto& [slot, actor] : next.members)
    if (mapping.slots & (1u << slot)) {
      actor = std::move(previous.members.find(slot)->second);
      remap(actor->parts);
    }
  if (mapping.props) {
    next.props = std::move(previous.props);
    next.instruments = std::move(previous.instruments);
    next.item_clocks = std::move(previous.item_clocks);
    for (auto& prop : next.props)
      remap(prop.parts);
  }
}

Actors::~Actors() = default;

size_t Actors::size() const {
  return state_->members.size();
}

size_t Actors::Chains() const {
  size_t n = 0;
  for (auto& [_, p] : state_->members)
    n += p->rig.Physics().ChainCount();
  return n;
}

size_t Actors::Sheets() const {
  size_t n = 0;
  for (auto& [_, p] : state_->members)
    n += p->rig.Physics().SheetCount();
  return n;
}

size_t Actors::Props() const {
  return state_->props.size();
}

size_t Actors::Recorded() const {
  size_t n = 0;
  for (auto& [_, p] : state_->members)
    if (p->visible)
      n += p->rig.Physics().RecordedCount();
  return n;
}

unsigned Actors::VisibleSlots() const {
  unsigned mask = 0;
  for (const auto& [slot, p] : state_->members)
    if (p->DrawsBody())
      mask |= 1u << slot;
  return mask;
}

bool Actors::Inspect(int slot, RigFrame& frame, bool with_physics) const {
  frame.item_clocks.clear();
  auto it = state_->members.find(slot);
  if (it == state_->members.end())
    return false;
  const auto& actor = *it->second;
  if (!actor.visible || actor.opacity <= 0)
    return false;
  frame.outfit = actor.outfit;
  actor.rig.Inspect(frame, with_physics);
  frame.instrument.reset();
  if (auto& track = state_->instruments.at(slot))
    frame.instrument = track->At(state_->display_time);
  // 仅复制主视口已经推进过的 61 道具。F1 切页或暂停重绘不能再次派发请求。
  for (const auto& clock : state_->item_clocks) {
    if (clock->Slot() != slot || clock->Key() < 0 || clock->Uid() < 0 ||
        clock->Empty())
      continue;
    frame.item_clocks.push_back(
        {clock->Key(), clock->Uid(), clock->At(state_->display_time)});
  }
  return true;
}

bool Actors::InspectHair(int slot, rig::HairReport& report) const {
  const auto it = state_->members.find(slot);
  if (it == state_->members.end() || !it->second->visible ||
      it->second->opacity <= 0)
    return false;
  it->second->rig.Physics().InspectHair(report);
  return true;
}

// 腰骨局部偏移随姿势和演员缩放。最后沿舞台竖直方向下降 20 cm，不能跟随腰骨旋转。
// joints 是实际关节矩阵，skin 额外乘过逆绑定矩阵，不能用于定位关节上的点。
static std::array<float, 3> ShadowCenter(const PhysicsFrame& pose) {
  const auto waist = Mul(pose.model, pose.joints.at("kl_kosi_etc_wj"));
  const auto anchor = TransformPoint(waist, {.020f, -.005f, 0});
  return {anchor.x, anchor.y - .2f, anchor.z};
}

// 4DE6C0 先在原始节点局部平移，再通过角色的世界变换处理身高和舞台位置。
// 挂点表的第 4、1、0 项依次为头、胸、腰，不使用受材质和逆绑定影响的蒙皮点。
static void RecordCameraTargets(const ActorRig& actor, CameraTargets& targets,
                                int slot) {
  if (!actor.PoseValid() ||
      static_cast<unsigned>(slot) >= targets.actors.size())
    return;
  const auto& pose = actor.Pose();
  const auto point = [&](int index, const char* joint, Vec local) {
    const auto bone = pose.joints.find(joint);
    if (bone == pose.joints.end())
      return;
    const auto p = TransformPoint(Mul(pose.model, bone->second), local);
    targets.actors[slot][index] = DscVector{p.x, p.y, p.z};
  };
  // 紧凑表 10、5、171 对应完整表 13、6、177。按节点名消除表布局依赖。
  point(0, "j_kao_wj", {.005f, 0.f, .08f});
  point(1, "j_mune_wj", {.165f, -.02f, .015f});
  point(2, "kl_kosi_etc_wj", {.02f, -.005f, 0.f});
}

void Actors::Sample(double seconds, const ChartTimeline* opacity,
                    float merged_ratio, const EditCameraClock* camera_clock,
                    const DscAlphaClock* alpha_clock) {
  const auto& tl = opacity ? *opacity : state_->tracks->timeline;
  DscAlphaClock positioned;
  if (!alpha_clock) {
    positioned.Advance(tl, seconds);
    alpha_clock = &positioned;
  }
  for (const auto& [slot, p] : state_->members)
    p->opacity = alpha_clock->Actor(slot).value;
  state_->SampleMembers(scene, seconds, tl, merged_ratio, camera_clock);
  state_->anchor_time = seconds;
  // 61 按演员所在的同一拍派发。先为全部道具推进，再逐层读取，隐藏不暂停。
  for (const auto& clock : state_->item_clocks)
    clock->Advance(seconds, merged_ratio);
  // 先等工作线程汇合。原版在更新本拍骨架之前取上一拍的定位点，
  // 物理补步、监视器和重复提交同一帧都不能多推进一次。
  if (tl.camera_follows &&
      (!state_->recorded_targets || seconds != state_->display_time)) {
    CameraTargets current;
    for (const auto& [slot, actor] : state_->members)
      RecordCameraTargets(actor->rig, current, slot);
    scene.camera_targets = camera_clock && state_->recorded_targets &&
                                   seconds > state_->display_time
                               ? *state_->recorded_targets
                               : current;
    state_->recorded_targets = current;
  }
  state_->display_time = seconds;
  scene.heads.clear();
  scene.head_slots = 0;
  scene.face_depth.fill(0.f);
  scene.lead_centers.clear();
  scene.shadow_centers.clear();
  scene.shadow_slots = 0;
  scene.eye_anchors.clear();
  for (const auto& [slot, p] : state_->members) {
    bool cast =
        p->DrawsBody() && p->opacity >= .5f && tl.CastsShadow(slot, seconds);
    const bool color_enabled = tl.CharaColorEnabled(slot, seconds);
    const float wet = tl.ClothWet(slot, seconds);
    p->shadow_index = p->DrawsBody() ? int(scene.shadow_centers.size()) : -1;
    const auto fade = alpha_clock->Actor(slot);
    for (std::size_t i = 0; i < p->parts.size(); ++i) {
      const auto& part = p->parts[i];
      auto& batch = scene.batches[part.batch];
      batch.shadow_index = p->shadow_index;
      batch.cast_shadow = cast;
      batch.chara_color_enabled = color_enabled;
      batch.cloth_wet = wet;
      // AGEAGE 的尾段已按整体透明度改变 UV，不能再把整组透明度乘到它的像素。
      if (i >= p->age_age.CostumeCount()) {
        batch.alpha_order = {};
        continue;
      }
      batch.alpha_order =
          AlphaOrder::ForBatch(p->opacity, fade.mode, batch.alpha_test,
                               part.transparent || batch.additive);
    }
    // 49CE53 和 49D2F8 检查 4E3890 写入的 MIKU_DISP。PARTS_DISP 仅控制
    // 网格，遮挡方片和测光点仍来自头关节世界矩阵，不能使用逆绑定后的蒙皮矩阵。
    if (p->visible) {
      const auto& pose = p->rig.Pose();
      if (auto head = pose.joints.find("j_kao_wj"); head != pose.joints.end()) {
        scene.heads.push_back(Mul(pose.model, head->second));
        scene.head_slots |= 1u << slot;
        scene.face_depth.at(slot) = p->rig.FaceDepth();
      }
    }
    if (p->DrawsBody()) {
      const auto& pose = p->rig.Pose();
      // 淡出或暂停投射时仍更新中心。相机历史由渲染端管理，回跳时不在角色内保留旧中心。
      scene.shadow_centers.push_back(ShadowCenter(pose));
      scene.shadow_slots |= 1u << slot;
      for (const auto& part : p->parts)
        if (!part.palette.empty() &&
            !scene.batches[part.batch].transforms.empty() &&
            scene.batches[part.batch].material.shader == "EYEBALL")
          scene.eye_anchors.emplace_back(part.batch,
                                         Inverse(part.palette.front()));
      if (slot < 2) {
        auto center = TransformPoint(
            Mul(pose.model, pose.joints.at(p->rig.BoneKey(0))), {});
        scene.lead_centers.push_back({center.x, center.y, center.z});
      }
    }
  }
  for (auto& prop : state_->props) {
    auto actor = state_->members.find(prop.track.performer);
    auto* owner =
        actor == state_->members.end() ? nullptr : actor->second.get();
    prop.Sample(scene, seconds, tl, owner, *alpha_clock);
    for (const auto& part : prop.parts)
      scene.batches[part.batch].shadow_index = owner ? owner->shadow_index : -1;
  }
}

void Actors::AdvanceRigs(double seconds, float ratio) {
  for (auto& [slot, actor] : state_->members)
    actor->rig.Sample(seconds, ratio);
  state_->anchor_time = seconds;
  for (const auto& clock : state_->item_clocks)
    clock->Advance(seconds, ratio);
}

std::array<std::optional<DscVector>, 6> Actors::CameraAnchors() const {
  std::array<std::optional<DscVector>, 6> result{};
  if (!state_->anchor_time)
    return result;
  for (const auto& [slot, actor] : state_->members) {
    if (!actor || static_cast<unsigned>(slot) >= result.size())
      continue;
    const auto& rig = actor->rig;
    if (rig.PoseValid()) {
      // 4DCFBE 取紧凑关节 4 的世界平移。它不是 81 使用的腰部摄像机挂点。
      const auto& pose = rig.Pose();
      const auto joint = pose.joints.find("n_hara");
      if (joint != pose.joints.end()) {
        const auto p = Pos(Mul(pose.model, joint->second));
        if (std::isfinite(Length2(p)))
          result[slot] = DscVector{p.x, p.y, p.z};
      }
    } else if (state_->tracks->track_hidden) {
      // 离线采样通常跳过隐藏骨架。这里只求腹部，不提前启动发链或衣料。
      if (auto p = rig.CameraAnchorAt(*state_->anchor_time))
        result[slot] = DscVector{p->x, p->y, p->z};
    }
  }
  return result;
}

std::array<std::optional<DscVector>, 6> Actors::CameraAnchorsAt(
    double seconds) const {
  std::array<std::optional<DscVector>, 6> result{};
  for (const auto& [slot, actor] : state_->members) {
    if (!actor || static_cast<unsigned>(slot) >= result.size())
      continue;
    if (auto p = actor->rig.CameraAnchorAt(seconds))
      result[slot] = DscVector{p->x, p->y, p->z};
  }
  return result;
}

void Actors::SetColorOverrides(
    const std::array<std::optional<bool>, 6>& overrides,
    const ChartTimeline& tl, double seconds) {
  // 509BF0 写入演员装备的 +F8。只改该槽拥有的衣装批次，保留独立道具的材质。
  for (const auto& [slot, actor] : state_->members) {
    if (!actor || static_cast<unsigned>(slot) >= overrides.size())
      continue;
    const bool enabled =
        overrides[slot].value_or(tl.CharaColorEnabled(slot, seconds));
    for (const auto& part : actor->parts)
      scene.batches[part.batch].chara_color_enabled = enabled;
  }
}

void Actors::SetSinging(double seconds, bool enabled) {
  for (auto& [slot, actor] : state_->members)
    actor->rig.SetSinging(seconds, enabled);
}

void Actors::ResetPhysics() {
  state_->recorded_targets.reset();
  state_->anchor_time.reset();
  scene.camera_targets = {};
  // 只在主线程调用。SampleMembers 返回后所有演员线程已经汇合，逐槽清理不会
  // 与后台姿态求值并发。主动跳转也清掉 61 的上一拍时间与请求帧。
  for (const auto& clock : state_->item_clocks)
    clock->Reset();
  for (auto& [slot, actor] : state_->members)
    actor->rig.ResetPhysics();
}
}  // namespace anydiva
