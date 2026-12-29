#include "actors/props.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <optional>

#include "actors/item_animation.h"
#include "actors/item_binding.h"
#include "animation/motion.h"
#include "resources/a3da.h"

namespace anydiva {
namespace {
using namespace a3da;

struct Event {
  double time, origin;
  bool show;
};

using Events = std::vector<Event>;
using Intervals = std::vector<std::pair<double, double>>;

using HandSlots = std::map<int, HandItemInfo>;

// 50A850/880 先查 42 的编辑层，未覆盖才显示 47 的基础层。
// 每侧独立处理，移除编辑层后基础层会重新显现，期间对基础层的写入不能丢失。
std::map<int, Intervals> ActiveIntervals(const ChartTimeline& timeline,
                                         const HandSlots& slots, int actor,
                                         int side) {
  std::map<int, Intervals> result;
  int base = -1, edit = -1, equipped = -1;
  for (const auto& cue : timeline.hand_items) {
    if (cue.performer != actor || (cue.side != side && cue.side != -1))
      continue;
    const auto entry = slots.find(cue.index);
    const bool valid =
        entry != slots.end() && !entry->second.mesh[side].empty();
    (cue.side == -1 ? edit : base) = valid ? cue.index : -1;
    const int next = edit >= 0 ? edit : base;
    if (equipped == next)
      continue;
    if (equipped >= 0)
      result.at(equipped).back().second = cue.time;
    equipped = next;
    if (equipped >= 0)
      result[equipped].emplace_back(cue.time, kForever);
  }
  return result;
}

// 保留位置、手腕、物件编号的固定顺序。握姿和道具显示必须使用同一份左右手定义。
void Hands(std::vector<PropTrack>& out, const Rom& rom, const Song& song,
           const ChartTimeline& tl, const SlotNames& cast) {
  if (tl.hand_items.empty() || song.hand_items.empty())
    return;
  auto table = LoadHandItemTable(rom);
  for (int actor = 0; actor < 6; ++actor) {
    const auto& actors = cast.contains(actor) ? cast : song.cast;
    const auto performer = actors.find(actor);
    const Text character =
        performer == actors.end() ? Text{} : Text(performer->second);
    HandSlots slots;
    for (const auto& [index, name] : song.hand_items)
      slots.emplace(index,
                    ResolveHandItem(rom, *table, song, index, character));
    for (int side = 0; side < 2; ++side) {
      for (auto& [id, windows] : ActiveIntervals(tl, slots, actor, side)) {
        out.push_back({slots.at(id).mesh[side], actor, side,
                       [active = std::move(windows)](
                           double t, auto&, auto&) -> PropTrack::Visibility {
                         // 手持物没有 objhrc，装备期间随所属演员的投影开关。
                         for (auto [start, end] : active)
                           if (t >= start && t < end)
                             return {true, true};
                         return {};
                       }});
      }
    }
  }
}

using FieldOffsets = std::map<int, int>;
using Triggers = std::map<std::string, FieldOffsets>;

// 只解析当前分支真正进入的场次。显式场次指令优先，其余舞台自带的 HRC 随舞台切换（PV046）。
Triggers CollectTriggers(const Rom& rom, const Song& song,
                         const ChartTimeline& tl, const CastEffects& effects) {
  std::set<int> used;
  for (const auto& cue : tl.fields)
    used.insert(cue.index);
  Triggers result;
  std::set<std::string> scheduled;
  constexpr int follow_field = -3;
  for (int field : used) {
    auto slots = song.field_auth.find(field);
    if (slots == song.field_auth.end())
      continue;
    auto frames = song.field_auth_frames.find(field);
    for (const auto& [slot, requested] : slots->second) {
      auto entry = rom.Auth(effects.Animation(requested));
      if (!entry)
        continue;
      int offset = follow_field;
      if (frames != song.field_auth_frames.end() &&
          frames->second.contains(slot))
        offset = frames->second.at(slot);
      auto name = Upper(entry->name);
      scheduled.insert(name);
      result[name][field] = offset;
    }
  }
  for (int field : used) {
    auto key = song.fields.find(field);
    if (key == song.fields.end())
      continue;
    auto stage = rom.FindStage(key->second);
    if (!stage)
      continue;
    for (int uid : stage->auth_ids) {
      auto entry = rom.Auth(uid);
      if (!entry)
        continue;
      auto name = Upper(entry->name);
      if (!scheduled.contains(name))
        result[name][field] = follow_field;
    }
  }
  return result;
}

// 事件和起点以歌曲秒保存。场次偏移来自 60 Hz 动画帧，负值表示延续而非倒放。
Events Schedule(const ChartTimeline& tl, const FieldOffsets& cues) {
  Events result;
  bool active = false;
  double start = 0;
  for (auto field : tl.fields) {
    auto it = cues.find(field.index);
    bool show = it != cues.end();
    if (!active && !show)
      continue;
    // -1 跨越不可见区间仍沿用原起点。其余负值在重新进入时重新启动。
    if (show &&
        (result.empty() || it->second >= 0 || (!active && it->second != -1)))
      start = field.time - std::max(0, it->second) / 60.;
    result.push_back({field.time, start, show});
    active = show;
  }
  return result;
}

// m_objhrc 由一个整体变换和若干独立实例组成。这里的 visibility 是显式显示开关，
// 与实例下方仅负责蒙皮、允许省略显示通道的骨骼节点不同。
struct Placement : TransformTrack {
  Curve visibility;

  Placement(const Props& p, const std::string& path)
      : visibility(p, path + "visibility", 1) {
    Read(p, path);
  }
};

// 同一个 A3DA 中的对象共享一次调度。61 决定局部时钟，85 不得切断该时钟。
// 独立乐器从 76 取得动作帧和倍率，不查询 61 或 85 的键。
struct ClipTimeline {
  Events events;
  ItemBinding binding;
  std::shared_ptr<const ItemAnimationClock> item;
  std::shared_ptr<const InstrumentTrack> instrument;
  InstrumentClip clip;
  int index;

  // 返回动画起点及当前局部帧。显隐和动画选择都按绝对时刻重建，回退不保留末次关联。
  std::optional<std::pair<double, double>> Sample(double t) const {
    if (item) {
      const auto state = item->At(t);
      if (!state.enabled || !state.visible)
        return std::nullopt;
      return std::pair{state.origin, double(state.frame)};
    }
    if (instrument) {
      const auto state = instrument->At(t);
      if (!state.enabled || !state.visible || state.selected != index)
        return std::nullopt;
      return std::pair{state.start, state.FrameAt(t, clip)};
    }
    auto it = std::upper_bound(
        events.begin(), events.end(), t + 1e-7,
        [](double time, const Event& e) { return time < e.time; });
    if (it == events.begin())
      return std::nullopt;
    --it;
    if (!it->show)
      return std::nullopt;
    return std::pair{it->origin, std::max(0., (t - it->origin) * 60.)};
  }
};

using Playback = std::shared_ptr<const ClipTimeline>;

struct Hierarchy {
  using Skeleton = std::shared_ptr<const std::vector<Node>>;
  Skeleton skeleton;
  Playback playback;
  std::vector<SceneMatrix> world;
  std::vector<bool> visible;
  bool casts_shadow;
  bool rigid = false;
  std::optional<Placement> group;
  std::vector<Placement> instances;
  std::vector<SceneMatrix> placements;

  // 同一层级中不同网格借用同一份只读曲线。矩阵和可见性缓存仍归各自采样器持有。
  Hierarchy(Skeleton bones, Playback schedule, bool shadow)
      : skeleton(std::move(bones)),
        playback(std::move(schedule)),
        world(skeleton->size()),
        visible(skeleton->size()),
        casts_shadow(shadow) {}

  // 只有已经解码的父节点才可引用。曲线与节点名在这里复制，解析完即允许释放原始 A3DA 文本。
  static Skeleton ReadNodes(const Props& p) {
    const int count = Integer(Get(p, "node.length"));
    if (count < 2 || count > 2048)
      throw std::invalid_argument("Invalid hierarchy length");
    std::vector<Node> nodes;
    nodes.reserve(count);
    for (int i = 0; i < count; ++i) {
      auto path = "node." + std::to_string(i) + ".";
      Node& n = nodes.emplace_back();
      n.uid = Upper(Get(p, path + "name"));
      n.parent = Integer(Get(p, path + "parent"), -2);
      if (n.parent >= i || n.parent < -1 || n.uid.empty())
        throw std::invalid_argument("Invalid hierarchy node");
      n.Read(p, path);
      n.visibility = Curve(p, path + "visibility", 1);
    }
    return std::make_shared<const std::vector<Node>>(std::move(nodes));
  }

  // 场次、组、实例三层开关均通过后才准备矩阵。没有可见实例时跳过整套蒙皮。
  bool Place(double frame) {
    placements.clear();
    if (group->visibility.At(frame) <= .5f)
      return false;
    const auto parent = group->Transform(frame);
    for (const auto& instance : instances)
      if (instance.visibility.At(frame) > .5f)
        placements.push_back(Compose(parent, instance.Transform(frame)));
    return !placements.empty();
  }

  // 同一网格可能有多条动画，取当前可见且起点最新的一条。只读事件共享，矩阵缓存归本采样器独占。
  bool Pose(double t, double& newest, PropTrack::Nodes& output,
            SceneMatrix& main) {
    auto sample = playback->Sample(t);
    if (!sample || sample->first < newest)
      return false;
    auto [origin, frame] = *sample;
    if (!std::isfinite(frame))
      return false;
    // DSC 时刻量化为十微秒。临近整数帧时去除量化误差，确保可见性在正确一帧切换。
    if (std::abs(frame - std::round(frame)) < .001)
      frame = std::round(frame);
    if (group && !Place(frame))
      return false;
    const auto& nodes = *skeleton;
    // PV223、PV235 等单骨物件只有两个节点，主节点取最后一个。
    const auto root =
        rigid ? nodes.size() - 1 : std::min<size_t>(2, nodes.size() - 1);
    bool any = false;
    for (size_t i = 0; i < nodes.size(); ++i) {
      const auto& node = nodes[i];
      // 独立 objhrc 由根节点控制显隐。多实例的根节点也可为 type=0，显隐来自实例本身。
      bool inherit = !node.visibility.type && (group || node.parent >= 0);
      bool on = (node.parent < 0 || visible[node.parent]) &&
                (inherit || node.visibility.At(frame) > .5f);
      visible[i] = on;
      if (!on) {
        world[i] = {};
        world[i][15] = 1;
        continue;
      }
      auto local = node.Transform(frame);
      world[i] = node.parent < 0 ? local : Compose(world[node.parent], local);
      any |= i >= root;
    }
    if (!any)
      return false;
    output.clear();
    for (size_t i = 0; i < nodes.size(); ++i)
      output[nodes[i].uid] = world[i];
    main = world[root];
    newest = origin;
    return true;
  }
};

// 只在装载期间持有归档与 ROM 引用。最终采样器只保留已解析的曲线、事件及自己的变换缓存。
class PropLoader {
  const Rom& rom_;
  const ChartTimeline& timeline_;
  CastEffects effects_;
  std::string stem_;
  Triggers triggers_;
  std::map<std::string, Clips> archives_;
  std::map<std::pair<std::string, int>, std::vector<Hierarchy>> groups_;
  ItemAnimationClocks* clocks_;
  int next_shared_ = -2;

  // 一个类别可以被多个场次复用。同一次加载只打开一次该类归档。
  Clips& GetClips(const std::string& category) {
    auto it = archives_.find(category);
    if (it == archives_.end())
      it = archives_
               .try_emplace(category,
                            rom_.Local("auth_3d/" + category + ".farc"))
               .first;
    return it->second;
  }

  // 同一网格能被多个独立层级引用。场次实例各有自己的变换、显隐和投影。
  void Bind(const Props& p, const Playback& events, int slot, bool shared) {
    auto uid = Upper(Get(p, "uid_name"));
    if (uid.empty() || uid == "NULL")
      return;
    uid = effects_.Object(rom_, std::move(uid));
    // 独立舞台层级仅在声明 shadow 时投射。角色绑定的乐器缺省继承人物开关和 ITEM_ALPHA。
    Hierarchy item(Hierarchy::ReadNodes(p), events,
                   Integer(Get(p, "shadow"), slot >= 0 ? 1 : 0) == 1);
    groups_[{uid, shared ? next_shared_-- : slot}].push_back(std::move(item));
  }

  // 多实例层级按网格和投影开关分批，避免重复解码模型、分配顶点缓冲或逐实例蒙皮。
  // 不同层级即使使用同一网格也保留独立姿态。属性表和归档在装载后均可释放。
  void BindInstances(const Props& p, const Playback& events) {
    int count = Integer(Get(p, "instance.length"));
    if (count < 0 || count > 1024)
      throw std::invalid_argument("Invalid hierarchy instance count");
    std::map<std::pair<std::string, bool>, std::vector<Placement>> batches;
    for (int i = 0; i < count; ++i) {
      auto path = "instance." + std::to_string(i) + ".";
      auto uid = Upper(Get(p, path + "uid_name"));
      if (uid.empty() || uid == "NULL")
        continue;
      uid = effects_.Object(rom_, std::move(uid));
      bool shadow = Integer(Get(p, path + "shadow"), 0) == 1;
      batches[{uid, shadow}].emplace_back(p, path);
    }
    if (batches.empty())
      return;
    auto skeleton = Hierarchy::ReadNodes(p);
    for (auto& [key, instances] : batches) {
      Hierarchy item(skeleton, events, key.second);
      item.group.emplace(p, "");
      item.placements.reserve(instances.size());
      item.instances = std::move(instances);
      groups_[{key.first, next_shared_--}].push_back(std::move(item));
    }
  }

  // 文件可同时包含 objhrc 和 m_objhrc。两种记录分别编号，共用解析和范围检查。
  struct Table {
    int count{};
    std::map<int, Props> objects;

    void Read(Text key, Text value) {
      if (key == "length") {
        count = Integer(value);
        if (count < 0 || count > 1024)
          throw std::invalid_argument("Invalid hierarchy count");
        return;
      }
      auto pos = key.find('.');
      if (pos == Text::npos)
        return;
      int id = Integer(key.substr(0, pos));
      if (id >= 0 && id < 1024)
        objects[id][key.substr(pos + 1)] = value;
    }
  };

  // 普通 object 没有独立的皮肤骨架。把从根到目标的变换保留为一条链，
  // 只在结果矩阵外乘一次演员变换。缺父节点或形成环时跳过该对象。
  void BindRigid(const Table& objects, const Playback& playback, int slot) {
    std::map<Text, const Props*> names;
    for (const auto& [i, record] : objects.objects)
      if (i < objects.count && !Get(record, "name").empty())
        names.emplace(Get(record, "name"), &record);
    for (const auto& [i, record] : objects.objects) {
      auto uid = Upper(Get(record, "uid_name"));
      if (i >= objects.count || uid.empty() || uid == "NULL")
        continue;
      std::vector<const Props*> path;
      const auto* cursor = &record;
      while (cursor && path.size() < 128) {
        path.push_back(cursor);
        const auto parent = Get(*cursor, "parent_name");
        if (parent.empty())
          break;
        auto found = names.find(parent);
        cursor = found == names.end() ? nullptr : found->second;
      }
      if (!cursor || !Get(*path.back(), "parent_name").empty())
        continue;
      auto chain = std::make_shared<std::vector<Node>>();
      while (!path.empty()) {
        auto& n = chain->emplace_back();
        n.parent = static_cast<int>(chain->size()) - 2;
        n.uid = Upper(Get(*path.back(), "name"));
        n.Read(*path.back(), "", true);
        n.visibility = Curve(*path.back(), "visibility", 1, true);
        path.pop_back();
      }
      Hierarchy item(std::move(chain), playback,
                     Integer(Get(record, "shadow"), 1) == 1);
      item.rigid = true;
      groups_[{effects_.Object(rom_, std::move(uid)), slot}].push_back(
          std::move(item));
    }
  }

  // 25EA30 / 25FBF0 按难度表顺序装入三个槽。缺失 UID 和无效归档不占用下标。
  // 手持物、普通 ITMPV 动画以及场次 HRC 均不能充当这个列表的缺省值。
  void LoadInstruments(const Song& song, const SlotNames& cast,
                       InstrumentTracks* output) {
    const auto* chart = song.Choose();
    if (!chart || timeline_.instruments.empty())
      return;
    for (int slot = 0; slot < 6; ++slot) {
      auto actor = cast.find(slot);
      if (actor == cast.end() ||
          !std::any_of(timeline_.instruments.begin(),
                       timeline_.instruments.end(), [slot](const auto& cue) {
                         return !cue.display_only && cue.performer == slot;
                       }))
        continue;
      std::vector<std::pair<std::string, std::string>> members;
      if (slot < 3) {
        for (int uid : chart->instrument_auth[slot]) {
          const auto* entry = rom_.Auth(uid);
          if (!entry)
            continue;
          auto data = GetClips(entry->category).Read(entry->name + ".a3da");
          if (!data.empty())
            members.emplace_back(entry->name, std::move(data));
        }
      }
      // 动作长度只在选中有效乐器时需要。一次性求出各切换点的相位，不借用实播骨架。
      std::optional<MotionPlayer> motion;
      auto frames = [&](int index) {
        if (!motion)
          motion.emplace(rom_, song, timeline_, slot, actor->second);
        return motion->PhysicsLayer(index).frames;
      };
      std::vector<InstrumentClip> handles(members.size());
      auto track = std::make_shared<InstrumentTrack>(timeline_, slot, true,
                                                     handles, frames);
      if (output)
        (*output)[slot] = track;
      for (int i = 0; i < static_cast<int>(members.size()); ++i) {
        const auto used = std::any_of(
            track->Events().begin(), track->Events().end(),
            [i](const auto& event) {
              return event.state.enabled && event.state.selected == i;
            });
        if (!used)
          continue;
        const auto& [name, data] = members[i];
        ReadClip(name, data, slot, i, false, track);
      }
    }
  }

  // 读取同一 A3DA 成员中的全部物件。PV235 一次导出百余对象，单个装饰损坏时其余对象仍可装载。
  void ReadClip(const std::string& name, Text data, int slot, int index,
                bool shared,
                std::shared_ptr<const InstrumentTrack> instrument = {},
                int uid = -1) {
    Table single, multi, rigid;
    float begin = 0, size = 0;
    Lines(data, [&](Text key, Text value) {
      if (key == "play_control.begin")
        begin = Number(value);
      if (key == "play_control.size")
        size = Number(value);
      if (key.starts_with("objhrc."))
        single.Read(key.substr(7), value);
      if (slot >= 0 && key.starts_with("object."))
        rigid.Read(key.substr(7), value);
      if (shared && key.starts_with("m_objhrc."))
        multi.Read(key.substr(9), value);
    });
    if (!single.count && !multi.count && !rigid.count)
      return;
    Events events;
    std::shared_ptr<ItemAnimationClock> item;
    if (!instrument) {
      // 独立 ITMPV 的实际句柄才参与 61 调度。场次物件和 76 的乐器互不抢占。
      if (slot >= 0 && !timeline_.item_animations.empty()) {
        item = std::make_shared<ItemAnimationClock>(timeline_.item_animations,
                                                    slot, index, uid);
        if (item->Empty())
          item.reset();
      }
      if (item) {
        if (clocks_)
          clocks_->push_back(item);
      } else {
        // 未被 61 调度的成员只有在场次明确引用时才播放，长度不代表起点。
        auto field = triggers_.find(name);
        if (field == triggers_.end())
          return;
        events = Schedule(timeline_, field->second);
        if (events.empty())
          return;
      }
    }
    auto playback = std::make_shared<const ClipTimeline>(ClipTimeline{
        std::move(events),
        ItemBinding(timeline_.item_attachments, slot, instrument ? -1 : index),
        std::move(item),
        std::move(instrument),
        {begin, size},
        index});
    if (rigid.count)
      BindRigid(rigid, playback, slot);
    for (const auto* table : {&single, &multi}) {
      for (const auto& [id, p] : table->objects) {
        if (id >= table->count)
          continue;
        try {
          if (table == &multi)
            BindInstances(p, playback);
          else
            Bind(p, playback, slot, shared);
        } catch (const std::invalid_argument& ex) {
          std::cerr << name << (table == &multi ? " m_objhrc." : " objhrc.")
                    << id << ": " << ex.what() << '\n';
        }
      }
    }
  }

  // 个人槽由类别表决定。舞台类别中的同名前缀不能抢占个人道具时钟。
  void LoadEntry(const AuthEntry& entry, std::optional<ItemKey> personal) {
    const auto name = Upper(entry.name);
    const int slot = personal ? personal->slot : -1;
    const int index = personal ? personal->animation : 1;
    auto data = GetClips(entry.category).Read(name + ".a3da");
    if (data.find("\nobjhrc.") == std::string::npos &&
        data.find("\nm_objhrc.") == std::string::npos &&
        (slot < 0 || data.find("\nobject.") == std::string::npos))
      return;
    try {
      ReadClip(name, data, slot, index, !personal, {}, entry.uid);
    } catch (const std::invalid_argument& ex) {
      std::cerr << name << ": " << ex.what() << '\n';
    }
  }

 public:
  // 阵容和当前谱面共同决定可用的道具动画。后续切歌或试穿不更改当前选择。
  PropLoader(const Rom& rom, const Song& song, const ChartTimeline& timeline,
             const SlotNames& cast, InstrumentTracks* instruments,
             ItemAnimationClocks* clocks)
      : rom_(rom),
        timeline_(timeline),
        effects_(rom, song, cast),
        stem_("ITMPV" + Id3(song.id)),
        triggers_(CollectTriggers(rom, song, timeline, effects_)),
        clocks_(clocks) {
    LoadInstruments(song, cast, instruments);
  }

  // 仅对同一个动画 UID 去重。演员键和场次能共享网格，但不能重复装配同一段动画。
  void AppendTo(std::vector<PropTrack>& out) {
    std::set<int> personal;
    for (const auto& [key, entry] : PersonalItems(rom_, stem_)) {
      personal.insert(entry->uid);
      LoadEntry(*entry, key);
    }
    // 保持场次之间原有的绘制顺序，避免影响透明物件。
    std::map<std::string, const AuthEntry*> fields;
    for (const auto& [name, _] : triggers_) {
      const auto* entry = rom_.Auth(name);
      if (entry && !personal.contains(entry->uid))
        fields.emplace(std::to_string(entry->uid), entry);
    }
    for (const auto& [_, entry] : fields)
      LoadEntry(*entry, std::nullopt);
    for (auto& [id, group] : groups_) {
      const bool instanced =
          group.size() == 1 && group.front().group.has_value();
      out.push_back({id.first, id.second, -1,
                     [items = std::move(group)](
                         double t, auto& nodes,
                         auto& main) mutable -> PropTrack::Visibility {
                       if (!std::isfinite(t))
                         return {};
                       double newest = -kForever;
                       PropTrack::Visibility result;
                       // 同一网格可由多段 objhrc 驱动。只使用实际写入节点变换的那一段的 shadow。
                       for (auto& item : items)
                         if (item.Pose(t, newest, nodes, main))
                           result = {true, item.casts_shadow, item.placements,
                                     item.playback->binding.FollowsActor(t)};
                       return result;
                     },
                     instanced});
    }
  }
};
}  // namespace

bool PropTrack::Sample(double seconds, Nodes& nodes, SceneMatrix& main) const {
  auto result = evaluate(seconds, nodes, main);
  if (!result.visible)
    return false;
  if (!result.instances.empty()) {
    const auto& root = result.instances.front();
    main = a3da::Compose(root, main);
    for (auto& [_, matrix] : nodes)
      matrix = a3da::Compose(root, matrix);
  }
  return true;
}

std::vector<PropTrack> PropTracks(const Rom& rom, const Song& song,
                                  const ChartTimeline& timeline,
                                  const SlotNames& cast,
                                  InstrumentTracks* instruments,
                                  ItemAnimationClocks* clocks) {
  if (instruments)
    *instruments = {};
  if (clocks)
    clocks->clear();
  std::vector<PropTrack> result;
  Hands(result, rom, song, timeline, cast);
  PropLoader(rom, song, timeline, cast, instruments, clocks).AppendTo(result);
  return result;
}
}  // namespace anydiva
